// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a remarks=true})' \
// RUN:   -o %t.off.cir 2>&1 | FileCheck %s --check-prefix=OFF-REMARK
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefix=OFF
// RUN: cir-opt %t.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a remarks=true simplify-pipeline="cir-structured-mem2reg,cir-structured-sccp{erase-dead-tails=true},cir-peephole,cir-gvn"})' \
// RUN:   -o %t.on.cir 2>&1 | FileCheck %s --check-prefix=ON-REMARK
// RUN: FileCheck --input-file=%t.on.cir %s --check-prefix=ON
// RUN: %clang --target=aarch64-linux-android26 -std=c++20 -O1 -fclangir \
// RUN:   -fclangir-fat-objects -g -fclangir-fat-objects-debug-info -c %s \
// RUN:   -o %t.g.o
// RUN: llvm-objcopy --dump-section=.cir=%t.g.cir %t.g.o /dev/null
// RUN: cir-opt %t.g.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a remarks=true simplify-pipeline="cir-structured-mem2reg,cir-structured-sccp{erase-dead-tails=true},cir-peephole,cir-gvn"})' \
// RUN:   --emit-bytecode -o %t.g.on.cir 2>&1 | FileCheck %s --check-prefix=ON-REMARK
// RUN: cir-opt %t.g.on.cir -o - | FileCheck %s --check-prefix=ON
// RUN: cir-translate --cir-to-llvmir %t.g.on.cir -o %t.g.ll
// RUN: opt -passes=verify -disable-output %t.g.ll
// RUN: not cir-opt %t.cir --pass-pipeline='builtin.module(cir-structured-inline{policy=slot-a simplify-pipeline="no-such-pass"})' \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=BAD
//
// With `simplify-pipeline`, policy `slot-a` simplifies the functions of each
// strongly connected component once the calls in them are inlined, before
// any caller sizes them. `mode` inlines into `pick`, and the simplification
// folds `pick` down to `x + 1`, which a `minsize` caller then takes.
// Without it, `pick` is sized with its dead branch and stays a call. With
// debug information, through a fat object as the compile writes it, the
// same calls inline: debug values decide nothing, and the debug values the
// simplification leaves without a value still lower to valid LLVM IR.

int ext(int);

static int mode() { return 0; }

static int pick(int x) {
  int r;
  if (mode() == 0)
    r = x + 1;
  else
    r = ext(x) * 3 + ext(x + 1) * 5 + ext(x + 2);
  return r;
}

// OFF-REMARK: inlined _ZL4modev (only use)
// OFF-REMARK-NOT: inlined _ZL4picki
// OFF-LABEL: cir.func {{.*}} @_Z1ai(
// OFF: cir.call @_ZL4picki
// ON-REMARK: inlined _ZL4modev (only use)
// ON-REMARK: inlined _ZL4picki (size)
// ON-REMARK: inlined _ZL4picki (size)
// ON-LABEL: cir.func {{.*}} @_Z1ai(
// ON-NOT: cir.call
// ON: cir.return
__attribute__((minsize)) int a(int x) { return pick(x); }
__attribute__((minsize)) int b(int x) { return pick(x + 7); }

// Functions in one strongly connected component are simplified together
// after the component, and their calls to each other stay calls: `even`
// inlines into `parity`, and its call of `odd` stays.
static int odd(int n);
static int even(int n) { return n == 0 ? 1 : odd(n - 1); }
static int odd(int n) { return n == 0 ? 0 : even(n - 1); }

// ON-LABEL: cir.func {{.*}} @_Z6parityi(
// ON: cir.call @_ZL3oddi
int parity(int n) { return even(n) + even(n + 1); }

// BAD: cannot parse simplify-pipeline 'no-such-pass'
