// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -fclangir-refcount-opt -emit-cir -clangir-verify-diagnostics \
// RUN:     -clangir-verify-diagnostics-only-expected \
// RUN:     -fclangir-emit-pass-remarks %s -o /dev/null
// -fclangir-emit-pass-remarks is what turns cir-refcount-opt's missed remarks on
// at all (see clangir-emit-pass-remarks-flag.cpp); it now emits one at EVERY reject
// site, including dozens inside this file's own hand-rolled std::shared_ptr. The
// only-expected level checks that the expected-remark lines below matched and
// ignores the rest, so pinning a site here does not mean re-pinning that noise.

// Tests for the consume-by-value sink + source-liveness recovery path.
//
// Background: pando hot files dominantly hit the rejection pattern
//
//   void Builder::add(FieldPtr field) { addImpl(std::move(field)); }
//   // caller:
//   builder.add(staleField);   // safe IFF staleField is dead afterwards
//
// The pass recognizes `vector::push_back(T&&)`, `emplace_back`, container
// `insert(T&&)`, etc. as "consume-by-value sinks". It used to remove the
// caller's copy when the source was dead at the call; it no longer does.
// Without the copy, the sink takes the source's own owner, and the object
// dies with the sink's holder, which may be before the source's destructor
// while a raw pointer or reference into the object is still used. Every sink
// below keeps its copy.

namespace std {

// Inline namespace to mirror libc++ mangling (`_ZNSt6__ndk1...`).
inline namespace __ndk1 {

template <typename T> struct allocator { allocator() = default; };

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
  shared_ptr(shared_ptr &&other) : ptr(other.ptr), refcount(other.refcount) {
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
      ptr = other.ptr;
      refcount = other.refcount;
      if (refcount) ++(*refcount);
    }
    return *this;
  }
  T &operator*() const { return *ptr; }
  T *operator->() const { return ptr; }
  T *get() const { return ptr; }
};

// Container declarations only — no body. These declarations are the actual
// targets of the sink whitelist. Their mangled names start with
// `_ZNSt6__ndk16vector...` (the inline namespace ensures the `St6__ndk1`
// prefix matches the whitelist), continue with the class template args,
// and end with `9push_back...O...` (rvalue overload, NOT `RKS_`).
template <typename T, typename A = allocator<T>>
class vector {
public:
  vector();
  ~vector();
  // Two overloads — exactly the libc++ shape. Only the rvalue overload
  // should be recognized as a sink.
  void push_back(const T &value);   // copy overload — NOT a sink
  void push_back(T &&value);        // rvalue overload — IS a sink
  template <typename... Args>
  void emplace_back(Args &&...args); // template — IS a sink
};

template <typename T, typename A = allocator<T>>
class deque {
public:
  deque();
  ~deque();
  void push_back(T &&value);
};

} // inline namespace __ndk1
} // namespace std

// =====================================================================
// Positive: Builder::add(FieldPtr) → vector::push_back(T&&) chain.
// Source is a local alloca that's dead after the call.
// =====================================================================

struct Field { int x; };
using FieldPtr = std::shared_ptr<Field>;

struct Builder {
  std::vector<FieldPtr> _fields;
  // Identical shape to pando's `Builder::add(FieldPtr field)`.
  void add(FieldPtr field);
};

// Body visible: `field` is moved into push_back's rvalue overload.
inline void Builder::add(FieldPtr field) {
  _fields.push_back(static_cast<FieldPtr &&>(field));
}

