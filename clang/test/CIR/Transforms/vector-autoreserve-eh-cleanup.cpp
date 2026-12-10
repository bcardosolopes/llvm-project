// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcxx-exceptions -fexceptions -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t.cir 2>&1 | FileCheck --check-prefix=REMARK %s
// RUN: FileCheck %s < %t.cir
//
// Diff #1 (companion): with exceptions ENABLED (the real-build default), a
// potentially-throwing push_back is wrapped in compiler-generated unwinding so
// the target vector is destroyed if push_back throws. The *body* of that
// wrapper is the normal path and runs unconditionally, so it must NOT be
// treated as a conditional push. Without this, the transform fires on ~no real
// loop (every throwing push_back is wrapped this way).
//
// On this base the wrapper is `cir.cleanup.scope { <body> } cleanup { <dtor> }`
// hoisted to enclose the whole declaration's live range (so it appears *before*
// the inserted reserve). Older bases emitted `cir.try synthetic cleanup` around
// the individual call instead; the pass still handles that form (see
// VectorReserveOpt.cpp), it is just not what CIRGen produces here anymore.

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
  ~vector(); // non-trivial dtor -> unwind cleanup around a throwing push_back
  void reserve(size_type __n);
  void push_back(const T &value); // may throw
  size_type size() const { return size_type(_finish - _start); }
  iterator begin() { return iterator(_start); }
  iterator end() { return iterator(_finish); }
};
} // namespace std

void force_inst(std::vector<int> &v) {
  v.reserve(1);
  (void)v.size();
}

// FIRE: throwing push_back in a range-for wrapped by an unwind cleanup.
// Verify the reserve is inserted and the push (inside the cleanup wrapper's
// normal-path body) is marked capacity-guaranteed.
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void eh_range_for(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z12eh_range_for
  // CHECK: cir.cleanup.scope
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call {{.*}}@{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (auto &x : src)
    out.push_back(x);
}
