// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// The full-expression temporaries an inner initializer_list's elements build
// (here the defaulted `const Alloc &` argument) live to the end of the full
// expression. When a later call in the enclosing list throws -- the inner
// list's own `V` constructor, or a later element -- unwinding must still
// destroy them, exactly once. The program throws from each `V` constructor in
// turn and exits nonzero if an `Alloc` leaks or is destroyed twice.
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

static int allocs = 0;
static int badDestroy = 0;

struct Alloc {
  Alloc() { ++allocs; }
  ~Alloc() {
    if (allocs-- <= 0)
      ++badDestroy;
  }
};
struct T {
  T(int, const Alloc & = Alloc()) {}
  ~T() {}
};

static int throwAt = -1;
static int constructed = 0;
struct V {
  V(std::initializer_list<T>) {
    if (constructed++ == throwAt)
      throw 1;
  }
  ~V() {}
};
void sink(std::initializer_list<V>) {}

// Not inside the try below: a cir.try around the expression would keep the
// lists from sharing cleanup regions, which is where the temporaries got lost.
__attribute__((noinline)) void build() { sink({V{T(1), T(2)}, V{T(3)}}); }

int main() {
  for (throwAt = -1; throwAt != 2; ++throwAt) {
    constructed = 0;
    try {
      build();
    } catch (int) {
    }
    if (allocs != 0 || badDestroy != 0)
      return 1;
  }
  return 0;
}
