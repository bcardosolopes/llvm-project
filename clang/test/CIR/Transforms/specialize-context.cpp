// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-test-specialize-context="function=_Z6writesPiS_ param=0" \
// RUN:   -o - | FileCheck %s
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_Z6writesPiS_ param=0 escaped=true" \
// RUN:   -o - | FileCheck %s --check-prefix=ESC
// RUN: cir-opt %t.cir -cir-test-specialize-context="function=_Z11write_firstPi param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=FIRST
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_Z11acquire_midPi param=0 escaped=true" \
// RUN:   -o - | FileCheck %s --check-prefix=SYNC
// RUN: cir-opt %t.cir -cir-test-specialize-context="function=_Z11acquire_midPi param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=NOSYNC
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_Z10via_memberPi param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=MEMBER
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_Z5chainPii param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=CHAIN
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_Z9back_gotoPii param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=GOTO
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_Z8int_tripPi param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=INT
// RUN: cir-opt %t.cir -cir-flatten-cfg \
// RUN:   -cir-test-specialize-context="function=_Z6mergesPiS_b param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=BRANCH
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_ZN3BoxC2EPi param=1 escaped=true" \
// RUN:   -o - | FileCheck %s --check-prefix=CTOR
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_ZN5CountC2EPi param=1 escaped=true" \
// RUN:   -o - | FileCheck %s --check-prefix=COUNT
// RUN: cir-opt %t.cir \
// RUN:   -cir-test-specialize-context="function=_Z9self_loopPii param=0" \
// RUN:   -o - | FileCheck %s --check-prefix=SELF

// What the specialization context reads from a clone whose first parameter
// carries a fact: the values that point into that parameter's object, the
// operations that may write it, and whether a writer runs before a call.

void reads(const int *p);
int pure_read(const int *p) { return *p; }

// A call to a function whose body writes nothing is no writer; a call to a
// declaration is; so is a store through the parameter. A store through the
// other parameter writes the fact's object only if that object escaped.
// CHECK-LABEL: cir.func dso_local @_Z6writesPiS_
// CHECK: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = true}
// CHECK: cir.call @_Z5readsPKi({{.*}}) {cir.test.no_writer_before = true, cir.test.writer}
// CHECK: [[Q:%.*]] = cir.load align(8) %1
// CHECK-NOT: cir.test.derived
// CHECK: cir.store align(4) %{{.*}}, [[Q]] :
// CHECK: cir.ptr_stride {{.*}} {cir.test.derived}
// CHECK: cir.store align(4) {{.*}} {cir.test.writer}
// CHECK: cir.return
// ESC-LABEL: cir.func dso_local @_Z6writesPiS_
// ESC: [[Q:%.*]] = cir.load align(8) %1
// ESC: cir.store align(4) %{{.*}}, [[Q]] {cir.test.writer}
void writes(int *p, int *q) {
  int x = *p;
  pure_read(p);
  reads(p);
  q[0] = x;
  p[1] = 2;
}

// A writer before a call: the call is not reached with the fact intact.
// FIRST-LABEL: cir.func dso_local @_Z11write_firstPi
// FIRST: cir.store {{.*}} {cir.test.writer}
// FIRST: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = false}
void write_first(int *p) {
  p[0] = 1;
  pure_read(p);
}

// An acquire load lets another thread write an escaped object; a local one
// it cannot reach.
extern int flag;
// SYNC-LABEL: cir.func dso_local @_Z11acquire_midPi
// SYNC: cir.load {{.*}}atomic(acquire){{.*}}cir.test.writer
// SYNC: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = false}
// NOSYNC-LABEL: cir.func dso_local @_Z11acquire_midPi
// NOSYNC-NOT: cir.test.writer
// NOSYNC: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = true}
void acquire_mid(int *p) {
  (void)__atomic_load_n(&flag, __ATOMIC_ACQUIRE);
  pure_read(p);
}

// A pointer stored into a member of a local record, then copied with the
// record, still points into the object: the store through the copy's member
// is a writer.
struct Holder {
  int *ptr;
  int n;
};
// MEMBER-LABEL: cir.func dso_local @_Z10via_memberPi
// MEMBER: cir.copy
// MEMBER: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = true}
// MEMBER: cir.get_member {{.*}} {name = "ptr"}
// MEMBER: cir.store align(4) {{.*}} {cir.test.writer}
void via_member(int *p) {
  Holder h;
  h.ptr = p;
  Holder g = h;
  pure_read(p);
  g.ptr[0] = 1;
}

