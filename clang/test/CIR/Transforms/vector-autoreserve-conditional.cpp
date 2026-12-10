// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t.cir 2>&1 | FileCheck --check-prefix=REMARK %s
// RUN: FileCheck %s < %t.cir
//
// Diff #2: conditional (filter) push_back via a memory-guarded UPPER-BOUND
// reserve. A push inside cir.if / cir.ternary in a known-trip-count loop is
// sound to cover with reserve(N) as an upper bound (reserve N >= actual pushes;
// only cost is over-reservation). Gated as a MEMORY heuristic:
//   * range_for / size_bound: always allowed (N tracks a source container).
//   * const: allowed up to the element cap (4096).
//   * runtime invariant bound: rejected (unbounded over-reservation).
// Multiple pushes / nested loop still reject. Unconditional pushes still take
// the exact-reserve path (distinct remark).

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
  const T &operator[](size_type __n) const { return _start[__n]; }
  iterator begin() { return iterator(_start); }
  iterator end() { return iterator(_finish); }
};
} // namespace std

void force_inst(std::vector<int> &v) {
  v.reserve(1);
  (void)v.size();
}

// FIRE (upper bound): conditional push in a range-for.
// REMARK: remark: auto-inserted reserve() (upper bound; conditional push_back) before loop [-Rpass=cir-vector-reserve-opt]
void filterRangeFor(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z14filterRangeFor
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (auto &x : src)
    if (x > 0)
      out.push_back(x);
}

// FIRE (upper bound): conditional push in an `i < src.size()` loop.
// REMARK: remark: auto-inserted reserve() (upper bound; conditional push_back) before loop [-Rpass=cir-vector-reserve-opt]
void filterSizeBound(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z15filterSizeBound
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (size_t i = 0; i < src.size(); ++i)
    if (src[i] > 0)
      out.push_back(src[i]);
}

// FIRE (upper bound): nested conditionals.
// REMARK: remark: auto-inserted reserve() (upper bound; conditional push_back) before loop [-Rpass=cir-vector-reserve-opt]
void nestedCond(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z10nestedCond
  // CHECK: cir.call @{{.*}}reserve
  std::vector<int> out;
  for (auto &x : src)
    if (x > 0)
      if (x < 100)
        out.push_back(x);
}

// FIRE (upper bound): conditional push + break.
// REMARK: remark: auto-inserted reserve() (upper bound; conditional push_back) before loop [-Rpass=cir-vector-reserve-opt]
void condBreak(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z9condBreak
  // CHECK: cir.call @{{.*}}reserve
  std::vector<int> out;
  for (auto &x : src)
    if (x > 0) {
      out.push_back(x);
      break;
    }
}

// FIRE (upper bound): const trip count within the cap, conditional push.
// REMARK: remark: auto-inserted reserve() (upper bound; conditional push_back) before loop [-Rpass=cir-vector-reserve-opt]
void constFilter() {
  // CHECK-LABEL: cir.func {{.*}}@_Z11constFilter
  // CHECK: cir.call @{{.*}}reserve
  std::vector<int> out;
  for (int i = 0; i < 10; ++i)
    if (i & 1)
      out.push_back(i);
}

// EXACT (not upper bound): unconditional push still takes the exact path.
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void unconditionalExact(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z18unconditionalExact
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (auto &x : src)
    out.push_back(x);
}

// REJECT: more than one push per iteration (can exceed N).
// Addressable — a smarter analysis could reserve k·N for k unconditional
// pushes (here they are conditional, but the bucket is the drillable one).
// REMARK: remark: auto-reserve: more than one push_back per iteration [addressable] [-Rpass-missed=cir-vector-reserve-opt]
void multiPush(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z9multiPush
  // CHECK-NOT: cir.call @{{.*}}reserve
  std::vector<int> out;
  for (auto &x : src) {
    if (x > 0)
      out.push_back(x);
    if (x < 0)
      out.push_back(-x);
  }
}

// REJECT: conditional push with a huge constant trip count (above the cap).
// REMARK: remark: auto-reserve: conditional push with constant trip count above the upper-bound cap; skipping [addressable] [-Rpass-missed=cir-vector-reserve-opt]
void hugeConstFilter() {
  // CHECK-LABEL: cir.func {{.*}}@_Z15hugeConstFilter
  // CHECK-NOT: cir.call @{{.*}}reserve
  std::vector<int> out;
  for (int i = 0; i < 100000; ++i)
    if (i & 1)
      out.push_back(i);
}

// REJECT: conditional push with a runtime invariant bound (unbounded over-res).
// REMARK: remark: auto-reserve: conditional push with runtime invariant bound (unbounded over-reservation); skipping [fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void invariantFilter(unsigned n) {
  // CHECK-LABEL: cir.func {{.*}}@_Z15invariantFilter
  // CHECK-NOT: cir.call @{{.*}}reserve
  std::vector<int> out;
  for (unsigned i = 0; i < n; ++i)
    if (i & 1)
      out.push_back((int)i);
}
