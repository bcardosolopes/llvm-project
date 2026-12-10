// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 \
// RUN:   -mrelocation-model pic -pic-level 2 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-raise \
// RUN:   -mllvm -cir-test-container-state -I %S/Inputs %s -o - \
// RUN:   | FileCheck %s --check-prefix=FACTS

// In position-independent code a default-visibility alias that is not
// dso_local can be preempted by another module's definition of the same
// symbol: a call to it may not run its aliasee. The alias's cir.func has no
// body, so its MLIR symbol is private whatever its linkage; exactness comes
// from the linkage, dso_local and the visibility, never from that.

#include "std-containers.h"

static size_t len_fn(const std::string &s) { return s.size(); }
#define LEN_FN "_ZL6len_fnRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE"
extern "C" size_t a_default(const std::string &) __attribute__((alias(LEN_FN)));
extern "C" __attribute__((visibility("hidden"))) size_t
a_hidden(const std::string &) __attribute__((alias(LEN_FN)));
extern "C" __attribute__((visibility("protected"))) size_t
a_protected(const std::string &) __attribute__((alias(LEN_FN)));
// A default-visibility function with a body: clang makes it dso_local in
// this mode (no semantic interposition), so a call binds to it.
extern "C" size_t f_default(const std::string &s) { return s.size(); }

// FACTS-LABEL: @_Z11via_defaultv(
// FACTS: container_facts = "dtor: size [0, inf], escaped"
size_t via_default() {
  std::string s("hi");
  return a_default(s);
}

// FACTS-LABEL: @_Z10via_hiddenv(
// FACTS: container_facts = "dtor: size [2, 2]
size_t via_hidden() {
  std::string s("hi");
  return a_hidden(s);
}

// FACTS-LABEL: @_Z13via_protectedv(
// FACTS: container_facts = "dtor: size [2, 2]
size_t via_protected() {
  std::string s("hi");
  return a_protected(s);
}

// FACTS-LABEL: @_Z12via_functionv(
// FACTS: container_facts = "dtor: size [2, 2]
size_t via_function() {
  std::string s("hi");
  return f_default(s);
}
