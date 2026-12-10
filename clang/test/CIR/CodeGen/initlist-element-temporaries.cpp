// The elements of an initializer_list share one cir.cleanup.scope, whose
// landing pad serves every element's calls. A by-value argument temporary
// that an element builds therefore needs an active flag: false until the
// temporary is built, so that an exception from an earlier element does not
// destroy it. Reference temporaries of the same elements already had one.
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

struct Str {
  Str(const char *);
  Str(const Str &);
  ~Str();
};
struct Info {
  Info(int);
  Info(const Info &);
  ~Info();
};
Info mk(int);
struct P {
  P(Str, Info);
  ~P();
};
struct Map {
  Map(std::initializer_list<P>);
  ~Map();
};

void local() { Map m = {P(Str("a"), mk(1)), P(Str("b"), mk(2))}; }

// CHECK-LABEL: cir.func {{.*}}@_Z5localv()
// CHECK:         %[[S1:.*]] = cir.alloca !rec_Str, !cir.ptr<!rec_Str>, ["agg.tmp1"]
// CHECK:         %[[I1:.*]] = cir.alloca !rec_Info, !cir.ptr<!rec_Info>, ["agg.tmp2"]
// CHECK:         %[[S2:.*]] = cir.alloca !rec_Str, !cir.ptr<!rec_Str>, ["agg.tmp3"]
// CHECK:         %[[I2:.*]] = cir.alloca !rec_Info, !cir.ptr<!rec_Info>, ["agg.tmp4"]
// CHECK:         cir.cleanup.scope {
// CHECK:           cir.call exception @_ZN3StrC1EPKc(%[[S1]],
// CHECK-NEXT:      %[[T:.*]] = cir.const #true
// CHECK-NEXT:      cir.store {{.*}}%[[T]], %[[FS1:[0-9]+]]
// CHECK:           cir.call exception @_Z2mki(
// CHECK-NEXT:      cir.store {{.*}}, %[[I1]]
// CHECK-NEXT:      %[[T:.*]] = cir.const #true
// CHECK-NEXT:      cir.store {{.*}}%[[T]], %[[FI1:[0-9]+]]
// CHECK:           cir.call exception @_ZN1PC1E3Str4Info(
// CHECK:           cir.call exception @_ZN3StrC1EPKc(%[[S2]],
// CHECK-NEXT:      %[[T:.*]] = cir.const #true
// CHECK-NEXT:      cir.store {{.*}}%[[T]], %[[FS2:[0-9]+]]
// CHECK:           cir.call exception @_Z2mki(
// CHECK-NEXT:      cir.store {{.*}}, %[[I2]]
// CHECK-NEXT:      %[[T:.*]] = cir.const #true
// CHECK-NEXT:      cir.store {{.*}}%[[T]], %[[FI2:[0-9]+]]
// CHECK:           cir.call exception @_ZN1PC1E3Str4Info(
// CHECK:         } cleanup {
// CHECK-NEXT:      %[[A:.*]] = cir.load {{.*}}%[[FI2]]
// CHECK-NEXT:      cir.if %[[A]] {
// CHECK-NEXT:        cir.call @_ZN4InfoD1Ev(%[[I2]])
// CHECK:           %[[A:.*]] = cir.load {{.*}}%[[FS2]]
// CHECK-NEXT:      cir.if %[[A]] {
// CHECK-NEXT:        cir.call @_ZN3StrD1Ev(%[[S2]])
// CHECK:           %[[A:.*]] = cir.load {{.*}}%[[FI1]]
// CHECK-NEXT:      cir.if %[[A]] {
// CHECK-NEXT:        cir.call @_ZN4InfoD1Ev(%[[I1]])
// CHECK:           %[[A:.*]] = cir.load {{.*}}%[[FS1]]
// CHECK-NEXT:      cir.if %[[A]] {
// CHECK-NEXT:        cir.call @_ZN3StrD1Ev(%[[S1]])