// The pointer reaches `d` through four slots, each stored after it is read
// in the loop body: the store through `d` is a writer, and it runs before the
// next iteration's call.
// CHAIN-LABEL: cir.func dso_local @_Z5chainPii
// CHAIN: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = false}
// CHAIN: cir.store align(4) {{.*}} {cir.test.writer}
void chain(int *p, int n) {
  int *a = nullptr, *b = nullptr, *c = nullptr, *d = nullptr;
  for (int i = 0; i < n; ++i) {
    pure_read(p);
    if (d)
      d[0] = 1;
    d = c;
    c = b;
    b = a;
    a = p;
  }
}

// A backward goto runs the store again before the call: the span from the
// label to the goto holds both, as a loop would.
// GOTO-LABEL: cir.func dso_local @_Z9back_gotoPii
// GOTO: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = false}
// GOTO: cir.goto "again"
void back_goto(int *p, int n) {
again:
  pure_read(p);
  p[0] = 1;
  if (--n)
    goto again;
}

// A pointer converted to an integer still holds its address: a call that
// takes the integer is a writer, and so is a store through the integer cast
// back to a pointer.
void take_int(__UINTPTR_TYPE__ u);
// INT-LABEL: cir.func dso_local @_Z8int_tripPi
// INT: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = true}
// INT: cir.call @_Z8take_intm({{.*}}) {cir.test.no_writer_before = true, cir.test.writer}
// INT: cir.cast int_to_ptr {{.*}} {cir.test.derived}
// INT: cir.store align(4) {{.*}} {cir.test.writer}
void int_trip(int *p) {
  __UINTPTR_TYPE__ u = (__UINTPTR_TYPE__)p;
  pure_read(p);
  take_int(u + 4);
  ((int *)u)[1] = 2;
}

// After the ternary is flattened, the pointer reaches the merge block as its
// argument: the store through it is a writer.
// BRANCH-LABEL: cir.func dso_local @_Z6mergesPiS_b
// BRANCH: cir.br ^bb3(%{{.*}} : !cir.ptr<!s32i>)
// BRANCH: ^bb3(%{{.*}}: !cir.ptr<!s32i>):
// BRANCH: cir.store align(8) %{{[0-9]+}}, %{{[0-9]+}} :
// BRANCH: cir.store align(4) {{.*}} {cir.test.writer}
void merges(int *p, int *q, bool c) {
  int *r = c ? (pure_read(p), p) : q;
  r[0] = 1;
}

// In a constructor, storing the parameter into a member of `this` publishes
// its address: code that runs later can write the object through it, as the
// store through the pointer `get()` returns does. The publishing store counts
// as a writer.
struct Box {
  int *ptr;
  int *get() { return ptr; }
  Box(int *q);
};
// CTOR-LABEL: cir.func dso_local @_ZN3BoxC2EPi
// CTOR: cir.get_member {{.*}} {name = "ptr"}
// CTOR-NEXT: cir.store align(8) %{{[0-9]+}}, %{{[0-9]+}} {cir.test.writer} :
// CTOR: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = false}
// CTOR: cir.call @_ZN3Box3getEv({{.*}}) {cir.test.no_writer_before = false}
// CTOR: cir.store align(4) {{.*}} {cir.test.writer}
Box::Box(int *q) {
  ptr = q;
  pure_read(q);
  get()[0] = 1;
}

// A store of a value read from the object into a member of `this` does not
// write the object of another parameter.
struct Count {
  int n;
  Count(int *q);
};
// COUNT-LABEL: cir.func dso_local @_ZN5CountC2EPi
// COUNT: cir.get_member {{.*}} {name = "n"}
// COUNT-NEXT: cir.store align(4) %{{[0-9]+}}, %{{[0-9]+}} :
// COUNT: cir.call @_Z9pure_readPKi({{.*}}) {cir.test.no_writer_before = true}
Count::Count(int *q) {
  n = *q;
  pure_read(q);
}

// A writer in a loop runs before its own next run.
// SELF-LABEL: cir.func dso_local @_Z9self_loopPii
// SELF: cir.call @_Z5readsPKi({{.*}}) {cir.test.no_writer_before = false, cir.test.writer}
void self_loop(int *p, int n) {
  for (int i = 0; i < n; ++i)
    reads(p);
}
