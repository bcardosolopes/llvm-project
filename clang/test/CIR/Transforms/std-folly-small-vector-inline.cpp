// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-stats -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=STATS
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CLONE
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-stats %s -o %t.off.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF

// Verifies inline representation (`!isExtern()`), destructor elision, inline
// access/copy specialization, and `MaxInline` tracking for `folly::small_vector`
// under opt-in `-cir-std-model-folly -cir-std-models-audited=...,folly`.

using size_t = __SIZE_TYPE__;

extern "C" void free_heap_stub(void *);
extern "C" void destroy_elem_stub(int *);

namespace folly {
namespace detail {

template <class SizeType, bool ShouldUseHeap, bool AlwaysUseHeap>
struct IntegralSizePolicyBase {
  static constexpr SizeType kExternMask =
      (ShouldUseHeap || AlwaysUseHeap)
          ? (SizeType(1) << (sizeof(SizeType) * 8 - 1))
          : 0;
  SizeType size_ = 0;

  IntegralSizePolicyBase() = default;
  size_t doSize() const { return AlwaysUseHeap ? size_ : size_ & ~kExternMask; }
  // Intentionally non-noexcept (matches folly/container/small_vector.h).
  size_t isExtern() const { return AlwaysUseHeap || (kExternMask & size_); }
};

template <class SizeType, bool ShouldUseHeap, bool AlwaysUseHeap>
struct IntegralSizePolicy
    : public IntegralSizePolicyBase<SizeType, ShouldUseHeap, AlwaysUseHeap> {};

} // namespace detail

template <class Value, size_t RequestedMaxInline = 1, class Policy = void>
class small_vector
    : private detail::IntegralSizePolicy<size_t, true,
                                         RequestedMaxInline == 0> {
public:
  static constexpr size_t MaxInline =
      RequestedMaxInline == 0
          ? 0
          : (sizeof(Value *) / sizeof(Value) > RequestedMaxInline
                 ? sizeof(Value *) / sizeof(Value)
                 : RequestedMaxInline);

private:
  struct Data {
    Value *heap_ = nullptr;
    size_t cap_ = 0;
    Value buf_[MaxInline > 0 ? MaxInline : 1];
    Value *heap() noexcept { return heap_; }
    const Value *heap() const noexcept { return heap_; }
    Value *buffer() noexcept { return buf_; }
    const Value *buffer() const noexcept { return buf_; }
    size_t getCapacity() const { return cap_; }
  } u;

  void makeSize(size_t newSize);
  void copyWholeInlineStorageTrivial(const small_vector &o);

  void freeHeap() {
    if (!this->isExtern() || !u.heap_)
      return;
    free_heap_stub(u.heap_);
  }

  static void destroyRange(Value *first, Value *last) {
    if constexpr (!__is_trivially_destructible(Value)) {
      for (Value *p = first; p != last; ++p)
        p->~Value();
    }
  }

  void destroy() {
    destroyRange(begin(), end());
    freeHeap();
  }

public:
  small_vector() = default;
  explicit small_vector(size_t n);
  small_vector(const small_vector &o) {
    if (!o.isExtern()) {
      copyWholeInlineStorageTrivial(o);
      return;
    }
    makeSize(o.size());
  }
  ~small_vector() noexcept { destroy(); }

  size_t size() const { return this->doSize(); }
  bool empty() const { return !size(); }
  size_t capacity() const {
    if (this->isExtern())
      return u.getCapacity();
    return MaxInline;
  }
  Value *data() noexcept { return this->isExtern() ? u.heap() : u.buffer(); }
  const Value *data() const noexcept {
    return this->isExtern() ? u.heap() : u.buffer();
  }
  Value *begin() { return data(); }
  Value *end() { return data() + size(); }
  Value &operator[](size_t i) { return data()[i]; }

  void reserve(size_t n) { makeSize(n); }
  void shrink_to_fit();
  void swap(small_vector &o) noexcept {
    // Two separate isExtern() checks wrapped in synthetic noexcept cir.try
    // blocks, mirroring real folly::small_vector::swap().
    if (!this->isExtern() && !o.isExtern())
      return;
    if (this->isExtern())
      this->freeHeap();
    this->size_ = o.size_;
  }

  void push_back(const Value &x) {
    if (size() == capacity())
      makeSize(size() + 1);
    data()[this->size_++] = x;
  }
};

} // namespace folly

struct NonTrivial {
  int v;
  ~NonTrivial() { destroy_elem_stub(&v); }
};