// `local` is constructed once and used exactly once. The copy materialized
// for the by-value `add` parameter stays: the sink would otherwise own the
// object.
void test_sink_local_dead(Field *raw) {
  FieldPtr local(raw);
  Builder b;
  b.add(local); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// Two independent `add` calls with two independent locals: both copies stay.
void test_sink_two_calls_two_locals(Field *r1, Field *r2) {
  FieldPtr l1(r1);
  FieldPtr l2(r2);
  Builder b;
  b.add(l1); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
  b.add(l2); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// Builder-style intermediary that takes T BY VALUE and invokes
// emplace_back. Mirrors pando's `NodeStore::store(NodePtr)` pattern.
struct Bag {
  std::vector<FieldPtr> _items;
  void add(FieldPtr p);
};
inline void Bag::add(FieldPtr p) {
  _items.emplace_back(static_cast<FieldPtr &&>(p));
}

void test_sink_via_emplace_back(Field *raw) {
  FieldPtr local(raw);
  Bag b;
  b.add(local); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// Builder-style intermediary that forwards into a deque.
struct DequeWrapper {
  std::deque<FieldPtr> _items;
  void add(FieldPtr p);
};
inline void DequeWrapper::add(FieldPtr p) {
  _items.push_back(static_cast<FieldPtr &&>(p));
}

void test_sink_via_deque(Field *raw) {
  FieldPtr local(raw);
  DequeWrapper d;
  d.add(local); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// =====================================================================
// Negative: Source is REUSED after the sink call (the pando
// `for (staleField : ...)` pattern transcribed without iterators).
// The source-liveness gate must reject this.
// =====================================================================

void external_observer(const FieldPtr &p);

void test_sink_local_reused(Field *raw) {
  FieldPtr local(raw);
  Builder b;
  // `local` is observed AFTER the call — not safe to move from.
  b.add(local); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
  external_observer(local);
}

// =====================================================================
// Negative: const-ref overload of a Builder-like wrapper. Mirroring the
// `Builder::add(const T&)` shape — the param is a const reference, so the
// callee CANNOT take ownership. No copy is materialized at the caller, so
// nothing to optimize at the call site (the test simply verifies the
// pass doesn't crash and emits no spurious eliminations).
// =====================================================================

struct ConstRefBuilder {
  std::vector<FieldPtr> _items;
  void add(const FieldPtr &p) { _items.push_back(p); }
};

void test_sink_const_ref_param_no_copy(Field *raw) {
  FieldPtr local(raw);
  ConstRefBuilder cb;
  cb.add(local); // No materialized copy at the caller.
}

// =====================================================================
// Negative: Source is a const-ref parameter of unknown provenance. PTA
// reports the source's pointee as "unknown", so the source-liveness
// check conservatively rejects.
// =====================================================================

void test_sink_unknown_source(const FieldPtr &p) {
  Builder b;
  // Even though `p` itself isn't used afterwards, PTA can't prove the
  // pointee is dead (it's an external reference). REJECT.
  b.add(p); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// =====================================================================
// Bug8 regression: yaml-cpp `node::equals(rhs, pMemory)` SEGFAULT
// =====================================================================
//
// The pattern: a callee whose body std::move's its by-value parameter,
// invoked repeatedly inside a find_if-style loop (or anywhere the
// caller's source has subsequent reads). If `equals_like`'s `pMemory`
// param were classified as "guaranteed", the caller's per-iteration
// copy/dtor pair would be eliminated, and the std::move inside
// equals_like would consume the CALLER'S source on the first iteration
// — leaving the source moved-from (null) for every subsequent iteration.
// At the next reads (here: `pMemory.get()`) the program would crash.
//
// With the move-from-param branch correctly gated to sinkParams only,
// the elimination is rejected because the source `pMemory` (a const-ref
// dereference into a function parameter) is NOT a local alloca and the
// source-liveness gate refuses to authorize the sink-path elimination.

namespace bug8 {

struct Node {
  int x;
};

inline FieldPtr take_and_move(FieldPtr pMemory) {
  // Body moves from pMemory. Locally this is fine — the dtor on
  // moved-from is a no-op. But this means pMemory is a SINK PARAM,
  // not a guaranteed param, so callers must clear the source-liveness
  // gate before eliminating their copy/dtor pair.
  return static_cast<FieldPtr &&>(pMemory);
}

bool equals_like(int rhs, FieldPtr pMemory) {
  // Same shape as yaml-cpp's `node::equals(const char* rhs,
  // shared_memory_holder pMemory)`: pMemory is std::move'd into a
  // helper. This must NOT be classified as a guaranteed param.
  FieldPtr sink = take_and_move(static_cast<FieldPtr &&>(pMemory));
  return sink.get() != nullptr && rhs == 0;
}

// Caller pattern: the source for the per-iteration copy is a dereferenced
// const-ref parameter — NOT a local alloca. The source-liveness gate
// rejects (matching the yaml-cpp behavior under `-fclangir-refcount-opt`
// after the fix). Without the fix, equals_like's pMemory was classified
// as guaranteed and the elimination produced wrong code.
bool test_bug8_loop(const FieldPtr &p, int n) {
  for (int i = 0; i < n; ++i) {
    // Each iteration would unsafely move-from `*p` if eliminated. REJECT.
    if (equals_like(i, p)) // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
      return true;
  }
  return false;
}

} // namespace bug8
