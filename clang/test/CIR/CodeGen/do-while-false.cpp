// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 -fclangir \
// RUN:   -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O2 \
// RUN:   -emit-llvm -disable-llvm-passes %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -O0 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s

// `do { ... } while (0)`, as in a macro, is no loop: as in classic CodeGen,
// its body runs once and falls through to what follows, with no back edge
// and no loop metadata. A `break` or a `continue` in it goes to its end.

void g();
extern bool b;
constexpr bool kDebug = false;

// CHECK-LABEL: define {{.*}} @_Z7literalv(
// CHECK-NOT:     !llvm.loop
// CHECK-NOT:     br i1 false
// CHECK:         ret void
void literal() { do { g(); } while (false); }

// CHECK-LABEL: define {{.*}} @_Z4zerov(
// CHECK-NOT:     !llvm.loop
// CHECK-NOT:     br i1 false
// CHECK:         ret void
void zero() { do { g(); } while (0); }

// A condition that folds to false.
// CHECK-LABEL: define {{.*}} @_Z6foldedv(
// CHECK-NOT:     !llvm.loop
// CHECK-NOT:     br i1 false
// CHECK:         ret void
void folded() { do { g(); } while (kDebug && 1 == 2); }

// CHECK-LABEL: define {{.*}} @_Z5exitsv(
// CHECK-NOT:     !llvm.loop
// CHECK-NOT:     br i1 false
// CHECK:         ret void
void exits() {
  do {
    if (b)
      break;
    if (!b)
      continue;
    g();
  } while (false);
}

// What else a condition that folds to false emits stays, as a
// `__builtin_assume`.
// CHECK-LABEL: define {{.*}} @_Z7assumedi(
// CHECK-NOT:     !llvm.loop
// CHECK-NOT:     br i1 false
// CHECK:         call void @llvm.assume(
// CHECK-NOT:     !llvm.loop
// CHECK-NOT:     br i1 false
// CHECK:         ret void
void assumed(int x) {
  do {
    g();
  } while ((__builtin_assume(x > 0), 0));
}

// A local whose address the condition takes stays. (Classic CodeGen keeps
// the loop here: its IRBuilder does not fold the compare.)
int use(int *);
// CHECK-LABEL: define {{.*}} @_Z7addressv(
// CHECK:         %[[X:.+]] = alloca i32
// CHECK:         store i32 3, ptr %[[X]]
// CHECK:         call {{.*}} @_Z3usePi(ptr {{.*}}%[[X]])
int address() {
  int x;
  do {
  } while (&x == nullptr);
  x = 3;
  return use(&x);
}

// A real do-while keeps one back edge, with its loop metadata.
// CHECK-LABEL: define {{.*}} @_Z4realv(
// CHECK-NOT:     !llvm.loop
// CHECK:         br i1 %{{.+}}, label %{{.+}}, !llvm.loop
// CHECK-NOT:     !llvm.loop
// CHECK:         ret void
void real() { do { g(); } while (b); }

// Inside a loop, only the loop's back edge has loop metadata.
// CHECK-LABEL: define {{.*}} @_Z6nestedv(
// CHECK:         !llvm.loop
// CHECK-NOT:     !llvm.loop
// CHECK:         ret void
void nested() {
  while (b) {
    do { g(); } while (false);
  }
}
