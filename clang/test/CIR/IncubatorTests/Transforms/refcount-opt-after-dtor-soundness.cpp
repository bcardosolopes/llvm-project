// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 \
// RUN:     -fcxx-exceptions -fexceptions -fclangir -fclangir-refcount-opt \
// RUN:     -emit-cir -clangir-verify-diagnostics \
// RUN:     -clangir-verify-diagnostics-only-expected \
// RUN:     -fclangir-emit-pass-remarks %s -o /dev/null
// -fclangir-emit-pass-remarks is what turns cir-refcount-opt's missed remarks on
// at all (see clangir-emit-pass-remarks-flag.cpp); it now emits one at EVERY reject
// site, including dozens inside this file's own hand-rolled std::shared_ptr. The
// only-expected level checks that the expected-remark lines below matched and
// ignores the rest, so pinning a site here does not mean re-pinning that noise.

// Soundness gate for the dominator-based `sourceModifiedBetween` extension.
// The dominator paths correctly exclude pre-copy
// writes from the "modified between copy and dtor" scan, but they must
// ALSO reject when the source is consumed (move-from / move-assign) AFTER
// the dtor. Pre-d9e44 the conservative "scan all uses anywhere" path
// incidentally caught this; once the dominator path narrowed the scan,
// the after-dtor sink/move-from pattern lost its safety net and produced
// a use-after-free in `legacy_channel.cc::LegacyChannel::Create` (gRPC
// qps_json_driver SEGV at AddClientCallTracers).
//
// The pattern: a sink-style callee (`SetObject(shared_ptr<T> p)` →
// `Set(name, std::move(p))` → `new shared_ptr<T>(value)`) takes the
// source's loaded value by value. The pre-elimination caller-temp `+1`
// funded the heap-side `+1` inside the sink. After the dtor, the source
// is move-assigned into a long-lived destination (e.g., a channel-stack
// slot). Eliminating the caller-temp leaves the heap-side and the
// move-destination racing for the same single refcount, leading to a
// double-release.

namespace std {

template <typename T> T &&move(T &arg) noexcept { return static_cast<T &&>(arg); }

template <typename T>
class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  int *refcount;

public:
  shared_ptr() : ptr(nullptr), refcount(nullptr) {}
  explicit shared_ptr(T *p) : ptr(p), refcount(new int(1)) {}
  shared_ptr(const shared_ptr &other)
      : ptr(other.ptr), refcount(other.refcount) {
    if (refcount)
      ++(*refcount);
  }
  shared_ptr(shared_ptr &&other)
      : ptr(other.ptr), refcount(other.refcount) {
    other.ptr = nullptr;
    other.refcount = nullptr;
  }
  ~shared_ptr() {
    if (refcount && --(*refcount) == 0) {
      delete ptr;
      delete refcount;
    }
  }
  shared_ptr &operator=(const shared_ptr &other) {
    if (this != &other) {
      if (refcount && --(*refcount) == 0) { delete ptr; delete refcount; }
      ptr = other.ptr; refcount = other.refcount;
      if (refcount) ++(*refcount);
    }
    return *this;
  }
  shared_ptr &operator=(shared_ptr &&other) {
    if (this != &other) {
      if (refcount && --(*refcount) == 0) { delete ptr; delete refcount; }
      ptr = other.ptr; refcount = other.refcount;
      other.ptr = nullptr; other.refcount = nullptr;
    }
    return *this;
  }
  T *get() const { return ptr; }
  T &operator*() const { return *ptr; }
};

} // namespace std

struct Foo { int x; };

// Sink-style callee: takes shared_ptr by value, the parameter eventually
// flows into a heap-allocated shared_ptr that escapes (matching gRPC's
// `ChannelArgs::Set(name, shared_ptr<T> value)` →
// `new shared_ptr<T>(value)` shape). The body is visible so the IPA
// summary classifies the parameter as a sink and the load-of-source is
// accepted by `isSafeToEliminate`'s guaranteed-call path. The exception
// throw inside `SinkSet` is what produces the multi-dtor pattern (one
// dtor in the cleanup region, one at outer block) which routes the
// cleanup-region dtor through the dominator-based `sourceModifiedBetween`
// path.
// The global `operator new` and `operator delete` are defined here: declared
// ones may be replacements elsewhere in the program that observe owner
// counts, and would keep every copy passed to SinkSet.
alignas(16) static char arena[4096];
static unsigned long arenaUsed;
void *operator new(unsigned long n) {
  void *p = arena + arenaUsed;
  arenaUsed += (n + 15) & ~15ul;
  return p;
}
void operator delete(void *) noexcept {}
void operator delete(void *, unsigned long) noexcept {}

extern "C" std::shared_ptr<Foo> *SinkSet(std::shared_ptr<Foo> p) {
  return new std::shared_ptr<Foo>(p);
}

extern std::shared_ptr<Foo> &dst_slot();

// =====================================================================
// NEGATIVE: source is move-assigned into a long-lived dst AFTER the
// boundary copy's dtor. The boundary copy was implicitly funding the
// heap-side `+1` inside SinkSet, so eliminating it would leave the heap
// shared_ptr and `dst` racing for the same single refcount. The new
// sourceModifiedAfterDtor gate must reject this elimination.
// =====================================================================
void test_neg_post_dtor_move_into_long_lived_dst() {
  std::shared_ptr<Foo> source(new Foo{42});
  // expected-remark@+1 {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  auto *escaped = SinkSet(source);
  // Move-assign source into a long-lived destination. This is the
  // refcount-affecting use AFTER the SinkSet boundary copy's dtor that
  // the eliminated copy/dtor was implicitly funding.
  dst_slot() = std::move(source);
  (void)escaped;
}

// =====================================================================
// POSITIVE control: same SinkSet sink, but no after-dtor move-from of
// the source. This case SHOULD still be eliminated — the
// sourceModifiedAfterDtor gate must NOT regress the legitimate sink
// elimination (which is the whole reason -fclangir-refcount-opt has the
// sink path).
// =====================================================================
void test_pos_no_after_dtor_use() {
  std::shared_ptr<Foo> source(new Foo{42});
  // expected-remark@+1 {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  auto *escaped = SinkSet(source);
  (void)escaped;
  // source goes out of scope; no after-dtor refcount-affecting use.
}
