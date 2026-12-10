// Verify that the vector-reserve-opt (cir-vector-reserve-opt) pass routes its
// applied remark through the canonical cir::emitOptimizationRemark helper, so
// it:
//   * carries the `cir-vector-reserve-opt` pass name and is filterable by
//     -Rpass=, and
//   * is gated by -fclangir-emit-pass-remarks (no unconditional stderr noise).
//
// Uses the minimal std::vector shape the matcher recognizes (same as
// vector-reserve-opt.cpp).
//
// With the flag on (and -Rpass=cir-vector-reserve-opt) the applied "firing"
// remark surfaces, tagged with the pass name.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir-vector-reserve-opt -emit-cir %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LOUD
//
// Without -fclangir-emit-pass-remarks (and without -Rpass), the applied remark
// is silently dropped -- no unconditional stderr noise.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt -emit-cir %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=SILENT --allow-empty

typedef __typeof__(sizeof(int)) size_t;

namespace std {

template <typename T>
class vector {
  T *_start;
  T *_finish;
  T *_end_of_storage;

public:
  typedef T value_type;
  typedef size_t size_type;

  vector() : _start(0), _finish(0), _end_of_storage(0) {}
  ~vector();

  size_t size() const { return size_t(_finish - _start); }
  size_t capacity() const { return size_t(_end_of_storage - _start); }

  void reserve(size_type __n);
  void push_back(const T &value);
};

} // namespace std

// cir-vector-reserve-opt firing site: reserve(N) then exactly N push_backs ->
// the capacity check on each push_back is provably redundant.
void test_constant_sequential() {
  std::vector<int> v;
  v.reserve(3);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
}

// LOUD-DAG: remark: eliminated capacity check{{.*}}-Rpass=cir-vector-reserve-opt

// SILENT-NOT: eliminated capacity check
