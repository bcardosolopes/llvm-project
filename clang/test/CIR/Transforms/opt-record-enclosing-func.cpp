// Every per-site .cir_opportunity record carries the MANGLED NAME of the
// function it sits in.
//
// Why the field exists: the records are one of two censuses of the same app.
// The other one (-fstd-lib-stats) knows a call site only by its caller's
// mangled name and has no location; a record knows only file:line:col and had
// no caller. With nothing in common the two could be crossed only at LIBRARY
// granularity, which is exactly where a whole-app join stopped. `func` is that missing column.
//
// The name is attached as diagnostic METADATA (cir::attachEnclosingSymbol), not
// appended to the message, so the -Rpass stream text is byte-identical to
// before -- see the STREAM checks at the bottom.

// --- =embed: every record names its enclosing function ----------------------
// RUN: %clang -fclangir -fclangir-refcount-opt -fclangir-function-devirt \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-opt-evaluate-only \
// RUN:   -fclangir-emit-pass-remarks=embed \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -c %s -o %t.o
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.sect %t.o
// RUN: FileCheck %s --check-prefix=KEY --input-file=%t.sect
//
// KEY: "version": 2
// KEY-DAG: "func": "_Z18rc_intervening_use
// KEY-DAG: "func": "_Z14fd_addressablev"

// The two invariants that cannot be spelled as FileCheck lines: EVERY record
// has the key, and cir-refcount-opt's per-site records now match its aggregate
// reject counters exactly (they used to carry 15% of them).
// RUN: python3 %S/Inputs/check-opt-record-func-key.py %t.sect \
// RUN:   _Z14fd_addressablev

// --- the stream transport is unchanged --------------------------------------
// Metadata is never printed, so no remark text gains a function name.
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -fclangir-emit-pass-remarks=stream -Rpass-missed=cir \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STREAM
//
// STREAM: remark: {{.*}}std::function alloca used as non-this operand{{.*}}{{\[}}addressable{{\]}}
// STREAM-NOT: remark: {{.*}}_Z14fd_addressablev

#include <functional>
#include <memory>

struct S {
  int x;
};

// cir-refcount-opt reject site: the copy has an intervening use (it escapes
// into g), so the copy/destroy pair cannot be elided. Its record must name
// this function.
void g(std::shared_ptr<S>);
void rc_intervening_use(std::shared_ptr<S> p) {
  std::shared_ptr<S> q = p;
  g(q);
}

// cir-function-devirt reject site (addressable): the std::function local is
// copied into another function -- an escaping, non-'this' use.
int consume(std::function<int(int)> g);
int fd_addressable() {
  std::function<int(int)> fn = [](int x) { return x + 1; };
  return consume(fn);
}
