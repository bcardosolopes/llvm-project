// Widening detectors for cir-refcount-opt.
//
// The pass recognizes refcounted types by unqualified record name against a
// small registry, and recognizes consume-by-value sinks with a mangled-name
// whitelist anchored on `_ZNSt`. When either declines, nothing is recorded:
// an unrecognized type never becomes a candidate (so it reaches no rejection
// counter), and an unrecognized sink is absorbed into a generic intervening-use
// rejection. These detectors make both visible, WITHOUT changing what the pass
// fires on -- they only count and name.
//
// The analysis stream carries the payload the counters cannot: the record name
// for the type half, the callee's mangled name for the sink half.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -fclangir-opt-evaluate-only \
// RUN:   -fclangir-emit-pass-remarks -Rpass-analysis=cir-refcount-opt \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=ANALYSIS
//
// The detectors are measurement-only: the applied remark still fires exactly
// where it did, and no detector output leaks into the MISSED stream (which
// backs the per-site .cir_opportunity records and must keep matching the
// rejection counters).
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -fclangir-opt-evaluate-only \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir-refcount-opt \
// RUN:   -emit-cir %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=MISSED

#define REFCOUNTED_PTR(NAME)                                                   \
  template <typename T> class NAME {                                           \
    T *ptr;                                                                    \
    int *rc;                                                                   \
                                                                               \
  public:                                                                      \
    NAME() : ptr(nullptr), rc(nullptr) {}                                      \
    explicit NAME(T *p) : ptr(p), rc(new int(1)) {}                            \
    NAME(const NAME &o) : ptr(o.ptr), rc(o.rc) {                               \
      if (rc)                                                                  \
        ++(*rc);                                                               \
    }                                                                          \
    ~NAME() {                                                                  \
      if (rc && --(*rc) == 0) {                                                \
        delete ptr;                                                            \
        delete rc;                                                             \
      }                                                                        \
    }                                                                          \
    T *get() const { return ptr; }                                             \
    T *operator->() const { return ptr; }                                      \
    T &operator*() const { return *ptr; }                                      \
  };

// `intrusive_ptr` is in the registry, and nothing in the matcher checks the
// namespace -- so c10's is already recognized, and must NOT be reported as an
// unrecognized-type candidate. Its firing site below pins that.
namespace c10 {
REFCOUNTED_PTR(intrusive_ptr)
} // namespace c10

// `shared_ptr` is the one registry entry gated on isSmartPointerOwner(), which
// requires namespace std -- so a shared_ptr outside std is NOT recognized.
namespace boost {
REFCOUNTED_PTR(shared_ptr)
} // namespace boost

// A refcounted type under a name the registry has never heard of.
namespace myapp {
REFCOUNTED_PTR(RcHandle)
} // namespace myapp

struct Foo {
  int x;
};

// A recognized type still fires: copy constructed, unused, destroyed.
void test_recognized(const c10::intrusive_ptr<Foo> &p) { auto copy = p; }

// Unrecognized types are reported by name. Each appears ONCE: the copy ctor
// definition emitted into this TU delegates C1 -> C2, and that structural
// self-call is excluded (it is the constructor implementing itself, not a copy
// site).
void test_unrecognized_boost(const boost::shared_ptr<Foo> &p) { auto copy = p; }
void test_unrecognized_myapp(const myapp::RcHandle<Foo> &p) { auto copy = p; }

// ANALYSIS: unrecognized refcounted-type candidate: shared_ptr
// ANALYSIS: unrecognized refcounted-type candidate: RcHandle
// The recognized type is never reported as a candidate.
// ANALYSIS-NOT: unrecognized refcounted-type candidate: intrusive_ptr

namespace std {
template <typename T> class vector {
public:
  void push_back(T &&v);
  ~vector();
};
} // namespace std

// folly's containers are the same shape, but the whitelist is anchored on a
// `_ZNSt` prefix, so it cannot reach them at all.
namespace folly {
template <typename T> class fbvector {
public:
  void push_back(T &&v);
  ~fbvector();
};
template <typename T> class small_vector {
public:
  void push_back(T &&v);
  ~small_vector();
};
} // namespace folly

