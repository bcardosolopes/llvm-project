// A static local that is the statement of a `case` or `default` label in a
// nested block is emitted in that label's `cir.case` region, but its scope
// goes on after the case op. CIRGen takes its address at the start of the
// function, so the later uses read the address of the static. Before, the
// later uses read a value defined in the case region: the text form did not
// parse back, and the bytecode of a fat object's `.cir` section bound the use
// to another value of the function (here the argument `p`) with no error.
//
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -O0 -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir -o %t.read.cir
// RUN: FileCheck --input-file=%t.read.cir %s --check-prefix=CIR
// RUN: cir-translate -cir-to-llvmir %t.read.cir -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
//
// With only the first function, the bytecode read binds the use to `p`
// with no error; the checks see the load read the static.
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -O0 -DONLY_SILENT -c %s -o %t.silent.o
// RUN: llvm-objcopy --dump-section=.cir=%t.silent.cir %t.silent.o /dev/null
// RUN: cir-opt %t.silent.cir -o - | FileCheck %s --check-prefix=SCIR
// RUN: cir-opt %t.silent.cir -o - | cir-translate -cir-to-llvmir - -o - \
// RUN:   | FileCheck %s --check-prefix=SLLVM
//
// The text form parses back.
// RUN: %clang_cc1 -triple aarch64-none-linux-android21 -std=c++17 \
// RUN:     -fclangir -emit-cir %s -o %t.text.cir
// RUN: cir-opt %t.text.cir -o /dev/null

extern "C" [[noreturn]] void die(unsigned);
extern "C" unsigned g_side;
extern "C" unsigned initv(unsigned x) {
  g_side += x;
  return x * 10u;
}
struct D {
  unsigned v;
  D(unsigned x);
};

// The use after the case read `*p` instead of `s`.
extern "C" unsigned after_die(unsigned *p, unsigned k) {
  unsigned r = 1;
  switch (k) {
  case 0: {
    die(r);
  case 1:
    static unsigned s = initv(4);
    r += s;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @after_die(
// CIR-NEXT:    %[[S:.*]] = cir.get_global @_ZZ9after_dieE1s : !cir.ptr<!u32i>
// CIR:         cir.case(equal, [#cir.int<1> : !u32i])
// CIR:         } {cir.case_likelihoods
// CIR-NEXT:    cir.load align(4) %[[S]] : !cir.ptr<!u32i>, !u32i
// LLVM-LABEL: define {{.*}} @after_die(
// LLVM:         load i32, ptr @_ZZ9after_dieE1s, align 4
// LLVM:       ret i32
// SCIR-LABEL: cir.func {{.*}} @after_die(
// SCIR-NEXT:    %[[S:.*]] = cir.get_global @_ZZ9after_dieE1s : !cir.ptr<!u32i>
// SCIR:         } {cir.case_likelihoods
// SCIR-NEXT:    cir.load align(4) %[[S]] : !cir.ptr<!u32i>, !u32i
// SLLVM-LABEL: define {{.*}} @after_die(
// SLLVM:         load i32, ptr @_ZZ9after_dieE1s, align 4

#ifndef ONLY_SILENT
// The bytecode bound the use to `k`, a `u32`, and failed to verify.
extern "C" unsigned after_break(unsigned k) {
  unsigned r = 1;
  switch (k) {
  case 0: {
    r = 2;
    break;
  default:
    static unsigned s = initv(5);
    r += s;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @after_break(
// CIR-NEXT:    %[[S:.*]] = cir.get_global @_ZZ11after_breakE1s
// CIR:         cir.case(default, [])
// CIR:         } {cir.case_likelihoods
// CIR-NEXT:    cir.load align(4) %[[S]]

// A static object, and chained labels.
extern "C" unsigned object(unsigned k) {
  unsigned r = 1;
  switch (k) {
  case 0: {
    r = 2;
    break;
  case 1:
  case 2:
    static D s(8);
    r += s.v;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @object(
// CIR-NEXT:    %[[S:.*]] = cir.get_global @_ZZ6objectE1s : !cir.ptr<!rec_D>
// CIR:         cir.get_member %[[S]][0] {name = "v"}

// The address of the static is returned after the case.
extern "C" unsigned *address(unsigned *p, unsigned k) {
  switch (k) {
  case 0: {
    break;
  case 1:
    static unsigned s = 11;
    return &s;
  }
  }
  return p;
}
// CIR-LABEL: cir.func {{.*}} @address(
// CIR-NEXT:    %[[S:.*]] = cir.get_global @_ZZ7addressE1s
// CIR:         cir.store %[[S]], %{{.*}} : !cir.ptr<!u32i>, !cir.ptr<!cir.ptr<!u32i>>
// LLVM-LABEL: define {{.*}} @address(
// LLVM:         store ptr @_ZZ7addressE1s, ptr

// A static local in a braced case keeps its address in place.
extern "C" unsigned braced(unsigned k) {
  unsigned r = 1;
  switch (k) {
  case 1: {
    static unsigned s = initv(1);
    r += s;
  }
  }
  return r;
}
// CIR-LABEL: cir.func {{.*}} @braced(
// CIR-NOT:     cir.get_global @_ZZ6bracedE1s
// CIR:         cir.case(equal, [#cir.int<1> : !u32i])
// CIR:         cir.get_global @_ZZ6bracedE1s
#endif
