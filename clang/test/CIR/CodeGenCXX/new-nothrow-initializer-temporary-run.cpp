// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// A new-expression whose operator new cannot throw and returns null must not
// destroy the temporaries of its initializer, which never ran. The program
// counts constructions and destructions by address; it exits nonzero if a
// destructor runs on an object that was never constructed or one is missed.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.ogcg.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu -c %t.ll -o %t.o
// RUN: %clang --target=x86_64-unknown-linux-gnu -c %t.ogcg.ll -o %t.ogcg.o
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.o -lstdc++ -o %t.exe
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.ogcg.o -lstdc++ -o %t.ogcg.exe
// RUN: %t.ogcg.exe
// RUN: %t.exe

extern "C" void *malloc(unsigned long);
extern "C" void free(void *);

static void *constructed[8];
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

struct Ref {
  Ref() { born(this); }
  Ref(const Ref &) { born(this); }
  ~Ref() { died(this); }
};
Ref makeRef() { return Ref(); }

static bool failAllocation = false;
struct Shim {
  static void *operator new(unsigned long size) noexcept {
    return failAllocation ? nullptr : malloc(size);
  }
  static void operator delete(void *p) { free(p); }
  Shim(Ref) {}
};

int main() {
  failAllocation = true;
  Shim *p = new Shim(makeRef());
  if (p || unknownDestroyed || alive())
    return 1;
  failAllocation = false;
  p = new Shim(makeRef());
  delete p;
  return unknownDestroyed || alive() ? 2 : 0;
}
