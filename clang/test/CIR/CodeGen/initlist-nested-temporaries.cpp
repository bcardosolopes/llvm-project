// The elements of an initializer_list nested in an element of another list
// build full-expression temporaries (here the defaulted `const Alloc &`
// argument of `T`), which live to the end of the full expression. The calls
// that the outer element makes after the nested list (its own `V` constructor)
// and the later elements of the outer list unwind to the landing pad of the
// outer list's shared scope. That pad must destroy the temporaries, each under
// its active flag.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fcxx-exceptions -fexceptions -std=c++17 -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

namespace std {
template <class E> class initializer_list {
  const E *b_;
  decltype(sizeof(0)) s_;

public:
  initializer_list() : b_(nullptr), s_(0) {}
};
} // namespace std

struct Alloc {
  Alloc();
  ~Alloc();
};
struct T {
  T(int, const Alloc & = Alloc());
  ~T();
};
struct V {
  V(std::initializer_list<T>);
  ~V();
};
void sink(std::initializer_list<V>);

void build() { sink({V{T(1), T(2)}, V{T(3)}}); }

// CHECK-LABEL: cir.func {{.*}}@_Z5buildv()
// CHECK:         %[[A1:.*]] = cir.alloca !rec_Alloc, !cir.ptr<!rec_Alloc>, ["ref.tmp2"]
// CHECK:         %[[A2:.*]] = cir.alloca !rec_Alloc, !cir.ptr<!rec_Alloc>, ["ref.tmp3"]
// CHECK:         cir.cleanup.scope {
// CHECK:           cir.cleanup.scope {
// CHECK:             cir.call exception @_ZN5AllocC1Ev(%[[A1]])
// CHECK-NEXT:        %[[T1:.*]] = cir.const #true
// CHECK-NEXT:        cir.store align(1) %[[T1]], %[[F1:[0-9]+]]
// CHECK:             cir.call exception @_ZN5AllocC1Ev(%[[A2]])
// CHECK-NEXT:        %[[T2:.*]] = cir.const #true
// CHECK-NEXT:        cir.store align(1) %[[T2]], %[[F2:[0-9]+]]
// CHECK:           } cleanup {
// CHECK:           cir.call exception @_ZN1VC1ESt16initializer_listI1TE(
// CHECK:           cir.call exception @_ZN1VC1ESt16initializer_listI1TE(
// CHECK:         } cleanup {
// CHECK-NOT:       @_Z4sink
// CHECK:           %[[L2:.*]] = cir.load align(1) %[[F2]]
// CHECK-NEXT:      cir.if %[[L2]] {
// CHECK-NEXT:        cir.call @_ZN5AllocD1Ev(%[[A2]])
// CHECK-NOT:       @_Z4sink
// CHECK:           %[[L1:.*]] = cir.load align(1) %[[F1]]
// CHECK-NEXT:      cir.if %[[L1]] {
// CHECK-NEXT:        cir.call @_ZN5AllocD1Ev(%[[A1]])
// CHECK-NOT:       @_Z4sink
// CHECK:           cir.call @_ZN1VD1Ev(
// CHECK:         cir.call exception @_Z4sinkSt16initializer_listI1VE(
