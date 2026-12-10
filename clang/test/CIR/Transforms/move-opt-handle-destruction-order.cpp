// A move hands what the source owns to the destination, so it is released
// when the destination dies instead of when the source does. For a
// reference-counted handle that moves the managed object's destructor. Here
// the source is a by-value parameter, which dies in the caller after `f`
// returns, while the destination, `keep`'s parameter, dies inside `f`. The
// copy must stay a copy, or "object destroyed" prints before "f continues".
//
// This is an execution test: only running the program shows the order.

// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -fclangir-force-instantiation -emit-llvm %s -o %t.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.ll -lstdc++ -o %t.exe
// RUN: %t.exe | FileCheck %s

// CHECK: f continues
// CHECK-NEXT: object destroyed
// CHECK-NEXT: main continues

extern "C" int puts(const char *);

struct Obj {
  int refs = 0;
  ~Obj() { puts("object destroyed"); }
};

// An intrusive handle shaped like webrtc::scoped_refptr.
struct Ref {
  Obj *p;
  explicit Ref(Obj *o) : p(o) { ++p->refs; }
  Ref(const Ref &r) : p(r.p) {
    if (p)
      ++p->refs;
  }
  Ref(Ref &&r) noexcept : p(r.p) { r.p = nullptr; }
  ~Ref() {
    if (p && --p->refs == 0)
      delete p;
  }
};

__attribute__((noinline)) void keep(Ref r) {}

__attribute__((noinline)) void f(Ref r) {
  keep(r);
  puts("f continues");
}

int main() {
  f(Ref(new Obj));
  puts("main continues");
}
