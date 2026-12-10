// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t.cir 2>&1 | FileCheck --check-prefix=REMARK %s
// RUN: FileCheck %s < %t.cir
//
// Phase 1 of the vector auto-reserve optimization: the VectorReserveOpt pass
// INSERTS reserve(N) before a push_back loop that has no prior reserve, then the
// existing capacity-check elimination composes on top (marks the push
// `cir.vector_capacity_guaranteed`).
//
// Covered trip classes (reserve-count strategy per shape):
//   - const:      N = the constant loop bound.
//   - invariant:  N = the loop-invariant integer bound (reloaded before loop).
//   - size_bound: N = container.size()  (for `i < c.size()`).
//   - range_for:  N = source.size()     (range-for / hoisted begin()..end()).
// Rejections (loc-only -Rpass-missed): conditional push, non-empty vector,
// self-iteration (self-growth), reserve not instantiated, etc.

typedef __typeof__(sizeof(int)) size_t;

namespace std {

template <typename T> struct __wrap_iter {
  T *p;
  __wrap_iter(T *q) : p(q) {}
  T &operator*() const { return *p; }
  __wrap_iter &operator++() {
    ++p;
    return *this;
  }
  bool operator!=(const __wrap_iter &o) const { return p != o.p; }
};

template <typename T> class vector {
  T *_start;
  T *_finish;
  T *_end_of_storage;

public:
  typedef T value_type;
  typedef size_t size_type;
  typedef __wrap_iter<T> iterator;

  vector() : _start(0), _finish(0), _end_of_storage(0) {}
  ~vector();

  void reserve(size_type __n);
  void push_back(const T &value);
  size_type size() const { return size_type(_finish - _start); }
  const T &operator[](size_type __n) const { return _start[__n]; }
  iterator begin() { return iterator(_start); }
  iterator end() { return iterator(_finish); }
};

} // namespace std

// Force instantiation of vector<int>::reserve so a linkable symbol exists in
// this TU (Phase 1 only synthesizes calls to already-instantiated reserve()).
void force_instantiation(std::vector<int> &v) { v.reserve(1); }

//===----------------------------------------------------------------------===//
// Positives: reserve(N) is inserted; the push is then capacity-guaranteed.
//===----------------------------------------------------------------------===//

// const trip count -> reserve(10).
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void loop_const() {
  // CHECK-LABEL: cir.func {{.*}}@_Z10loop_constv
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  for (int i = 0; i < 10; ++i)
    v.push_back(i);
}

// loop-invariant (unsigned) bound -> reserve(n). Signed bounds are rejected
// (could be negative -> reserve(huge)); unsigned bounds are always >= 0.
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void loop_invariant(unsigned n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z14loop_invariantj
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  for (unsigned i = 0; i < n; ++i)
    v.push_back((int)i);
}

// `i < src.size()` with src loop-invariant -> reserve(src.size()).
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void loop_size_bound(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z15loop_size_bound
  // CHECK: cir.call @{{.*}}size
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  for (int i = 0; i < src.size(); ++i)
    v.push_back(src[i]);
}

// range-for over a vector -> reserve(src.size()).
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void loop_range_for(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z14loop_range_for
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  for (int &x : src)
    v.push_back(x);
}

//===----------------------------------------------------------------------===//
// Negatives: no reserve inserted, no capacity-guaranteed attribute.
//===----------------------------------------------------------------------===//

// Conditional push_back with a small const trip count -> now FIRES as an
// UPPER-BOUND reserve (Diff #2): reserve(10) >= actual (<=5) pushes.
// REMARK: remark: auto-inserted reserve() (upper bound; conditional push_back) before loop [-Rpass=cir-vector-reserve-opt]
void conditional_push() {
  // CHECK-LABEL: cir.func {{.*}}@_Z16conditional_pushv
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  for (int i = 0; i < 10; ++i)
    if (i & 1)
      v.push_back(i);
}

// Vector mutated before the loop (not empty at entry) -> rejected.
// REMARK: remark: auto-reserve: vector mutated before the loop {{.*}}[-Rpass-missed=cir-vector-reserve-opt]
void non_empty() {
  // CHECK-LABEL: cir.func {{.*}}@_Z9non_emptyv
  // CHECK-NOT: cir.call @{{.*}}reserve
  // CHECK-NOT: {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  v.push_back(0);
  for (int i = 0; i < 10; ++i)
    v.push_back(i);
}

// Self-iteration: range-for over v while pushing into v (self-growth) ->
// rejected. Self-growth is its own [fundamental] sub-reason
// (split out of the opaque trip-count-unresolved bucket).
// REMARK: remark: auto-reserve: loop iterates/bounds over the push-target vector itself (self-growth) [fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void self_iter() {
  // CHECK-LABEL: cir.func {{.*}}@_Z9self_iterv
  // CHECK-NOT: cir.call @{{.*}}reserve
  // CHECK-NOT: {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  for (int &x : v)
    v.push_back(x);
}

unsigned opaque();

// Self-growth via `i < v.size()` sizing the SAME vector being pushed into.
// The self-growth exclusion resolves both the sized container and the push
// target (cast-aware) and, since they are the same alloca, rejects. Fail-safe.
// Categorized [fundamental] via the self-growth sub-reason.
// REMARK: remark: auto-reserve: loop iterates/bounds over the push-target vector itself (self-growth) [fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void size_self_growth() {
  // CHECK-LABEL: cir.func {{.*}}@_Z16size_self_growthv
  // CHECK-NOT: cir.call @{{.*}}reserve
  // CHECK-NOT: {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  for (unsigned i = 0; i < v.size(); ++i)
    v.push_back(v[i]);
}

// Unresolvable / opaque bound (`i < opaque()`) -> trip count not provable at
// loop entry -> rejected (fail-safe; never insert on a guessed count). This is
// the ONLY case that stays [addressable] after the split.
// REMARK: remark: auto-reserve: trip count not known at loop entry (opaque bound) [addressable] [-Rpass-missed=cir-vector-reserve-opt]
void opaque_bound() {
  // CHECK-LABEL: cir.func {{.*}}@_Z12opaque_boundv
  // CHECK-NOT: cir.call @{{.*}}reserve
  // CHECK-NOT: {cir.vector_capacity_guaranteed}
  std::vector<int> v;
  for (unsigned i = 0; i < opaque(); ++i)
    v.push_back((int)i);
}
