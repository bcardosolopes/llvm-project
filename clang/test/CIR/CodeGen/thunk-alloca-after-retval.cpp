// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O1 \
// RUN:   -disable-llvm-passes -fclangir -emit-cir %s -o %t-x86.cir
// RUN: FileCheck --input-file=%t-x86.cir %s

// startThunk erases the unused `__retval` slot of a thunk with a scalar
// result. The builder caches the last alloca it inserted as the place for
// the next one, so the erase must drop that entry: otherwise the call's
// temporary for the coerced complex argument was placed after a freed op,
// at a place that depended on the heap.

struct A { virtual int f(_Complex float x); };
struct B { virtual void g(); };
struct C : B, A { int f(_Complex float x) override; };
int C::f(_Complex float x) { return 0; }

// CHECK-LABEL: cir.func {{.*}}@_ZThn8_N1C1fECf(
// CHECK-NEXT:    cir.alloca !cir.ptr<!rec_C>, {{.*}}["this", init]
// CHECK-NEXT:    cir.alloca !cir.complex<!cir.float>, {{.*}}["x", init]
// CHECK-NEXT:    %[[TMP:.*]] = cir.alloca !cir.complex<!cir.float>, {{.*}}["coerce"]
// CHECK:         cir.store {{.*}}, %[[TMP]]
// CHECK:         cir.load {{.*}} %[[TMP]]
// CHECK:         cir.call tail @_ZN1C1fECf(
