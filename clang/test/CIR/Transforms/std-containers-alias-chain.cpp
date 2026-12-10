// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -O1 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir -mllvm -cir-std-raise \
// RUN:   -mllvm -cir-test-container-state -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=FACTS
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -O1 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-containers-rewrites=callee -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=CALLEE

// An alias chain is followed only while every alias in it is exact. A weak
// alias may be replaced by another definition at the link, and an ifunc
// names its resolver, so the body at the end of the chain is not what a
// call through it runs. A strong alias to a weak alias is such a chain: a
// strong `w_*` in another unit may change the string (it is not const), so
// the call keeps no fact and the string escapes.

#include "std-containers.h"

void keep(std::string *s);

static size_t len_fn(const std::string &s) { return s.size(); }
extern "C" size_t w_len(const std::string &)
    __attribute__((weak, alias("_ZL6len_fnRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE")));
extern "C" size_t a_len(const std::string &) __attribute__((alias("w_len")));
// A direct call makes `w_len` a function of the module, not only an alias.
size_t direct_weak(const std::string &s) { return w_len(s); }

// FACTS-LABEL: cir.func dso_local @_Z12caller_chainv(
// FACTS: container_facts = "ctor_cstr: size [0, inf], local"
// FACTS: container_facts = "dtor: size [0, inf], escaped"
size_t caller_chain() {
  std::string s("hi");
  return a_len(s);
}

// FACTS-LABEL: cir.func dso_local @_Z11facts_chainv(
// FACTS: container_facts = "clear: size [0, inf], escaped"
// FACTS: container_facts = "size: size [0, inf], escaped"
size_t facts_chain() {
  std::string s("abc");
  keep(&s);
  s.clear();
  size_t r = a_len(s);
  return r + s.size();
}

// An alias of an ifunc: the specializer must not take the resolver's body
// as the callee's.
static size_t impl_g(const std::string &s, int n) { return s.size() + n; }
extern "C" size_t (*resolve_g())(const std::string &, int) { return impl_g; }
extern "C" size_t g(const std::string &, int) __attribute__((ifunc("resolve_g")));
extern "C" size_t a_ifunc(const std::string &, int) __attribute__((alias("g")));
size_t direct_ifunc(const std::string &s, int n) { return g(s, n); }

// FACTS-LABEL: cir.func dso_local @_Z12caller_ifunci(
// FACTS: container_facts = "dtor: size [0, inf], escaped"
// CALLEE-LABEL: cir.func dso_local @_Z12caller_ifunci(
// CALLEE: cir.call exception @a_ifunc(
// CALLEE-NOT: .spec
// CALLEE: cir.return
size_t caller_ifunc(int n) {
  std::string s("hi");
  return a_ifunc(s, n);
}
