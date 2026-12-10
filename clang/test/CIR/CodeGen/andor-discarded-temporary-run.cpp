// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// A discarded temporary with a destructor, built in the right-hand side of
// `&&` or `||`, is destroyed at the end of the full expression, and only if
// the right-hand side ran. The program builds such temporaries in several
// shapes, with and without an exception from the right-hand side, and exits
// nonzero if a temporary is destroyed twice, destroyed without being built or
// not destroyed.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.ogcg.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu -c %t.ll -o %t.o
// RUN: %clang --target=x86_64-unknown-linux-gnu -c %t.ogcg.ll -o %t.ogcg.o
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.o -lstdc++ -o %t.exe
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.ogcg.o -lstdc++ -o %t.ogcg.exe
// RUN: %t.ogcg.exe
// RUN: %t.exe

static void *alive[16];
static int built = 0;
static int unknownDestroyed = 0;

static void born(void *p) {
  ++built;
  for (void *&slot : alive)
    if (!slot) {
      slot = p;
      return;
    }
}
static void died(void *p) {
  for (void *&slot : alive)
    if (slot == p) {
      slot = nullptr;
      return;
    }
  ++unknownDestroyed;
}
static int liveCount() {
  int n = 0;
  for (void *slot : alive)
    if (slot)
      ++n;
  return n;
}

struct H {
  int *p;
  H() : p(nullptr) { born(this); }
  H(H &&o) : p(o.p) {
    o.p = nullptr;
    born(this);
  }
  ~H() {
    if (p)
      ++*p;
    died(this);
  }
};

static bool throwNow = false;
__attribute__((noinline)) void mayThrow() {
  if (throwNow)
    throw 1;
}
__attribute__((noinline)) H make() { return H(); }

__attribute__((noinline)) bool andTemp(int k) { return k && (H(), true); }
__attribute__((noinline)) bool orTemp(int k) { return k || (H(), false); }
__attribute__((noinline)) bool nestedAnd(int k, int j) {
  return k && (j && (H(), true));
}
__attribute__((noinline)) bool condInAnd(int k, int j) {
  return k && (j ? (H(), true) : false);
}
__attribute__((noinline)) bool andMake(int k) { return k && (make(), true); }
__attribute__((noinline)) bool andThrow(int k) {
  return k && (H(), mayThrow(), true);
}
// The shape the refcount-opt audit found: the right-hand side moves from a
// local into the discarded temporary.
__attribute__((noinline)) int andMove(int k) {
  int count = 0;
  {
    H a;
    a.p = &count;
    (void)(k && (H(static_cast<H &&>(a)), true));
  }
  return count;
}

static int check(bool ok, int expectBuilt) {
  bool good = ok && liveCount() == 0 && unknownDestroyed == 0 &&
              built == expectBuilt;
  for (void *&slot : alive)
    slot = nullptr;
  built = 0;
  unknownDestroyed = 0;
  return good ? 0 : 1;
}

int main() {
  int failures = 0;
  failures += check(andTemp(1), 1) << 0;
  failures += check(!andTemp(0), 0) << 1;
  failures += check(orTemp(1), 0) << 2;
  failures += check(!orTemp(0), 1) << 3;
  failures += check(nestedAnd(1, 1), 1) << 4;
  failures += check(!nestedAnd(1, 0), 0) << 5;
  failures += check(condInAnd(1, 1), 1) << 6;
  failures += check(!condInAnd(1, 0), 0) << 7;
  failures += check(andMake(1), 1) << 8;
  failures += check(andMove(1) == 1, 2) << 9;
  failures += check(andMove(0) == 1, 1) << 10;
  throwNow = true;
  bool caught = false;
  try {
    andThrow(1);
  } catch (int) {
    caught = true;
  }
  failures += check(caught, 1) << 11;
  throwNow = false;
  failures += check(andThrow(1), 1) << 12;
  return failures;
}
