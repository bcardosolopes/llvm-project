// -fclangir-classic-loop-layout lays loop blocks out in classic CodeGen's
// order: a do-while body before its condition, and the code after a for loop
// that declares its index right after the condition, where classic emits
// "for.cond.cleanup" and LLVM merges the code after the loop into it. Block
// order is all that changes; the IRPGO CFG hash numbers blocks in layout
// order, so it decides whether a classic-recorded profile matches.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -fclangir-classic-loop-layout -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-mem2reg -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=DEFAULT

int g(int);

int for_decl(int n) {
  int s = 0;
  for (int i = 0; i < n; i++)
    s += g(i);
  if (s > 3)
    s = g(s + 1);
  return g(s);
}
// The condition's false edge goes to the code after the loop, and that code
// (the `s > 3` test) comes before the body (the call to g(i)).
// FIX-LABEL: define {{.*}} @for_decl(
// FIX:       br i1 %{{.*}}, label %[[BODY:.*]], label %[[EXIT:.*]]
// FIX:       [[EXIT]]:
// FIX:       icmp sgt i32
// FIX:       [[BODY]]:
// FIX:       call i32 @g(
// DEFAULT-LABEL: define {{.*}} @for_decl(
// DEFAULT:   br i1 %{{.*}}, label %[[BODY:.*]], label %[[EXIT:.*]]
// DEFAULT:   [[BODY]]:
// DEFAULT:   [[EXIT]]:

// A break gives classic's cleanup a second entry, so it stays after the body.
int for_break(int n) {
  int s = 0;
  for (int i = 0; i < n; i++) {
    if (g(i))
      break;
    s += g(i);
  }
  if (s > 3)
    s = g(s + 1);
  return g(s);
}
// FIX-LABEL: define {{.*}} @for_break(
// FIX:       br i1 %{{.*}}, label %[[BODY:.*]], label %[[EXIT:.*]]
// FIX:       [[BODY]]:
// FIX:       [[EXIT]]:

// Without a declaration classic has no cleanup block either.
int for_nodecl(int n) {
  int s = 0, i = 0;
  for (; i < n; i++)
    s += g(i);
  if (s > 3)
    s = g(s + 1);
  return g(s);
}
// FIX-LABEL: define {{.*}} @for_nodecl(
// FIX:       br i1 %{{.*}}, label %[[BODY:.*]], label %[[EXIT:.*]]
// FIX:       [[BODY]]:
// FIX:       [[EXIT]]:

int do_while(int n) {
  int s = 0;
  do {
    s += g(n);
  } while (--n && g(s));
  return g(s);
}
// The body's call to g(n) comes before the condition's call to g(s).
// FIX-LABEL: define {{.*}} @do_while(
// FIX:       br label %[[BODY:.*]]
// FIX:       [[BODY]]:
// FIX-NEXT:  phi
// FIX-NEXT:  phi
// FIX-NEXT:  call i32 @g(
// DEFAULT-LABEL: define {{.*}} @do_while(
// DEFAULT:   br label %[[BODY:.*]]
// DEFAULT-NOT: [[BODY]]:
// DEFAULT:   br i1 %{{.*}}, label %[[BODY]]
