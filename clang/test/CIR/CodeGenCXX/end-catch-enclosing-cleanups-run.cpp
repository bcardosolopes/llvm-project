// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// A thrown object whose destructor throws makes __cxa_end_catch throw when a
// handler ends. The new exception unwinds out of the handler and must run the
// destructors of the locals that are alive around the try statement, once
// each. The program exits nonzero if a local is destroyed twice or not at all.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.ogcg.ll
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
    if (slot)
      ++n;
  return n;
}

struct D {
  int v;
  D(int v) : v(v) { born(this); }
  ~D() { died(this); }
};

static bool armed = false;
struct E {
  ~E() noexcept(false) {
    if (armed) {
      armed = false;
      throw 42;
    }
  }
};

__attribute__((noinline)) void thrower() {
  armed = true;
  throw E();
}
__attribute__((noinline)) void sink(int) {}

// One local around the try.
void one() {
  D d(1);
  try {
    thrower();
  } catch (...) {
  }
  sink(d.v);
}

// Locals in two enclosing scopes.
void twoScopes() {
  D d1(1);
  {
    D d2(2);
    try {
      thrower();
    } catch (...) {
    }
    sink(d2.v);
  }
  sink(d1.v);
}

// A catch by reference to a class type.
void byRef() {
  D d(1);
  try {
    thrower();
  } catch (E &) {
  }
  sink(d.v);
}

// A local declared after the try statement is not built yet.
void laterLocal() {
  D d1(1);
  try {
    thrower();
  } catch (...) {
  }
  D d2(2);
  sink(d1.v + d2.v);
}

// A local inside the handler is destroyed before __cxa_end_catch.
void handlerLocal() {
  D d1(1);
  try {
    thrower();
  } catch (...) {
    D h(3);
    sink(h.v);
  }
  sink(d1.v);
}

// The handler returns.
void handlerReturns() {
  D d(1);
  try {
    thrower();
  } catch (...) {
    return;
  }
  sink(d.v);
}

// The try statement is in a loop body.
void inLoop() {
  for (int i = 0; i < 1; ++i) {
    D d(i);
    try {
      thrower();
    } catch (...) {
    }
    sink(d.v);
  }
}


// The try statement is inside another try statement, which catches the new
// exception. Only the local between them is destroyed.
static int outerCaught = 0;
void nestedTry() {
  D d1(1);
  try {
    D d2(2);
    try {
      thrower();
    } catch (...) {
    }
    sink(d2.v);
  } catch (int v) {
    outerCaught = v;
  }
  sink(d1.v);
  throw outerCaught;
}

// The handler leaves a loop with break.
void handlerBreaks() {
  for (;;) {
    D d(1);
    try {
      thrower();
    } catch (...) {
      break;
    }
    sink(d.v);
  }
}

// The handler holds a nested try statement whose own handler ends normally.
void handlerNestedTry() {
  D d(1);
  try {
    thrower();
  } catch (...) {
    D h(2);
    try {
      sink(h.v);
    } catch (...) {
    }
  }
  sink(d.v);
}

static int check(void (*f)()) {
  for (void *&slot : constructed)
    slot = nullptr;
  unknownDestroyed = 0;
  int caught = 0;
  try {
    f();
  } catch (int v) {
    caught = v;
  }
  return caught != 42 || alive() != 0 || unknownDestroyed != 0;
}

int main() {
  int failures = 0;
  failures += check(one) << 0;
  failures += check(twoScopes) << 1;
  failures += check(byRef) << 2;
  failures += check(laterLocal) << 3;
  failures += check(handlerLocal) << 4;
  failures += check(handlerReturns) << 5;
  failures += check(inLoop) << 6;
  failures += check(nestedTry) << 7;
  failures += check(handlerBreaks) << 8;
  failures += check(handlerNestedTry) << 9;
  return failures;
}
