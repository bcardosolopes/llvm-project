// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 \
// RUN:   -emit-llvm %s -o - | FileCheck %s

// A label nested in dead code before the first case of a switch. When a
// goto names it, its block is kept, and the goto reaches it; before, the
// block was erased and GotoSolver did not find the label. When nothing
// names it, its block goes as before, with the `break` in it, also when
// the function takes the address of another label or has an `asm goto`.

void P(int);
int G;

// CHECK-LABEL: define {{.*}} @named(
// CHECK: call void @P(i32 noundef 8)
// CHECK: call void @P(i32 noundef 3)
void named(int x) {
  switch (x) {
    return;
    {
      {
      L:
        P(8);
      }
      P(3);
    }
  M:
  case 5:
    P(15);
    break;
  case 6:
    if (G++ < 1)
      goto L;
  }
}

// CHECK-LABEL: define {{.*}} @unnamed(
// CHECK-NOT: call void @P(i32 noundef 8)
// CHECK: call void @P(i32 noundef 15)
// CHECK-NOT: call void @P(i32 noundef 8)
// CHECK: ret void
void unnamed(int x) {
  switch (x) {
    return;
    {
      {
      L:
        P(8);
      }
      break;
    }
  M:
  case 5:
    P(15);
  }
}

// CHECK-LABEL: define {{.*}} @addressTaken(
// CHECK-NOT: call void @P(i32 noundef 8)
// CHECK: ret void
void addressTaken(int x) {
  static void *t[] = {&&Q};
  if (x == 7)
    goto *t[0];
  switch (x) {
    return;
    {
      {
      L:
        P(8);
      }
      break;
    }
  M:
  case 5:
    P(15);
  }
  P(9);
  return;
Q:
  P(77);
}

// CHECK-LABEL: define {{.*}} @asmGoto(
// CHECK-NOT: call void @P(i32 noundef 8)
// CHECK: ret void
void asmGoto(int x) {
  asm goto("" :::: Q);
  switch (x) {
    return;
    {
      {
      L:
        P(8);
      }
      break;
    }
  M:
  case 5:
    P(15);
  }
  P(9);
  return;
Q:
  P(77);
}
