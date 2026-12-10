// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -fclangir -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -fclangir -emit-cir -mllvm -cir-record-layout-facts %s -o %t.cir
// RUN: cir-translate --cir-to-llvmir %t.cir -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -emit-llvm %s -o - | FileCheck %s
//
// AAPCS64 homogeneous aggregates made of arrays of records, arrays of
// complex values and nested arrays, with empty members, as classic clang
// classifies them. The second run lowers CIR text, which has no AST: the
// serialized record facts tell which members are empty.

struct F2 { float x, y; };
struct E {};

// CHECK-LABEL: define {{.*}}void @_Z6take_a1A([4 x float] alignstack(8)
// CHECK-LABEL: define {{.*}}%struct.A @_Z5get_av()
struct A { F2 p[2]; };
void take_a(A) {}
A get_a() { return {}; }

// CHECK-LABEL: define {{.*}}void @_Z6take_b1B([3 x float] alignstack(8)
struct B { F2 p[1]; float z; };
void take_b(B) {}

// CHECK-LABEL: define {{.*}}void @_Z6take_c1C([4 x float] alignstack(8)
struct C { F2 p[2][1]; };
void take_c(C) {}

// CHECK-LABEL: define {{.*}}void @_Z6take_d1D([2 x double] alignstack(8)
// CHECK-LABEL: define {{.*}}%struct.D @_Z5get_dv()
struct D { struct { double d; } a[2]; };
void take_d(D) {}
D get_d() { return {}; }

// Four doubles through two levels of arrays of records.
// CHECK-LABEL: define {{.*}}void @_Z6take_g1G([4 x double] alignstack(8)
struct G { D a[2]; };
void take_g(G) {}

// CHECK-LABEL: define {{.*}}void @_Z9take_cplx4Cplx([4 x float] alignstack(8)
struct Cplx { _Complex float c[2]; };
void take_cplx(Cplx) {}

typedef float v2f __attribute__((vector_size(8)));
struct V { v2f v; };
// CHECK-LABEL: define {{.*}}void @_Z6take_w1W([2 x <2 x float>] alignstack(8)
struct W { V a[2]; };
void take_w(W) {}

// `_Float16` and `__bf16` have the same size, so they are one base type.
// CHECK-LABEL: define {{.*}}void @_Z6take_h1H([2 x half] alignstack(8)
struct H { _Float16 a; __bf16 b; };
void take_h(H) {}

// An empty member with [[no_unique_address]] is ignored; an array of them
// is not empty, so the record is not homogeneous.
// CHECK-LABEL: define {{.*}}void @_Z6take_n1N([2 x float] alignstack(8)
struct N { [[no_unique_address]] E e; float x, y; };
void take_n(N) {}
// CHECK-LABEL: define {{.*}}void @_Z7take_na2NA([2 x i64]
struct NA { [[no_unique_address]] E e[2]; float x, y; };
void take_na(NA) {}

// An empty base is ignored.
// CHECK-LABEL: define {{.*}}void @_Z9take_base4Base([2 x float] alignstack(8)
struct Base : E { float x, y; };
void take_base(Base) {}

// A zero-length array rules a record out.
// CHECK-LABEL: define {{.*}}void @_Z6take_z1Z(i64
struct Z { float a[0]; float x; };
void take_z(Z) {}

// Five members are too many.
// CHECK-LABEL: define {{.*}}void @_Z9take_five4Five(ptr
struct Five { F2 p[2]; float z; };
void take_five(Five) {}
