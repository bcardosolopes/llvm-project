// Audit hypothesis E: `a = a;` is rewritten from copy assignment to move
// assignment. A typical move assignment steals and clears the source, which is
// destructive when source and destination are the same object, whereas the copy
// assignment guards with `this != &o`.
//
// The liveness gate does not protect this case: the source is genuinely dead
// after the statement, so the rewrite is allowed. The observation channel is a
// global the move assignment writes — reading the object afterwards would make
// it live and hide the question behind the liveness gate.
//
// Execution test. Gated in phase 2: isLastUse() rejects the rewrite when the
// destination and the source are the same SSA value, or when their points-to
// sets intersect, reporting MoCopySelfAssign.

// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -emit-llvm %s -o %t.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.ll -lstdc++ -o %t.exe
// RUN: %t.exe

static int gMoved = 0;

struct S {
  int v = 7;
  S() = default;
  S &operator=(const S &o);
  S &operator=(S &&o);
};
S &S::operator=(const S &o) {
  if (this != &o)
    v = o.v;
  return *this;
}
S &S::operator=(S &&o) {
  gMoved = 1;
  v = o.v;
  o.v = 0; // destructive on self-assignment
  return *this;
}

static void self_assign() {
  S a;
  a = a; // must remain a copy assignment
}

int main() {
  self_assign();
  return gMoved == 0 ? 0 : 1;
}
