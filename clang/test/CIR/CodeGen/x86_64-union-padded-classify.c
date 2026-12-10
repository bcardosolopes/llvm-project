// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -O0 -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -O0 -emit-llvm %s -o - | FileCheck %s
//
// A union whose storage member (the most aligned one) is smaller than the
// union has a trailing padding member in CIR, at offset 0 like every union
// member. It is not a field: it must not make an eightbyte INTEGER, and an
// eightbyte past the storage member has no floating point type, so its SSE
// coercion type is `double`, as classic clang classifies the union's fields.

union DF4 { double a; float b[4]; };
union DF3 { double a; float b[3]; };
union IH8 { int a; _Float16 b[8]; };
union FH8 { float a; _Float16 b[8]; };
union F2H6 { float a[2]; _Float16 b[6]; };
union F3H8 { float a[3]; _Float16 b[8]; };
union F4V2 { float a[4]; float __attribute__((vector_size(8))) b; };

// CHECK: define {{.*}}{ double, double } @df4(double {{.*}}, double
union DF4 df4(union DF4 x) { return x; }
// CHECK: define {{.*}}{ double, double } @df3(double {{.*}}, double
union DF3 df3(union DF3 x) { return x; }
// CHECK: define {{.*}}{ i64, double } @ih8(i64 {{.*}}, double
union IH8 ih8(union IH8 x) { return x; }
// CHECK: define {{.*}}{ float, double } @fh8(float {{.*}}, double
union FH8 fh8(union FH8 x) { return x; }
// CHECK: define {{.*}}{ <2 x float>, double } @f2h6(<2 x float> {{.*}}, double
union F2H6 f2h6(union F2H6 x) { return x; }
// CHECK: define {{.*}}{ <2 x float>, float } @f3h8(<2 x float> {{.*}}, float
union F3H8 f3h8(union F3H8 x) { return x; }
// CHECK: define {{.*}}{ double, double } @f4v2(double {{.*}}, double
union F4V2 f4v2(union F4V2 x) { return x; }

union DF4 ext(union DF4);
// CHECK-LABEL: define {{.*}}@callext(
// CHECK:         call { double, double } @ext(double {{.*}}, double
union DF4 callext(union DF4 x) { return ext(x); }
