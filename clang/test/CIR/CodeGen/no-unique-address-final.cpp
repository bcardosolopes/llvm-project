// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android26 -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi24 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi24 -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

// `S` is final and not POD, so a [[no_unique_address]] member of type `S`
// is laid out as a base subobject: `T::c` goes into its tail padding at
// offset 12. CIRGen must use the base subobject type of `S` (12 bytes) for
// that member. It used the complete type (16 bytes) for a final class and
// asserted with "Bitfield access unit is not clipped".

struct S final {
  S();
  long long a;
  int b;
};
struct T {
  [[no_unique_address]] S s;
  int c;
};

int get_c(T *t) { return t->c; }

// CIR-DAG: !rec_S2Ebase = !cir.record<struct "S.base" packed {!s64i, !s32i}>
// CIR-DAG: !rec_T = !cir.record<struct "T" {!rec_S2Ebase, !s32i}>

// LLVM-DAG: %struct.T = type { %struct.S.base, i32 }
// LLVM-DAG: %struct.S.base = type <{ i64, i32 }>
// LLVM-LABEL: define {{.*}} i32 @_Z5get_cP1T(
// LLVM: getelementptr inbounds nuw %struct.T, ptr %{{.*}}, i32 0, i32 1
