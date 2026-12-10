// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM

// A VLA's alloca is emitted where its size is known, after the stack save.
// The fixed-size allocas of later declarations still go with the function's
// other allocas, at the top of the entry block, as classic CodeGen places
// them. Before, they followed the last VLA, here past the loop that fills
// `a`, which put them outside the entry block, where SROA does not look and
// where block duplication left lifetime markers on phis of allocas.

int use(int *a, int *b, int n);

int f(int n) {
  int a[n];
  for (int i = 0; i < n; ++i)
    a[i] = i;
  int b[n];
  int k = use(a, b, n);
  return k;
}

// CIR-LABEL: cir.func {{.*}} @f(
// CIR:         cir.alloca !s32i, !cir.ptr<!s32i>, ["k", init]
// CIR:         cir.stacksave
// CIR:         cir.alloca !s32i, !cir.ptr<!s32i>, %{{.*}} : !u64i, ["a"]
// CIR:         cir.alloca !s32i, !cir.ptr<!s32i>, %{{.*}} : !u64i, ["b"]

// LLVM-LABEL: define {{.*}} @f(
// LLVM:         call ptr @llvm.stacksave
// LLVM-NOT:     alloca {{.*}}, i64 1,
// LLVM:         ret i32
