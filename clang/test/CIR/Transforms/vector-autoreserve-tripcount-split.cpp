// The auto-reserve "trip count unresolved" bucket was split so
// its fundamental sub-reasons (self-growth, non-canonical induction variable)
// are categorized [fundamental] and no longer inflate the addressable share.
// Only a genuinely opaque bound stays [addressable]. This test pins the
// per-shape reject remark + its category marker AND the per-reason
// ALWAYS_ENABLED_STATISTIC counter dump.
//
// REQUIRES: asserts
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-vector-reserve-opt \
// RUN:   -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt \
// RUN:   -print-stats -emit-cir %s -o /dev/null 2>&1 | FileCheck %s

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
  typedef size_t size_type;
  typedef __wrap_iter<T> iterator;
  vector() : _start(0), _finish(0), _end_of_storage(0) {}
  ~vector();
  void reserve(size_type __n);
  void push_back(const T &value);
  size_type size() const { return size_type(_finish - _start); }
  iterator begin() { return iterator(_start); }
  iterator end() { return iterator(_finish); }
};
} // namespace std

void force_inst(std::vector<int> &v) {
  v.reserve(1);
  (void)v.size();
}

//===----------------------------------------------------------------------===//
// FUNDAMENTAL: self-growth — the loop iterates over the SAME vector it pushes
// to. Reserving Σ trips would need to model the target growing as we push.
//===----------------------------------------------------------------------===//
// CHECK-DAG: remark: auto-reserve: loop iterates/bounds over the push-target vector itself (self-growth) [fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void reject_self_growth() {
  std::vector<int> v;
  for (auto &x : v)
    v.push_back(x);
}

//===----------------------------------------------------------------------===//
// FUNDAMENTAL: non-canonical induction variable — `i` starts at 2, so the trip
// count is not the bound `10`; reserving `bound` would over-reserve and (more
// importantly for the composed check-elim) the bound is not the trip count.
//===----------------------------------------------------------------------===//
// CHECK-DAG: remark: auto-reserve: non-canonical induction variable (not count-up from 0 by 1) [fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void reject_non_canonical_iv() {
  std::vector<int> v;
  for (int i = 2; i < 10; ++i)
    v.push_back(i);
}

//===----------------------------------------------------------------------===//
// Per-reason ALWAYS_ENABLED_STATISTIC counters surface in the -print-stats dump.
//===----------------------------------------------------------------------===//
// CHECK-DAG: cir-vector-reserve-opt {{.*}} loop iterates/bounds over the push-target vector itself (self-growth)
// CHECK-DAG: cir-vector-reserve-opt {{.*}} non-canonical induction variable (not count-up from 0 by 1)
