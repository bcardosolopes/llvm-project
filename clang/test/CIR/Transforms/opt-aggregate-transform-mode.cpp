// Verify that -fclangir-emit-pass-remarks=embed without
// -fclangir-opt-evaluate-only writes the per-TU AGGREGATE counter document into
// .cir_opportunity next to the per-site records. This is the shape a CI build
// with the CIR optimization transforms enabled produces: the counters are those of
// transforms that really ran, so the document says "evaluate_only": false.

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt -fclangir-refcount-opt \
// RUN:   -fclangir-move-opt -fclangir-dead-moved-from-dtor \
// RUN:   -fclangir-emit-pass-remarks=embed \
// RUN:   -emit-obj %s -o %t.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.sect %t.o
// RUN: FileCheck %s --check-prefix=AGG --input-file=%t.sect
// RUN: python3 %S/Inputs/check-opt-record-func-key.py %t.sect \
// RUN:   _Z24test_constant_sequentialv _Z25test_push_exceeds_reservev

// The per-site document comes first, then the aggregate.
// AGG:      "version": 2
// AGG:      "records"
// AGG:      "version": 1
// AGG-NEXT: "kind": "aggregate"
// AGG-NEXT: "evaluate_only": false
//
// Same counts as the evaluate-only run of these fixtures
// (opt-evaluate-only-aggregate.cpp): 5 checks eliminated, 1 rejected.
// AGG:      "pass": "cir-vector-reserve-opt"
// AGG:      "applied": 5
// AGG:      "reason": "NumVRRejectedPushExceedsReserve"
// AGG-NEXT: "category": "fundamental"
// AGG-NEXT: "count": 1

typedef __typeof__(sizeof(int)) size_t;

namespace std {

template <typename T> class vector {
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

void test_constant_sequential() {
  std::vector<int> v;
  v.reserve(3);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
}

void test_push_exceeds_reserve() {
  std::vector<int> v;
  v.reserve(2);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
}
