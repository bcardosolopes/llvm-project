// A copy consumed by a by-value or rvalue sink stays. Without it the sink
// would take the source's own owner: in a loop that does not also hold the
// source, the next iteration would read an empty source, and in any case the
// object could die with the sink's holder while a raw pointer into it is
// still used.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -Oz -fclangir-refcount-opt \
// RUN:   -I %S/Inputs -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

#include "refcount-opt-intrusive.h"

namespace std {
template <class T> class vector {
public:
  void push_back(T &&x);
};
} // namespace std

using webrtc::scoped_refptr;
std::vector<scoped_refptr<Obj>> g_vec;

// CHECK-LABEL: cir.func {{.*}}@_Z8loopSinkv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
int loopSink() {
  scoped_refptr<Obj> src(new Obj(5));
  int sum = 0;
  for (int i = 0; i < 3; ++i) {
    sum += src ? src->v : 1000;
    scoped_refptr<Obj> c = src;
    g_vec.push_back(std::move(c));
  }
  return sum;
}

// The source lives in the loop body, dead after the sink; the copy stays too.
// CHECK-LABEL: cir.func {{.*}}@_Z15sourceInTheLoopv(
// CHECK: cir.call {{.*}}@_ZN6webrtc13scoped_refptrI3ObjEC1ERKS2_(
// CHECK: cir.return
void sourceInTheLoop() {
  for (int i = 0; i < 3; ++i) {
    scoped_refptr<Obj> src(new Obj(i));
    scoped_refptr<Obj> c = src;
    g_vec.push_back(std::move(c));
  }
}
