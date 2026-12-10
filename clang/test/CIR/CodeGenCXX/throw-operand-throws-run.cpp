// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// When the operand of a throw expression throws (the constructor of the
// thrown object, or a call that builds its argument), the exception object is
// freed and unwinding continues through the cleanups of the enclosing scopes.
// Each live local must be destroyed once. The program throws from the operand
// of throws in several shapes and exits nonzero if a local is destroyed twice
// or not at all.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -fassume-nothrow-exception-dtor -emit-llvm %s -o %t.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcxx-exceptions -fexceptions -fassume-nothrow-exception-dtor -emit-llvm %s -o %t.ogcg.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu -c %t.ll -o %t.o
// RUN: %clang --target=x86_64-unknown-linux-gnu -c %t.ogcg.ll -o %t.ogcg.o
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.o -lstdc++ -o %t.exe
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.ogcg.o -lstdc++ -o %t.ogcg.exe
// RUN: %t.ogcg.exe
// RUN: %t.exe

static void *constructed[16];
static int unknownDestroyed = 0;

static void born(void *p) {
  for (void *&slot : constructed)
    if (!slot) {
      slot = p;
      return;
    }
}
static void died(void *p) {
  for (void *&slot : constructed)
    if (slot == p) {
      slot = nullptr;
      return;
    }
  ++unknownDestroyed;
}
static int alive() {
  int n = 0;
  for (void *slot : constructed)
    n += slot != nullptr;
  return n;
}

static bool operandThrows = false;

struct O {
  O() { born(this); }
  O(const O &) { born(this); }
  ~O() { died(this); }
  void *get() const { return (void *)this; }
};
struct [[clang::trivial_abi]] Handle {
  void *p;
  Handle() : p(this) { born(p); }
  Handle(const Handle &) : p(this) { born(p); }
  ~Handle() { died(p); }
};
struct Err {
  Err(const char *) {
    if (operandThrows)
      throw 1;
  }
  Err(const Err &) {}
  ~Err() {}
};
struct Msg {
  Msg() { born(this); }
  ~Msg() { died(this); }
};
const char *text(const Msg &) {
  if (operandThrows)
    throw 2;
  return "x";
}

__attribute__((noinline)) bool flag() { return true; }

// The thrown object's constructor throws, with a later return that calls.
__attribute__((noinline)) bool local() {
  O o;
  if (flag())
    throw Err("x");
  return o.get() != nullptr;
}
// A call that builds the argument throws, with a temporary in the operand.
__attribute__((noinline)) bool argument() {
  O a;
  O b;
  if (flag())
    throw Err(text(Msg()));
  return a.get() != b.get();
}
// A parameter the callee destroys.
__attribute__((noinline)) bool parameter(Handle h) {
  O o;
  if (flag())
    throw Err("x");
  return h.p != o.get();
}
// The throw sits inside a try that does not catch it.
__attribute__((noinline)) bool insideTry() {
  O outer;
  try {
    O inner;
    if (flag())
      throw Err("x");
    return inner.get() != outer.get();
  } catch (char) {
  }
  return outer.get() != nullptr;
}

template <class F> static bool check(F f) {
  unknownDestroyed = 0;
  for (void *&slot : constructed)
    slot = nullptr;
  for (int i = 0; i != 2; ++i) {
    operandThrows = i == 1;
    try {
      f();
    } catch (...) {
    }
    if (unknownDestroyed || alive())
      return false;
  }
  return true;
}

int main() {
  if (!check(local))
    return 1;
  if (!check(argument))
    return 2;
  if (!check([] { return parameter(Handle()); }))
    return 3;
  if (!check(insideTry))
    return 4;
  return 0;
}
