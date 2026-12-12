// With -fsyntax-only, CIRGen emits the bodies -Wreturn-type reads, unused ones
// included, as the CFG check analyzes them.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fsyntax-only -Wreturn-type -std=c++20 -isystem %S/Inputs %s -verify=expected,unemitted,cfg
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fsyntax-only -fclangir-analysis-warnings=return-type -Wreturn-type -std=c++20 -isystem %S/Inputs %s -verify=expected,unemitted
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -fclangir-analysis-warnings=return-type -Wreturn-type -std=c++20 -isystem %S/Inputs %s -o /dev/null -verify

// Like the CFG check, nothing is analyzed after an error.
// RUN: not %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fsyntax-only -fclangir-analysis-warnings=return-type -Wreturn-type -std=c++20 -isystem %S/Inputs %s -DSEMA_ERROR 2>&1 | FileCheck %s --check-prefix=SEMA-ERROR

int used(int x) {
  if (x)
    return 1;
} // expected-warning {{non-void function does not return a value in all control paths}}

static int unused_static(int x) {
  if (x)
    return 1;
} // unemitted-warning {{non-void function does not return a value in all control paths}}

inline int unused_inline() {
} // unemitted-warning {{non-void function does not return a value}}

struct S {
  int method() {
  } // unemitted-warning {{non-void function does not return a value}}
  virtual int virt() {
  } // unemitted-warning {{non-void function does not return a value}}
  ~S() {}
};

void lambda() {
  (void)[]() -> int {
  }; // unemitted-warning {{non-void lambda does not return a value}}
}

// Functions that return no value are not emitted.
void returns_void() {}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreturn-type"
inline int ignored() {}
#pragma clang diagnostic pop

#include <return-type-system.h>

// TODO(cir): The analysis does not fold a switch on a constant condition yet,
// so ClangIR, which issues the warning, does not check this function.
int constant_switch() {
  switch (0) {
  default:
    break;
  }
} // cfg-warning {{non-void function does not return a value}}

#ifdef SEMA_ERROR
int sema_error = undeclared;
#endif

// SEMA-ERROR-NOT: does not return a value
// SEMA-ERROR: error: use of undeclared identifier 'undeclared'
// SEMA-ERROR-NOT: does not return a value
