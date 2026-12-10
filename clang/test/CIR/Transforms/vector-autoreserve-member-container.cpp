// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t.cir 2>&1 | FileCheck --check-prefix=REMARK %s
// RUN: FileCheck %s < %t.cir
//
// Diff #1: member/field-GEP distinctness in containerVsTarget. A range-for over
// a MEMBER/field/element container (the common real-world shape) must now FIRE:
// the push target is a fresh, provably-empty local, which can never be a
// member/element of another object, so such a container is provably distinct.
// True self-growth (iterating the same local vector) must still REJECT.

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

// Force instantiation of vector<int>::reserve (target) + size (source) so the
// range_for count is materializable.
void force_inst(std::vector<int> &v) {
  v.reserve(1);
  (void)v.size();
}

struct Inner {
  std::vector<int> vec;
};
struct Widget {
  std::vector<int> members;
  Inner inner;
  void fromMember();
  void fromNestedMember();
  void fromDifferentLocal();
  void selfGrowth();
};

// FIRE: range-for over `this->members` (member container).
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void Widget::fromMember() {
  // CHECK-LABEL: cir.func {{.*}}@_ZN6Widget10fromMember
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (auto &x : members)
    out.push_back(x);
}

// FIRE: range-for over nested member `this->inner.vec`.
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void Widget::fromNestedMember() {
  // CHECK-LABEL: cir.func {{.*}}@_ZN6Widget16fromNestedMember
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (auto &x : inner.vec)
    out.push_back(x);
}

// FIRE: range-for over a DIFFERENT local vector.
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void Widget::fromDifferentLocal() {
  // CHECK-LABEL: cir.func {{.*}}@_ZN6Widget18fromDifferentLocal
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> src;
  std::vector<int> out;
  for (auto &x : src)
    out.push_back(x);
}

// FIRE: range-for over a by-ref parameter container.
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void fromRefParam(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z12fromRefParam
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (auto &x : src)
    out.push_back(x);
}

// FIRE: range-for over a base-class member (derived-to-base access).
struct Base {
  std::vector<int> baseVec;
};
struct Derived : Base {
  void fromBaseMember();
};
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void Derived::fromBaseMember() {
  // CHECK-LABEL: cir.func {{.*}}@_ZN7Derived14fromBaseMember
  // CHECK: cir.call @{{.*}}reserve
  // CHECK: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (auto &x : baseVec)
    out.push_back(x);
}

// REJECT: true self-growth — iterating the same local vector we push into.
// Container root == target alloca. Now its own [fundamental]
// sub-reason (split out of the opaque trip-count-unresolved bucket).
// REMARK: remark: auto-reserve: loop iterates/bounds over the push-target vector itself (self-growth) [fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void Widget::selfGrowth() {
  // CHECK-LABEL: cir.func {{.*}}@_ZN6Widget10selfGrowth
  // CHECK-NOT: cir.call @{{.*}}reserve
  // CHECK-NOT: {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  for (auto &x : out)
    out.push_back(x);
}

// REJECT (unchanged): non-empty target (mutated before the loop over a member).
// REMARK: remark: auto-reserve: vector mutated before the loop {{.*}}[-Rpass-missed=cir-vector-reserve-opt]
void nonEmptyTarget(std::vector<int> &src) {
  // CHECK-LABEL: cir.func {{.*}}@_Z14nonEmptyTarget
  // CHECK-NOT: {cir.vector_capacity_guaranteed}
  std::vector<int> out;
  out.push_back(0);
  for (auto &x : src)
    out.push_back(x);
}
