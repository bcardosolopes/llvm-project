// Verify that -fclangir-opt-evaluate-only serializes the per-TU AGGREGATE
// opportunity snapshot (the CIR optimization ALWAYS_ENABLED_STATISTIC counters) into
// the .cir_opportunity object-file section as a distinct JSON document.
// Evaluate-only alone is enough to trigger the
// aggregate layer, without -fclangir-emit-pass-remarks=embed (the per-site
// layer), and it rides the same section/writer (takeOpportunityScanReport ->
// embedOpportunityScanReport). opt-aggregate-transform-mode.cpp covers =embed
// without evaluate-only.
//
// The counter dump is process-global; each cc1 invocation is its own
// process, so the values at TU end are exactly this TU's counts.

// --- evaluate-only writes the aggregate document into .cir_opportunity --------
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-opt-evaluate-only -fclangir-vector-reserve-opt \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-function-devirt \
// RUN:   -fclangir-refcount-opt -fclangir-move-opt \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -emit-obj %s -o %t.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.sect %t.o
// RUN: FileCheck %s --check-prefix=AGG --input-file=%t.sect

// The section is a single aggregate JSON document (NOT the per-site "records"
// shape emitted by =embed).
// AGG:      "version": 1
// AGG-NEXT: "kind": "aggregate"
// AGG-NEXT: "evaluate_only": true
//
// The vector-reserve-opt pass fired on this TU: 5 capacity checks eliminated
// (applied), and 1 rejected because the observed push count exceeds reserve().
// AGG:      "pass": "cir-vector-reserve-opt"
// AGG:      "applied": 5
// A per-reason reject bucket tagged addressable ...
// AGG:      "reason": "NumVRRejectedInitialSizeUnknown"
// AGG-NEXT: "category": "addressable"
// ... and one tagged fundamental with a nonzero count.
// AGG:      "reason": "NumVRRejectedPushExceedsReserve"
// AGG-NEXT: "category": "fundamental"
// AGG-NEXT: "count": 1

// --- flag disabled: no aggregate written by this path (byte-identical) --------
// Same enable flags, but WITHOUT -fclangir-opt-evaluate-only and without =embed:
// nothing writes the section, so it is absent from the object.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-vector-reserve-opt -fclangir-make-shared-stack-promo \
// RUN:   -fclangir-function-devirt -fclangir-refcount-opt -fclangir-move-opt \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -emit-obj %s -o %t.off.o
// RUN: llvm-readobj --section-headers %t.off.o | FileCheck %s --check-prefix=OFF
// OFF-NOT: cir_opportunity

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

// cir-vector-reserve-opt firing site: reserve(N) then exactly N push_backs ->
// each push_back's capacity check is provably redundant (3 eliminated).
void test_constant_sequential() {
  std::vector<int> v;
  v.reserve(3);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
}

// cir-vector-reserve-opt reject site: reserve(2) but 3 push_backs -> the first
// two checks are still eliminated (2 more applied), the third rejects with
// "observed push count exceeds the reserve() argument" (fundamental, count 1).
void test_push_exceeds_reserve() {
  std::vector<int> v;
  v.reserve(2);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
}