// 1. Inline trivially destructible small_vector: dtor is completely elided on
//    the normal path, data() and capacity() specialize with isExtern() == 0,
//    and push_back is no-grow.
// CIR-LABEL: cir.func dso_local @_Z17sv_inline_trivialii
// CIR: 9push_backERKi.spec.
// CIR: 8capacityEv.spec.
// CIR: 4dataEv.spec.
// CIR: EixEm.spec.
// CIR: cir.resume
// CIR-NOT: D1Ev
// CIR-NOT: D2Ev
// CIR: cir.return
int sv_inline_trivial(int a, int b) {
  folly::small_vector<int, 4> v;
  v.push_back(a);
  v.push_back(b);
  return int(v.capacity()) + v.data()[0] + v[1];
}

// 2. Copy of inline small_vector: copy ctor specializes to inline fast path and
//    both normal-path destructors are elided.
// CIR-LABEL: cir.func dso_local @_Z14sv_inline_copyii
// CIR: C1ERKS1_.spec.
// CIR: EixEm.spec.
// CIR: EixEm.spec.
// CIR: cir.binop(add
// CIR-NOT: D1Ev
// CIR-NOT: D2Ev
// CIR: cir.return
int sv_inline_copy(int a, int b) {
  folly::small_vector<int, 4> v;
  v.push_back(a);
  v.push_back(b);
  folly::small_vector<int, 4> copy(v);
  return copy[0] + copy[1];
}

// 3. Inline small_vector<char, 1>: MaxInline == 8 (read directly from static
//    constexpr MaxInline), so 5 push_backs stay inline and elide dtor.
// CIR-LABEL: cir.func dso_local @_Z17sv_char_maxinlinec
// CIR: 9push_backERKc.spec.
// CIR: EixEm.spec.
// CIR: cir.resume
// CIR-NOT: D1Ev
// CIR-NOT: D2Ev
// CIR: cir.return
int sv_char_maxinline(char c) {
  folly::small_vector<char, 1> v;
  v.push_back(c);
  v.push_back(c);
  v.push_back(c);
  v.push_back(c);
  v.push_back(c);
  return int(v.size()) + v[0];
}

// 4. Non-trivially destructible elements: dtor MUST NOT be elided (must still
//    run element destructors), though data/[]/freeHeap still specialize.
// CIR-LABEL: cir.func dso_local @_Z20sv_inline_nontrivialRK10NonTrivial
// CIR: D1Ev.spec.
// CIR: cir.return
int sv_inline_nontrivial(const NonTrivial &x) {
  folly::small_vector<NonTrivial, 4> v;
  v.push_back(x);
  return v[0].v;
}

// 5. Spilling past MaxInline (5 > 4): dtor MUST NOT be elided.
// CIR-LABEL: cir.func dso_local @_Z14sv_spills_heapi
// CIR: D1Ev(
// CIR: cir.return
int sv_spills_heap(int x) {
  folly::small_vector<int, 4> v;
  v.push_back(x);
  v.push_back(x);
  v.push_back(x);
  v.push_back(x);
  v.push_back(x);
  return v[4];
}

// 6. RequestedMaxInline == 0 (AlwaysUseHeap = true): never Short, dtor kept.
// CIR-LABEL: cir.func dso_local @_Z14sv_zero_inlinei
// CIR-NOT: .spec.
// CIR: D1Ev(
// CIR: cir.return
int sv_zero_inline(int x) {
  folly::small_vector<int, 0> v;
  v.push_back(x);
  return int(v.capacity()) + v[0];
}

// 7. Dynamic reserve(n): rep becomes Unknown, dtor MUST NOT be elided.
// CIR-LABEL: cir.func dso_local @_Z14sv_dyn_reservem
// CIR: D1Ev(
// CIR: cir.return
int sv_dyn_reserve(size_t n) {
  folly::small_vector<int, 4> v;
  v.reserve(n);
  v.push_back(1);
  return v[0];
}

// 8. Swap with heap small_vector: v1 receives heap buffer, dtor MUST stay.
// CIR-LABEL: cir.func dso_local @_Z12sv_swap_heapv
// CIR: D1Ev(
// CIR: cir.return
int sv_swap_heap() {
  folly::small_vector<int, 4> v1;
  v1.push_back(1);
  folly::small_vector<int, 4> v2(10);
  v1.swap(v2);
  return v1[0];
}

