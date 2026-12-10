// RUN: split-file %s %t
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=all,inline %t/loop.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=LOOP
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers %t/spec.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=SPEC
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-containers -mllvm -clangir-structured-inline \
// RUN:   -mllvm -clangir-structured-inline-policy=all \
// RUN:   -mllvm -clangir-structured-inline-threshold=1000 %t/spec.cpp -o - \
// RUN:   | FileCheck %s --check-prefix=SPEC-INLINED

// The access in the wrapper (`_ZTW`) of a thread_local with a dynamic
// initializer is marked `tls_init` until LoweringPrepare, which puts the call
// to the initializer (`_ZTH`) in front of every marked access, wherever a pass
// copied it. The loop pass's `inline` entry and the clones of StdSpecialize
// copy the access or the call to the wrapper, and each copy calls the
// initializer first after LoweringPrepare.

//--- loop.cpp
extern "C" int printf(const char *, ...);
struct A {
  int v;
  A() : v(7) { printf("A init\n"); }
};
thread_local A t;
static int same(int x) { return x; }

// Inlined, the loop unrolls: each copy of the access calls `_ZTH1t` first.
// LOOP-NOT: thread_local tls_init
// LOOP-LABEL: cir.func dso_local @_Z6copy2tPiPKi
// LOOP-NOT: cir.call @_ZTW1t
// LOOP:       cir.call @_ZTH1t()
// LOOP-NEXT:  cir.get_global thread_local @t
// LOOP-NOT: cir.call @_ZTW1t
// LOOP:       cir.call @_ZTH1t()
// LOOP-NEXT:  cir.get_global thread_local @t
// LOOP-NOT: cir.call @_ZTW1t
// LOOP:       cir.return
// LOOP-NOT: thread_local tls_init
void copy2t(int *a, const int *b) {
  for (int i = 0; i < 2; ++i)
    a[i] = same(b[i]) + t.v;
}

//--- spec.cpp
using size_t = __SIZE_TYPE__;
namespace std {
inline namespace __1 {
template <class C> struct char_traits {};
template <class T> struct allocator {};
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long {
    size_t __cap_, __size_;
    C *__data_;
  };
  struct __short {
    unsigned char __size_;
    C __data_[23];
  };
  union {
    __long __l;
    __short __s;
  };

public:
  basic_string(const C *s);
  ~basic_string();
  const C &operator[](size_t i) const noexcept;
};
using string = basic_string<char>;
} // namespace __1
} // namespace std

extern "C" int printf(const char *, ...);
struct A {
  int v;
  A() : v(7) { printf("A init\n"); }
};
thread_local A t;

// The clone made for the literal keeps the call to the wrapper; inlined
// after, the clone's access calls `_ZTH1t` first.
// SPEC-LABEL: cir.func {{.*}}@_ZL7inspectRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// SPEC:         cir.call @_ZTW1t()
// SPEC:         cir.return
// SPEC-INLINED-NOT: thread_local tls_init
// SPEC-INLINED-LABEL: cir.func {{.*}}@_ZL7inspectRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE.spec.
// SPEC-INLINED-NOT:   cir.call @_ZTW1t
// SPEC-INLINED:       cir.call @_ZTH1t()
// SPEC-INLINED-NEXT:  cir.get_global thread_local @t
// SPEC-INLINED:       cir.return
// SPEC-INLINED-NOT: thread_local tls_init
__attribute__((noinline)) static int inspect(const std::string &s) {
  return (int)s[1] + t.v;
}
int call() {
  std::string s("meta");
  return inspect(s);
}
