// RUN: %clang -fclangir -fclangir-function-devirt-ipa -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-llvm -S %s -o - 2>&1 | FileCheck %s
// RUN: %clang -fclangir -fclangir-function-devirt-ipa -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -emit-llvm -S %s -o - 2>&1 | FileCheck --check-prefix=NOGROUP %s
//
// A devirt clone is a TU-local specialization and must have TU-local linkage.
//
// `linkage` and `comdat` are inherent attributes of `cir.func`, so `clone()`
// copies them. Every other test here uses a `static` callee, which is internal
// and carries no comdat -- so the shape below, an INLINE (linkonce_odr) callee,
// was uncovered. The clone used to come out as:
//
//   $"..._devirt._ZZL6helpervENK3$_0clEv.p0" = comdat any
//   define linkonce_odr ... @"..._devirt._ZZL6helpervENK3$_0clEv.p0"(...) comdat
//
// while `specializationName()` builds that name from the callee's and the
// callable's mangled names, neither of which is unique across TUs (a lambda's
// `$_N` ordinal is per-TU; an internal enclosing function adds no uniquifier).
// Two TUs then emit same-named clones with different bodies and the linker
// keeps whichever came first -- a silent, link-order-dependent miscompile:
//
//   a.cpp: static int helper() { ...[]{ return 1; }... }
//   b.cpp: static int helper() { ...[]{ return 2; }... }
//   link a.o b.o -> a=1 b=1    link b.o a.o -> a=2 b=2    correct: a=1 b=2
//
// This is also the only LLVM-level test for the pass; the rest stop at
// `-emit-cir`, which cannot see linkage or comdat groups.

#include <functional>

// INLINE, not static: linkonce_odr, therefore a comdat to inherit.
inline int invoke_func(std::function<int()> f) { return f(); }

// The lambda is inside an internal-linkage function, so its mangled name
// carries a per-TU `$_0` ordinal and no uniquifier -- the collidable shape.
static int helper() {
  std::function<int()> f = []() { return 1; };
  return invoke_func(f);
}

int test_devirt_clone_linkage() { return helper(); }

// The clone is produced and is internal.
// CHECK: define internal {{.*}}@"{{.*}}.devirt.{{.*}}.p0"

// Neither the clone's definition nor a comdat selector for it carries a group.
// NOGROUP-NOT: devirt{{.*}} comdat
// NOGROUP-NOT: devirt{{.*}} = comdat
