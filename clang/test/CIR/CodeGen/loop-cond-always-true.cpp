// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 \
// RUN:   -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O0 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s

// As in classic CodeGen, a `while` whose condition folds to true and a `for`
// without a condition branch into the body with no branch on a condition;
// only a `break` reaches what follows.

void g();
extern bool b;

// CHECK-LABEL: define {{.*}} @_Z9while_onev(
// CHECK-NOT:     br i1 true
// CHECK:         ret void
void while_one() {
  while (1) {
    if (b)
      break;
    g();
  }
}

// CHECK-LABEL: define {{.*}} @_Z10while_truev(
// CHECK-NOT:     br i1 true
// CHECK:         ret void
void while_true() {
  while (true) {
    if (b)
      break;
    g();
  }
}

// A condition that folds to true.
// CHECK-LABEL: define {{.*}} @_Z12while_foldedv(
// CHECK-NOT:     br i1 true
// CHECK-NOT:     icmp
// CHECK:         ret void
void while_folded() {
  while (1 == 1) {
    if (b)
      break;
    g();
  }
}

// CHECK-LABEL: define {{.*}} @_Z8for_everv(
// CHECK-NOT:     br i1 true
// CHECK:         ret void
void for_ever() {
  for (;;) {
    if (b)
      break;
    g();
  }
}

// CHECK-LABEL: define {{.*}} @_Z8for_stepv(
// CHECK-NOT:     br i1 true
// CHECK:         ret void
void for_step() {
  for (int i = 0;; ++i) {
    if (i == 10)
      break;
    g();
  }
}

// What else a condition that folds to true emits stays, as a
// `__builtin_assume`.
// CHECK-LABEL: define {{.*}} @_Z7assumedi(
// CHECK-NOT:     br i1 true
// CHECK:         call void @llvm.assume(
// CHECK-NOT:     br i1 true
// CHECK:         ret void
void assumed(int x) {
  while ((__builtin_assume(x > 0), 1)) {
    if (b)
      break;
    g();
  }
}

// A local whose address the condition takes stays. (Classic CodeGen keeps
// a branch on the compare: its IRBuilder does not fold it.)
int use(int *);
// CHECK-LABEL: define {{.*}} @_Z7addressv(
// CHECK:         %[[X:.+]] = alloca i32
// CHECK:         store i32 8, ptr %[[X]]
// CHECK:         call {{.*}} @_Z3usePi(ptr {{.*}}%[[X]])
int address() {
  int x;
  while (&x) {
    x = 8;
    break;
  }
  return use(&x);
}

// A loop with no break never reaches what follows.
// CHECK-LABEL: define {{.*}} @_Z7foreverv(
// CHECK-NOT:     br i1 true
// CHECK:         call void @_Z1gv()
// CHECK-NOT:     ret void
// CHECK:         }
[[noreturn]] void forever() {
  while (true)
    g();
}
