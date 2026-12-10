// -fclangir-classic-branches branches on the operand of a logical not with
// the destinations swapped, as classic CodeGen's EmitBranchOnBoolExpr does,
// instead of computing the not and branching on it.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -fclangir-classic-branches -emit-llvm %s \
// RUN:   -o - | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=DEFAULT

void abort(void);

int check(int n) {
  if (!(n > 1))
    abort();
  return n;
}
// The branch tests `n > 1` and goes to the return when it holds.
// FIX-LABEL: define {{.*}} @check(
// FIX:       %[[C:.*]] = icmp sgt i32 %{{.*}}, 1
// FIX-NOT:   xor
// FIX:       br i1 %[[C]], label %[[CONT:.*]], label %[[ABORT:.*]]
// FIX:       [[ABORT]]:
// FIX-NEXT:  call void @abort()
// DEFAULT-LABEL: define {{.*}} @check(
// DEFAULT:   %[[C:.*]] = icmp sgt i32 %{{.*}}, 1
// DEFAULT:   %[[N:.*]] = xor i1 %[[C]], true
// DEFAULT:   br i1 %[[N]], label %[[ABORT:.*]], label
