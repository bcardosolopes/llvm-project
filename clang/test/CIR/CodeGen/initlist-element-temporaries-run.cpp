// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// The elements of an initializer_list share one landing pad, so a temporary
// that an element builds (here the by-value `Str` and `Info` arguments of
// `P`'s constructor) must be destroyed there only if it was built. The program
// throws from each argument construction in turn, for a local and for a
// function-local static, and exits nonzero if a destructor runs on an object
// that was never constructed or a built object is not destroyed.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fcxx-exceptions -fexceptions -std=c++17 -emit-llvm %s -o %t.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fcxx-exceptions -fexceptions -std=c++17 -emit-llvm %s -o %t.ogcg.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu -c %t.ll -o %t.o
// RUN: %clang --target=x86_64-unknown-linux-gnu -c %t.ogcg.ll -o %t.ogcg.o
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.o -lstdc++ -o %t.exe
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.ogcg.o -lstdc++ -o %t.ogcg.exe
// RUN: %t.ogcg.exe
// RUN: %t.exe

namespace std {
template <class E> class initializer_list {
  const E *b_;
  decltype(sizeof(0)) s_;

public:
  initializer_list() : b_(nullptr), s_(0) {}
};
} // namespace std

static void *constructed[32];
static int unknownDestroyed = 0;
static int throwAt = -1;
static int constructions = 0;

static void born(void *p) {
  if (constructions++ == throwAt)
    throw 1;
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

struct Str {
  Str(const char *) { born(this); }
  Str(const Str &) { born(this); }
  ~Str() { died(this); }
};
struct Info {
  Info(int) { born(this); }
  Info(const Info &) { born(this); }
  ~Info() { died(this); }
};
Info mk(int i) { return Info(i); }
// P and Map need destructors: only elements with a destructor share one
// landing pad.
struct P {
  P(Str, Info) {}
  ~P() {}
};
struct Map {
  Map(std::initializer_list<P>) {}
  ~Map() {}
};

__attribute__((noinline)) void local() {
  Map m = {P(Str("a"), mk(1)), P(Str("b"), mk(2)), P(Str("c"), mk(3))};
}
__attribute__((noinline)) void staticLocal() {
  static Map m = {P(Str("a"), mk(1)), P(Str("b"), mk(2)), P(Str("c"), mk(3))};
}

int main() {
  // Six argument temporaries; throwing from each of them, and from none.
  for (throwAt = 0; throwAt != 7; ++throwAt) {
    constructions = 0;
    try {
      local();
    } catch (int) {
    }
    if (unknownDestroyed || alive())
      return 1;
    constructions = 0;
    try {
      staticLocal();
    } catch (int) {
    }
    if (unknownDestroyed || alive())
      return 2;
  }
  return 0;
}
