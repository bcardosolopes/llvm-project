// Shape class A, ABI-coerced records (extra fold, allowed under the
// semantic-parity criterion): classic keeps the constructor only because
// of the IR shape; the evaluation writes the record's own value, which is
// the value dynamic initialization stores. The PASS lines check it.
//
// Audit cases for cir-global-opt static-ctors against classic's pre-link
// GlobalOpt. Each input is compiled both ways; both must give classic's
// result.
//
// pair.cpp: a two-int pair returned by value. Classic's call returns it as
// one i64 (the AArch64 ABI) and stores that i64 to the pair, which
// llvm::Evaluator cannot split into the two fields, so the constructor
// stays. The ClangIR at this point returns the record itself, which the
// evaluator writes whole: an extra fold.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/pair.cpp -o - | FileCheck %s --check-prefix=PAIR
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/pair.cpp -o %t/pair.cir
// RUN: cir-opt %t/pair.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/pair.sc.cir
// RUN: cir-translate %t/pair.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=PAIR-PASS
//
// PAIR: @llvm.global_ctors = {{.*}}ptr @_GLOBAL__sub_I_pair.cpp

// PAIR-PASS: @pr = {{.*}}global %{{.*}}pair{{.*}} { i32 3, i32 4 }
// PAIR-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- pair.cpp
template <class A, class B> struct pair { A first; B second; };
template <class A, class B> pair<A, B> make_pair(A a, B b) {
  return pair<A, B>{a, b};
}
static int three = 3;
pair<int, int> pr = make_pair(three, 4);
int get() { return pr.first; }
