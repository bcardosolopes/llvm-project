// Adversarial cases for the ClangIR container passes (audit 2026-11-26).
// Each CHECK states the correct output; every case failed before the fixes.
// Holes are numbered as in the audit.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -O1 -fcxx-exceptions -fexceptions \
// RUN:   -fclangir -emit-cir -mllvm -cir-std-containers -I %S/Inputs %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CHAIN --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=ASSIGN --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=WEAK --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=CAPTURE --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=SWITCH --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=OBSERVE --input-file=%t.cir
#include "std-containers-audit.h"

// Hole 5: the reference append() returns is the string itself; the second
// append goes through it. size() must not fold to 4: it folds to 35 or stays
// a call. The destructor stays, because the string is long.
// CHAIN-LABEL: cir.func dso_local @_Z5chainv
// CHAIN-NOT: cir.const #cir.int<4> : !u64i
// CHAIN: cir.const #cir.int<35> : !u64i
// CHAIN: cir.call {{.*}}D1Ev
// CHAIN-LABEL: cir.func dso_local @_Z13assign_rvaluev
size_t chain() {
  std::string s("ab");
  s.append("cd").append("0123456789012345678901234567890");
  return s.size();
}

// Hole 1: assign(basic_string&&) is a move assignment. The reserve after it
// is not covered by the 40-character capacity the string had before.
// ASSIGN-LABEL: cir.func dso_local @_Z13assign_rvaluev
// ASSIGN: cir.call {{.*}}7reserveEm
// ASSIGN-LABEL: cir.func dso_local @_Z9weak_namev
size_t assign_rvalue() {
  std::string s(40, 'x');
  std::string t("ab");
  s.assign(static_cast<std::string &&>(t));
  s.reserve(30);
  return s.capacity();
}

// Hole 2: a weak constant array may be replaced at the link.
extern const char kName[];
__attribute__((weak)) extern const char kName[] = "abc";
// WEAK-LABEL: cir.func dso_local @_Z9weak_namev
// WEAK-NOT: cir.const #cir.int<3> : !u64i
// WEAK: cir.call {{.*}}4sizeEv
// WEAK: cir.return
size_t weak_name() {
  std::string s(kName);
  return s.size();
}

// Hole 4: the specialized callee publishes its parameter's address and
// another function grows the string through it.
static std::string *g_p;
__attribute__((noinline)) static void grow() { g_p->append("0123456789012345678901234567890"); }
__attribute__((noinline)) static size_t callee(const std::string &s) {
  g_p = const_cast<std::string *>(&s);
  grow();
  return s.size();
}
// CAPTURE-LABEL: cir.func {{.*}}@_ZL6calleeRKNSt3__112basic_string
// CAPTURE-NOT: cir.const #cir.int<3> : !u64i
// CAPTURE: cir.call {{.*}}4sizeEv
// CAPTURE: cir.return
size_t capture() {
  std::string s("abc");
  return callee(s);
}

// Hole 6: a switch case that ends in `break` has no edge out of it in the
// container dataflow, so the push_back never reaches the size() after the
// loop, which folds to 0. size() must stay a call.
// SWITCH-LABEL: cir.func dso_local @_Z11loop_switchi
// SWITCH: cir.call {{.*}}4sizeEv
// SWITCH: cir.return
size_t loop_switch(int x) {
  std::string s;
  for (int i = 0; i < 3; ++i) {
    switch (x) {
    case 0:
      s.push_back('a');
      break;
    }
  }
  return s.size();
}

// Hole 3: a const member that may allocate or throw (e.g. `substr`) may run
// program code and write the vector. Only verified non-allocating observers
// leave the loop's room proof standing.
// OBSERVE-LABEL: cir.func dso_local @_Z15observe_in_loop
// OBSERVE-NOT: 9push_back{{.*}}.spec.
// OBSERVE: cir.return
void observe_in_loop(std::vector<int> &out, const std::string &s, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i) {
    (void)s.substr(0, 1);
    out.push_back(i);
  }
}

// The same loop with an audited non-throwing observer keeps the rewrite.
// OBSERVE-LABEL: cir.func dso_local @_Z16observer_in_loop
// OBSERVE: 9push_back{{.*}}.spec.
// OBSERVE: cir.return
void observer_in_loop(std::vector<int> &out, const std::string &s, int n) {
  out.clear();
  out.reserve(n);
  for (int i = 0; i < n; ++i) {
    (void)s.size();
    (void)s.find('x');
    out.push_back(i);
  }
}
