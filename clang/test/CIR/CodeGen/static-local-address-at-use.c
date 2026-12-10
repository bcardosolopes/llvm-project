// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

// A static local's address is built once, at the declaration, except that a
// thread-local one is built again at each use, as classic codegen calls
// llvm.threadlocal.address at each use. Another static's address is built
// again where the declaration's block does not enclose the use: after a
// label, or in a later case of a switch.

int use(int *);

int ordinary(void) {
  static int s;
  use(&s);
  return use(&s);
}
// CIR-LABEL: cir.func {{.*}} @ordinary(
// CIR:         %[[S:.*]] = cir.get_global @ordinary.s
// CIR-NEXT:    cir.call @use(%[[S]])
// CIR-NEXT:    cir.call @use(%[[S]])

int thread_local_each_use(void) {
  static _Thread_local int t;
  use(&t);
  return use(&t);
}
// CIR-LABEL: cir.func {{.*}} @thread_local_each_use(
// CIR:         cir.get_global thread_local @thread_local_each_use.t
// CIR-NEXT:    %[[T1:.*]] = cir.get_global thread_local @thread_local_each_use.t
// CIR-NEXT:    cir.call @use(%[[T1]])
// CIR-NEXT:    %[[T2:.*]] = cir.get_global thread_local @thread_local_each_use.t
// CIR-NEXT:    cir.call @use(%[[T2]])
// LLVM-LABEL: define dso_local i32 @thread_local_each_use(
// LLVM:         %[[A:.*]] = call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @thread_local_each_use.t)
// LLVM-NEXT:    call i32 @use(ptr noundef %[[A]])
// LLVM-NEXT:    %[[B:.*]] = call align 4 ptr @llvm.threadlocal.address.p0(ptr align 4 @thread_local_each_use.t)
// LLVM-NEXT:    call i32 @use(ptr noundef %[[B]])

int thread_local_padded_after_goto(int n) {
  int r = 0;
  if (n)
    goto L;
  {
    static _Thread_local struct { char c; long l; } s = {1, 2};
    r += use((int *)&s.l);
  L:
    r += use((int *)&s.l);
  }
  return r;
}
// LLVM-LABEL: define dso_local i32 @thread_local_padded_after_goto(
// LLVM-COUNT-2: call align 8 ptr @llvm.threadlocal.address.p0(ptr align 8 @thread_local_padded_after_goto.s)

int ordinary_after_case(int n) {
  int r = 0;
  switch (n) {
  case 0:;
    static int s = 5;
    r += use(&s);
  case 1:
    r += use(&s);
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @ordinary_after_case(
// CIR:         cir.case(equal, [#cir.int<0> : !s32i]) {
// CIR:           cir.get_global @ordinary_after_case.s
// CIR:         cir.case(equal, [#cir.int<1> : !s32i]) {
// CIR:           cir.get_global @ordinary_after_case.s
// LLVM-LABEL: define dso_local i32 @ordinary_after_case(
// LLVM-COUNT-2: call i32 @use(ptr noundef @ordinary_after_case.s)

// The rebuilt address keeps the global's address space when the initializer
// gives the global another type.
union U { unsigned char c; unsigned i; };
unsigned thread_local_address_space(void) {
  static __attribute__((address_space(1))) _Thread_local union U t = {.c = 3};
  return t.i++;
}
// LLVM-LABEL: define dso_local i32 @thread_local_address_space(
// LLVM:         call {{.*}}ptr addrspace(1) @llvm.threadlocal.address.p1(ptr addrspace(1) {{.*}}@thread_local_address_space.t)

unsigned ordinary_address_space_after_case(unsigned x) {
  switch (x) {
    static __attribute__((address_space(1))) union U u = {.c = 1};
  case 0:
    return u.i;
  }
  return 0;
}
// LLVM-LABEL: define dso_local i32 @ordinary_address_space_after_case(
// LLVM:         load i32, ptr addrspace(1) @ordinary_address_space_after_case.u
