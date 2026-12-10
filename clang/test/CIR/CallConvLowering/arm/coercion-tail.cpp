// RUN: %clang_cc1 -triple thumbv7-unknown-linux-androideabi26 -std=c++20 -Oz \
// RUN:   -fclangir -ftrivial-auto-var-init=zero -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func( \
// RUN:   cir-structured-mem2reg{forward-members=true forward-copies=true \
// RUN:   forward-copies-whole=true}),cir-call-conv-lowering)' -o %t.ccl.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.ccl.cir
// RUN: cir-translate --cir-to-llvmir %t.ccl.cir -o - | opt -Oz -S \
// RUN:   | FileCheck %s

// On armv7 a record smaller than 4 bytes is passed and returned as an i32.
// CallConvLowering copies the record into a temporary of the coerced type
// and loads the coerced value from it. It zeroes the temporary first: the
// ABI leaves the bytes past the record unspecified, and left unwritten they
// make LLVM keep the temporary as one i32 whose upper half carries from one
// call to the next. Here forward-copies-whole gives the copy the array
// element itself as its source; without the zeroing, each call in the loop
// masks and inserts the element into that carried value.

struct Half {
  unsigned short x;
};
float f(Half);

// CIR-LABEL: cir.func {{.*}}@_Z4loopPK4HalfPfl(
// CIR: %[[T:.*]] = cir.alloca !cir.array<!u32i x 1>, {{.*}} ["tmp"]
// CIR: %[[Z:.*]] = cir.const #cir.zero : !cir.array<!u32i x 1>
// CIR-NEXT: cir.store {{.*}}%[[Z]], %[[T]]
// CIR: cir.libc.memcpy
// CIR: cir.call @_Z1f4Half(
// CHECK-LABEL: define {{.*}}@_Z4loopPK4HalfPfl(
// CHECK: %[[H:.*]] = load i16, ptr
// CHECK-NEXT: %[[E:.*]] = zext i16 %[[H]] to i32
// CHECK-NOT: and i32
// CHECK: call {{.*}}@_Z1f4Half(
void loop(const Half *in, float *out, long n) {
  for (long i = 0; i < n; i++) {
    Half h = in[i];
    out[i] = f(h);
  }
}

struct C3 {
  char a, b, c;
};

// CIR-LABEL: cir.func {{.*}}@_Z3getPK2C3(
// CIR: %[[T:.*]] = cir.alloca !u32i, {{.*}} ["tmp"]
// CIR: %[[Z:.*]] = cir.const #cir.int<0> : !u32i
// CIR-NEXT: cir.store {{.*}}%[[Z]], %[[T]]
// CIR: cir.libc.memcpy
// CIR: cir.return
C3 get(const C3 *p) { return *p; }

// A record with a destructor in a signature puts the record facts on the
// module, which forward-copies-whole reads.
struct D {
  ~D();
};
void ownsD(D) {}
