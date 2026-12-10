// Verify that -fclangir-emit-pass-remarks turns on the missed/passed-remark
// stream for the CIR optimization passes without requiring the user to also
// pass -Rpass=cir-* / -Rpass-missed=cir-* explicitly.
//
// We use refcount-opt: it has an `emit-missed-remarks` pass option that's
// off by default, gated by `-fclangir-emit-pass-remarks` (the new flag
// turns it on for both refcount-opt and function-devirt). The shared_ptr
// pattern below is rejected (the pointer escapes via the call to g),
// producing 2-3 distinct rejection remarks at the loaded-copy + dtor sites.
//
// Without the flag, the rejection remarks are suppressed.
// RUN: %clang -fclangir -fclangir-refcount-opt -std=c++17 \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=SILENT --allow-empty
//
// With -fclangir-emit-pass-remarks, the rejection remarks surface on stderr
// without the user having to also specify -Rpass-missed=cir-refcount-opt.
// RUN: %clang -fclangir -fclangir-refcount-opt \
// RUN:   -fclangir-emit-pass-remarks -std=c++17 \
// RUN:   -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=LOUD

#include <memory>

struct S { int x; };
void g(std::shared_ptr<S>);

void f(std::shared_ptr<S> p) {
  std::shared_ptr<S> q = p;
  g(q);
}

// SILENT-NOT: refcount-opt: rejected
// SILENT-NOT: cir-refcount-opt
//
// LOUD: refcount-opt: rejected