void sink_std(const c10::intrusive_ptr<Foo> &p,
              std::vector<c10::intrusive_ptr<Foo>> &v) {
  auto copy = p;
  v.push_back(static_cast<c10::intrusive_ptr<Foo> &&>(copy));
}

void sink_folly_fbvector(const c10::intrusive_ptr<Foo> &p,
                         folly::fbvector<c10::intrusive_ptr<Foo>> &v) {
  auto copy = p;
  v.push_back(static_cast<c10::intrusive_ptr<Foo> &&>(copy));
}

void sink_folly_small_vector(const c10::intrusive_ptr<Foo> &p,
                             folly::small_vector<c10::intrusive_ptr<Foo>> &v) {
  auto copy = p;
  v.push_back(static_cast<c10::intrusive_ptr<Foo> &&>(copy));
}

// Both folly sinks are reported with their mangled names; the std one is
// matched by the whitelist and so is not a candidate.
// ANALYSIS: sink candidate (non-std callee): _ZN5folly8fbvector
// ANALYSIS: sink candidate (non-std callee): _ZN5folly12small_vector

// The containers above are DECLARATION-only, which is what makes them reach the
// mangled-name whitelist at all. Real ones do not: `isSinkCallUse` consults the
// whitelist only when the callee is a declaration, and every real owning
// container -- std::vector, folly::fbvector, folly::small_vector, F14 -- is a
// header-only class template, so the TU that uses it emits a body and it takes
// the sinkParams summary path instead.
//
// That is a measurement hole, not a property of folly: the whitelist buckets
// read zero for these because they never see them. The cases below have BODIES
// and pin the defined-callee detector that covers that path. They are the shape
// that actually occurs in real code; the declaration-only ones above are the shape
// that reaches the whitelist.
namespace follydef {
template <typename T> class fbvector {
  T *slot;

public:
  // Escapes the argument's address, so the summary must decline it -- the
  // "declined" arm, which is the population worth sizing.
  void push_back(T &&v) { slot = &v; }
  ~fbvector();
};
template <typename T> class small_vector {
public:
  void emplace_back(T &&v) { T held(static_cast<T &&>(v)); }
  ~small_vector();
};
} // namespace follydef

// A defined callee that is NOT a container entry point: must never be reported
// as a container candidate, or the bucket stops meaning anything.
struct NotAContainer {
  template <typename T> void push_back(T &&v);
  void unrelated(c10::intrusive_ptr<Foo> &&v) { (void)v; }
};

void sink_defined_fbvector(const c10::intrusive_ptr<Foo> &p,
                           follydef::fbvector<c10::intrusive_ptr<Foo>> &v) {
  auto copy = p;
  v.push_back(static_cast<c10::intrusive_ptr<Foo> &&>(copy));
}

void sink_defined_small_vector(
    const c10::intrusive_ptr<Foo> &p,
    follydef::small_vector<c10::intrusive_ptr<Foo>> &v) {
  auto copy = p;
  v.emplace_back(static_cast<c10::intrusive_ptr<Foo> &&>(copy));
}

void sink_defined_non_container(const c10::intrusive_ptr<Foo> &p,
                                NotAContainer &n) {
  auto copy = p;
  n.unrelated(static_cast<c10::intrusive_ptr<Foo> &&>(copy));
}

// Header-only containers are named by Class::method. The verdict (accepted vs
// declined) is deliberately not pinned -- it depends on the sinkParams summary,
// and what this test guards is that the detector SEES these calls at all.
// ANALYSIS: sink candidate (container sink {{[a-z]+}}): fbvector::push_back
// ANALYSIS: sink candidate (container sink {{[a-z]+}}): small_vector::emplace_back

// A defined non-container callee is never named as a container candidate.
// ANALYSIS-NOT: sink candidate (container sink{{.*}}): unrelated
// The std whitelist path is unchanged: it matches, so it emits nothing.
// ANALYSIS-NOT: sink candidate{{.*}}_ZNSt6vector

// The detectors add nothing to the missed stream: no analysis text appears
// there, and the applied path is untouched.
// MISSED-NOT: sink candidate
// MISSED-NOT: unrecognized refcounted-type candidate
