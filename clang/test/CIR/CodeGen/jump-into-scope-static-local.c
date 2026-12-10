// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-llvm -O2 %s -o - | FileCheck %s --check-prefix=O2

// A goto, a computed goto or a switch case can enter a scope after the
// declaration of a static local. ClangIR builds the variable's address once,
// at the declaration; after flattening it no longer dominates the uses that
// the jump reaches, and each such block builds the address again. For a
// thread-local variable the LLVM IR otherwise reads an address that the goto
// path never computed, which the verifier rejects.

int use(int *);
long use_long(long *);

int thread_local_after_goto(int n) {
  if (n)
    goto L;
  {
    static _Thread_local int t;
    use(&t);
  L:
    use(&t);
  }
  return 0;
}
// CHECK-LABEL: define dso_local i32 @thread_local_after_goto(
// CHECK:         %[[A:.*]] = call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @thread_local_after_goto.t)
// CHECK-NEXT:    call i32 @use(ptr noundef %[[A]])
// CHECK:         %[[B:.*]] = call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @thread_local_after_goto.t)
// CHECK-NEXT:    call i32 @use(ptr noundef %[[B]])
// O2-LABEL: define {{.*}} @thread_local_after_goto(

int thread_local_after_case(int n) {
  switch (n) {
  case 0: {
    static _Thread_local int t;
    use(&t);
  case 1:
    use(&t);
  }
  }
  return 0;
}
// CHECK-LABEL: define dso_local i32 @thread_local_after_case(
// CHECK-COUNT-2: call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @thread_local_after_case.t)
// O2-LABEL: define {{.*}} @thread_local_after_case(

int static_after_computed_goto(int n) {
  void *p = &&A;
  if (n)
    goto *p;
  {
    static int s;
    use(&s);
  A:
    use(&s);
  }
  return 0;
}
// CHECK-LABEL: define dso_local i32 @static_after_computed_goto(
// CHECK-COUNT-2: call i32 @use(ptr noundef @static_after_computed_goto.s)
// CHECK:         indirectbr
// O2-LABEL: define {{.*}} @static_after_computed_goto(

// The initializer gives the global another type, so the variable's address
// is a cast of the global's address, and the cast is built again too.
long thread_local_padded_struct_after_goto(int n) {
  long r = 0;
  if (n)
    goto L;
  {
    static _Thread_local struct { char c; long l; } s = {1, 2};
    r += use_long(&s.l);
  L:
    r += use_long(&s.l);
  }
  return r;
}
// CHECK-LABEL: define dso_local i64 @thread_local_padded_struct_after_goto(
// CHECK-COUNT-2: call align 8 ptr @llvm.threadlocal.address.p0(ptr align 8 @thread_local_padded_struct_after_goto.s)
// O2-LABEL: define {{.*}} @thread_local_padded_struct_after_goto(
