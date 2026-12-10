// Verify the reserve(N) auto-insert pre-step of the VectorReserveOpt pass
// (cir-vector-reserve-opt) is fully instrumented:
//
//   * a positive auto-insert emits an "applied" remark AND bumps the
//     NumVRReserveInserted ALWAYS_ENABLED_STATISTIC counter;
//   * each reject gate emits a categorized -Rpass-missed remark carrying the
//     right [fundamental]/[addressable] marker AND bumps its own per-reason
//     ALWAYS_ENABLED_STATISTIC counter.
//
// The reject cases exercised here are:
//   - reserve() not instantiated in the TU  -> [addressable]  (a lift-able
//     limitation: CIRGen could force-instantiate reserve()).
//   - more than one push_back per iteration -> [addressable] (k
//     unconditional pushes make reserve(k·N) an exact count, so a smarter
//     analysis could capture this — the drillable bucket).
//
// A *conditional* push_back is NOT a reject: it takes the upper-bound
// auto-insert path (reserve = trip count >= actual pushes), with its own
// applied remark and counter.
//
// The counter dump needs an asserts build with -print-stats; the remark checks
// run on any build. Statistics print at exit while remarks stream during the
// pass, so match everything order-independently with CHECK-DAG.
//
// REQUIRES: asserts
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-vector-reserve-opt \
// RUN:   -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt \
// RUN:   -print-stats -emit-cir %s -o /dev/null 2>&1 | FileCheck %s

typedef __typeof__(sizeof(int)) size_t;

namespace std {

template <typename T> class vector {
  T *_start;
  T *_finish;
  T *_end_of_storage;

public:
  typedef size_t size_type;

  vector() : _start(0), _finish(0), _end_of_storage(0) {}
  ~vector();

  void reserve(size_type __n);
  void push_back(const T &value);
  size_type size() const { return size_type(_finish - _start); }
};

} // namespace std

// Force instantiation of vector<int>::reserve so a linkable symbol exists in
// this TU. vector<double>::reserve is deliberately left un-instantiated.
void force_instantiation(std::vector<int> &v) { v.reserve(1); }

//===----------------------------------------------------------------------===//
// Positive: const trip count, reserve() instantiated -> auto-insert applies.
//===----------------------------------------------------------------------===//
// CHECK-DAG: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void applied_const() {
  std::vector<int> v;
  for (int i = 0; i < 10; ++i)
    v.push_back(i);
}

//===----------------------------------------------------------------------===//
// Reject (addressable): reserve() not instantiated for vector<double>.
//===----------------------------------------------------------------------===//
// CHECK-DAG: remark: auto-reserve: vector::reserve not instantiated in this TU [addressable] [-Rpass-missed=cir-vector-reserve-opt]
void reject_no_reserve_func() {
  std::vector<double> v;
  for (int i = 0; i < 10; ++i)
    v.push_back((double)i);
}

//===----------------------------------------------------------------------===//
// Applied (upper bound): conditional push_back — the trip count is still an
// upper bound on the pushes, so reserve() is auto-inserted speculatively.
//===----------------------------------------------------------------------===//
// CHECK-DAG: remark: auto-inserted reserve() (upper bound; conditional push_back) before loop [-Rpass=cir-vector-reserve-opt]
void applied_conditional_push() {
  std::vector<int> v;
  for (int i = 0; i < 10; ++i)
    if (i & 1)
      v.push_back(i);
}

//===----------------------------------------------------------------------===//
// Reject (addressable): more than one push_back per iteration — reserve(k·N)
// for k pushes is an exact count a smarter analysis could capture.
//===----------------------------------------------------------------------===//
// CHECK-DAG: remark: auto-reserve: more than one push_back per iteration [addressable] [-Rpass-missed=cir-vector-reserve-opt]
void reject_multi_push() {
  std::vector<int> v;
  for (int i = 0; i < 10; ++i) {
    v.push_back(i);
    v.push_back(i + 1);
  }
}

//===----------------------------------------------------------------------===//
// ALWAYS_ENABLED_STATISTIC counters (surface in the -print-stats dump).
//===----------------------------------------------------------------------===//
// CHECK-DAG: cir-vector-reserve-opt {{.*}} reserve(N) auto-inserted before a push_back loop (applied)
// CHECK-DAG: cir-vector-reserve-opt {{.*}} reserve(N) auto-inserted as an UPPER BOUND before a loop with a conditional push_back (applied)
// CHECK-DAG: cir-vector-reserve-opt {{.*}} reserve() not instantiated in this TU
// CHECK-DAG: cir-vector-reserve-opt {{.*}} more than one push_back per iteration (addressable: reserve k*N)