// 9. Caller-driven callee specialization for inline small_vector:
//    read-only private helper specializes data()/capacity() onto inline buffer,
//    while a spilling helper and an aliased-param helper keep post-spill data()
//    unspecialized.
static int sv_ro_helper(const folly::small_vector<int, 4> &v) {
  return int(v.capacity()) + v.data()[0];
}
// CIR-LABEL: cir.func dso_local @_Z16sv_callee_inlinei
// CIR: cir.call {{.*}}@_ZL12sv_ro_helperRKN5folly12small_vectorIiLm4EvEE.spec.
// CIR: cir.return
int sv_callee_inline(int x) {
  folly::small_vector<int, 4> v;
  v.push_back(x);
  return sv_ro_helper(v);
}

static int sv_spill_helper(folly::small_vector<int, 4> &v) {
  int before = v.data()[0];
  v.reserve(10);
  return before + v.data()[0];
}
// CIR-LABEL: cir.func dso_local @_Z15sv_callee_spilli
// CIR: cir.call {{.*}}@_ZL15sv_spill_helperRN5folly12small_vectorIiLm4EvEE.spec.
// CIR: cir.return
int sv_callee_spill(int x) {
  folly::small_vector<int, 4> v;
  v.push_back(x);
  return sv_spill_helper(v);
}

static int sv_alias_helper(const folly::small_vector<int, 4> &a,
                           folly::small_vector<int, 4> &b) {
  b.reserve(10);
  return a.data()[0];
}
// CIR-LABEL: cir.func dso_local @_Z15sv_callee_aliasi
// CIR: cir.call {{.*}}@_ZL15sv_alias_helperRKN5folly12small_vectorIiLm4EvEERS1_(
// CIR: cir.return
int sv_callee_alias(int x) {
  folly::small_vector<int, 4> v;
  v.push_back(x);
  return sv_alias_helper(v, v);
}

// Regression test for SpecializeContext cache invalidation: swap() contains
// multiple isExtern() checks inside synthetic terminate cir.try blocks; erasing
// the first try must invalidate ctx.writers before checking the second.
static int sv_swap_helper(folly::small_vector<int, 4> &v,
                          folly::small_vector<int, 4> &big) {
  int before = v.data()[0];
  v.swap(big);
  return before + v.data()[0];
}
// CIR-LABEL: cir.func dso_local @_Z14sv_callee_swapi
// CIR: cir.call {{.*}}@_ZL14sv_swap_helperRN5folly12small_vectorIiLm4EvEES2_.spec.
// CIR: cir.return
int sv_callee_swap(int x) {
  folly::small_vector<int, 4> v;
  v.push_back(x);
  folly::small_vector<int, 4> big(10);
  return sv_swap_helper(v, big);
}

// Specialized clones fold isExtern() away completely:
// CLONE-LABEL: cir.func internal private @_ZN5folly12small_vectorIiLm4EvE4dataEv.spec.
// CLONE-NOT: isExtern
// CLONE-NOT: 4heapEv
// CLONE: 6bufferEv
// CLONE: cir.return
//
// CLONE-LABEL: cir.func internal private @_ZNK5folly12small_vectorIiLm4EvE8capacityEv.spec.
// CLONE-NOT: isExtern
// CLONE-NOT: getCapacity
// CLONE: cir.return
//
// CLONE-LABEL: cir.func internal private @_ZN5folly12small_vectorIiLm4EvEC2ERKS1_.spec.
// CLONE-NOT: isExtern
// CLONE-NOT: makeSize
// CLONE: copyWholeInlineStorageTrivial
// CLONE: cir.return
//
// CLONE-LABEL: cir.func internal private @_ZN5folly12small_vectorI10NonTrivialLm4EvE7destroyEv.spec.
// CLONE: 5beginEv.spec.
// CLONE: 3endEv.spec.
// CLONE: 12destroyRange
// CLONE: 8freeHeapEv(
// CLONE: cir.return
//
// CLONE-LABEL: cir.func internal private {{.*}}@_ZL12sv_ro_helperRKN5folly12small_vectorIiLm4EvEE.spec.
// CLONE: 8capacityEv.spec.
// CLONE: 4dataEv.spec.
// CLONE: cir.return
//
// CLONE-LABEL: cir.func internal private {{.*}}@_ZL15sv_spill_helperRN5folly12small_vectorIiLm4EvEE.spec.
// CLONE: 4dataEv.spec.
// CLONE: 7reserveEm(
// CLONE: 4dataEv(
// CLONE: cir.return

// STATS: "xform.callee_replaced":3,"xform.callee_specialized":3,"xform.copy_short":1,"xform.dtor_elided":6,"xform.dtor_specialized":1,"xform.inline_access":7
// OFF-NOT: folly.small_vector
// OFF-NOT: "xform.dtor_elided"
