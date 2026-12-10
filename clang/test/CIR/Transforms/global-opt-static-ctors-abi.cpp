// Records: shape class A (records written as records where classic stores
// what the calling convention coerced them to) and class B (copies through
// allocas by the alloca's own elements, where classic's SROA cuts
// partitions). llvm::Evaluator refuses a coerced integer store that spans
// fields, so classic keeps those constructors. The evaluation folds such a
// shape only where the fold writes nothing but the variable whose
// initializer ran ([basic.start.static]p3); otherwise it keeps the
// constructor, even where classic folds (named p3 refusals). -PASS rows are
// where the two differ.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/pair4.cpp -o - | FileCheck %s --check-prefix=A64-PAIR4
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/pair4.cpp -o %t/pair4.A64.cir
// RUN: cir-opt %t/pair4.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/pair4.A64.sc.cir
// RUN: cir-translate %t/pair4.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-PAIR4-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/pair8.cpp -o - | FileCheck %s --check-prefix=A64-PAIR8
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/pair8.cpp -o %t/pair8.A64.cir
// RUN: cir-opt %t/pair8.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/pair8.A64.sc.cir
// RUN: cir-translate %t/pair8.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-PAIR8-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/one.cpp -o - | FileCheck %s --check-prefix=A64-ONE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/one.cpp -o %t/one.A64.cir
// RUN: cir-opt %t/one.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/one.A64.sc.cir
// RUN: cir-translate %t/one.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-ONE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/q16.cpp -o - | FileCheck %s --check-prefix=A64-Q16
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/q16.cpp -o %t/q16.A64.cir
// RUN: cir-opt %t/q16.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/q16.A64.sc.cir
// RUN: cir-translate %t/q16.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-Q16
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/ptrbox.cpp -o - | FileCheck %s --check-prefix=A64-PTRBOX
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/ptrbox.cpp -o %t/ptrbox.A64.cir
// RUN: cir-opt %t/ptrbox.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/ptrbox.A64.sc.cir
// RUN: cir-translate %t/ptrbox.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-PTRBOX
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/byval.cpp -o - | FileCheck %s --check-prefix=A64-BYVAL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/byval.cpp -o %t/byval.A64.cir
// RUN: cir-opt %t/byval.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/byval.A64.sc.cir
// RUN: cir-translate %t/byval.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-BYVAL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/assign.cpp -o - | FileCheck %s --check-prefix=A64-ASSIGN
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/assign.cpp -o %t/assign.A64.cir
// RUN: cir-opt %t/assign.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/assign.A64.sc.cir
// RUN: cir-translate %t/assign.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-ASSIGN
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/arg.cpp -o - | FileCheck %s --check-prefix=A64-ARG
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/arg.cpp -o %t/arg.A64.cir
// RUN: cir-opt %t/arg.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/arg.A64.sc.cir
// RUN: cir-translate %t/arg.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-ARG
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/chain.cpp -o - | FileCheck %s --check-prefix=A64-CHAIN
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/chain.cpp -o %t/chain.A64.cir
// RUN: cir-opt %t/chain.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/chain.A64.sc.cir
// RUN: cir-translate %t/chain.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-CHAIN
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/late.cpp -o - | FileCheck %s --check-prefix=A64-LATE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/late.cpp -o %t/late.A64.cir
// RUN: cir-opt %t/late.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/late.A64.sc.cir
// RUN: cir-translate %t/late.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LATE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/assignq.cpp -o - | FileCheck %s --check-prefix=A64-ASSIGNQ
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/assignq.cpp -o %t/assignq.A64.cir
// RUN: cir-opt %t/assignq.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/assignq.A64.sc.cir
// RUN: cir-translate %t/assignq.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-ASSIGNQ-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/partial.cpp -o - | FileCheck %s --check-prefix=A64-PARTIAL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/partial.cpp -o %t/partial.A64.cir
// RUN: cir-opt %t/partial.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/partial.A64.sc.cir
// RUN: cir-translate %t/partial.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-PARTIAL-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/hfa.cpp -o - | FileCheck %s --check-prefix=A64-HFA
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/hfa.cpp -o %t/hfa.A64.cir
// RUN: cir-opt %t/hfa.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/hfa.A64.sc.cir
// RUN: cir-translate %t/hfa.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-HFA-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/hfa2.cpp -o - | FileCheck %s --check-prefix=A64-HFA2
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/hfa2.cpp -o %t/hfa2.A64.cir
// RUN: cir-opt %t/hfa2.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/hfa2.A64.sc.cir
// RUN: cir-translate %t/hfa2.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-HFA2-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/pair4.cpp -o - | FileCheck %s --check-prefix=ARM-PAIR4
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/pair4.cpp -o %t/pair4.ARM.cir
// RUN: cir-opt %t/pair4.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/pair4.ARM.sc.cir
// RUN: cir-translate %t/pair4.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-PAIR4-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/pair8.cpp -o - | FileCheck %s --check-prefix=ARM-PAIR8
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/pair8.cpp -o %t/pair8.ARM.cir
// RUN: cir-opt %t/pair8.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/pair8.ARM.sc.cir
// RUN: cir-translate %t/pair8.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-PAIR8
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/one.cpp -o - | FileCheck %s --check-prefix=ARM-ONE
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/one.cpp -o %t/one.ARM.cir
// RUN: cir-opt %t/one.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/one.ARM.sc.cir
// RUN: cir-translate %t/one.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-ONE
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/q16.cpp -o - | FileCheck %s --check-prefix=ARM-Q16
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/q16.cpp -o %t/q16.ARM.cir
// RUN: cir-opt %t/q16.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/q16.ARM.sc.cir
// RUN: cir-translate %t/q16.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-Q16
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/ptrbox.cpp -o - | FileCheck %s --check-prefix=ARM-PTRBOX
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/ptrbox.cpp -o %t/ptrbox.ARM.cir
// RUN: cir-opt %t/ptrbox.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/ptrbox.ARM.sc.cir
// RUN: cir-translate %t/ptrbox.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-PTRBOX
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/byval.cpp -o - | FileCheck %s --check-prefix=ARM-BYVAL
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/byval.cpp -o %t/byval.ARM.cir
// RUN: cir-opt %t/byval.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/byval.ARM.sc.cir
// RUN: cir-translate %t/byval.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-BYVAL
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/assign.cpp -o - | FileCheck %s --check-prefix=ARM-ASSIGN
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/assign.cpp -o %t/assign.ARM.cir
// RUN: cir-opt %t/assign.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/assign.ARM.sc.cir
// RUN: cir-translate %t/assign.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-ASSIGN-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/arg.cpp -o - | FileCheck %s --check-prefix=ARM-ARG
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/arg.cpp -o %t/arg.ARM.cir
// RUN: cir-opt %t/arg.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/arg.ARM.sc.cir
// RUN: cir-translate %t/arg.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-ARG-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/chain.cpp -o - | FileCheck %s --check-prefix=ARM-CHAIN
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/chain.cpp -o %t/chain.ARM.cir
// RUN: cir-opt %t/chain.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/chain.ARM.sc.cir
// RUN: cir-translate %t/chain.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-CHAIN-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/late.cpp -o - | FileCheck %s --check-prefix=ARM-LATE
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/late.cpp -o %t/late.ARM.cir
// RUN: cir-opt %t/late.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/late.ARM.sc.cir
// RUN: cir-translate %t/late.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LATE-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/assignq.cpp -o - | FileCheck %s --check-prefix=ARM-ASSIGNQ
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/assignq.cpp -o %t/assignq.ARM.cir
// RUN: cir-opt %t/assignq.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/assignq.ARM.sc.cir
// RUN: cir-translate %t/assignq.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-ASSIGNQ
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/partial.cpp -o - | FileCheck %s --check-prefix=ARM-PARTIAL
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/partial.cpp -o %t/partial.ARM.cir
// RUN: cir-opt %t/partial.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/partial.ARM.sc.cir
// RUN: cir-translate %t/partial.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-PARTIAL-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/hfa.cpp -o - | FileCheck %s --check-prefix=ARM-HFA
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/hfa.cpp -o %t/hfa.ARM.cir
// RUN: cir-opt %t/hfa.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/hfa.ARM.sc.cir
// RUN: cir-translate %t/hfa.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-HFA-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/hfa2.cpp -o - | FileCheck %s --check-prefix=ARM-HFA2
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/hfa2.cpp -o %t/hfa2.ARM.cir
// RUN: cir-opt %t/hfa2.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/hfa2.ARM.sc.cir
// RUN: cir-translate %t/hfa2.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-HFA2-PASS

// A 4-byte pair initializing itself: an i32 on both targets, which classic
// stores across the two i16 fields and keeps; the evaluation folds (A).
// A64-PAIR4: @pr = {{.*}}global %{{.*}}pair{{.*}} zeroinitializer
// A64-PAIR4: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_pair4.cpp
// A64-PAIR4-PASS: @pr = {{.*}}global %{{.*}}pair{{.*}} { i16 3, i16 4 }
// A64-PAIR4-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// An 8-byte pair: an i64 on AArch64 (classic keeps, the evaluation folds);
// through memory on armv7 (both fold).
// A64-PAIR8: @pr = {{.*}}global %{{.*}}pair{{.*}} zeroinitializer
// A64-PAIR8: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_pair8.cpp
// A64-PAIR8-PASS: @pr = {{.*}}global %{{.*}}pair{{.*}} { i32 3, i32 4 }
// A64-PAIR8-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// One field: folds on both.
// A64-ONE: @one = {{.*}}global %struct.One { i64 7 }
// A64-ONE-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// Two longs: folds on both.
// A64-Q16: @q = {{.*}}global %struct.Q { i64 7, i64 2 }
// A64-Q16-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A pointer field written whole: folds on both.
// A64-PTRBOX: @pb = {{.*}}global %struct.PtrBox { ptr @_ZL1x }
// A64-PTRBOX-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A record passed by value to a callee that stores its fields: no class
// rule fires; both fold.
// A64-BYVAL-DAG: @ga = {{.*}}global i32 3
// A64-BYVAL-DAG: @gb = {{.*}}global i32 4
// A64-BYVAL-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// `init_obj`'s constructor writes `g4`, another variable. AArch64: classic
// keeps it (coerced integers across fields), and so does the evaluation (p3).
// armv7: classic folds it (records go through memory); the evaluation keeps
// it (a named p3 refusal).
// A64-ASSIGN: @g4 = {{.*}}global %struct.R4 zeroinitializer
// A64-ASSIGN: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_assign.cpp
// A64-ARG: @g4 = {{.*}}global %struct.R4 zeroinitializer
// A64-ARG: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_arg.cpp
// A64-CHAIN: @g4 = {{.*}}global %struct.R4 zeroinitializer
// A64-CHAIN: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_chain.cpp
// A64-LATE: @g4 = {{.*}}global %struct.R4 zeroinitializer
// A64-LATE: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_late.cpp
// Two longs into another variable: classic folds on AArch64; p3 keeps.
// A64-ASSIGNQ: @gq = {{.*}}global %struct.Q { i64 5, i64 6 }
// A64-ASSIGNQ-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-ASSIGNQ-PASS: @gq = {{.*}}global %struct.Q zeroinitializer
// A64-ASSIGNQ-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_assignq.cpp
// A record copied out of a local into another variable: classic folds; p3
// keeps.
// A64-PARTIAL: @g = {{.*}}global %struct.O { %struct.Q { i64 1, i64 2 }, i64 5 }
// A64-PARTIAL-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-PARTIAL-PASS: @g = {{.*}}global %struct.O zeroinitializer
// A64-PARTIAL-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_partial.cpp
// Homogeneous float records into another variable: classic folds; p3 keeps.
// A64-HFA: @gf = {{.*}}global %struct.F2 { float 1.000000e+00, float 2.000000e+00 }
// A64-HFA-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-HFA-PASS: @gf = {{.*}}global %struct.F2 zeroinitializer
// A64-HFA-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_hfa.cpp
// A64-HFA2-DAG: @gd = {{.*}}global %struct.D3 { double 1.000000e+00, double 2.000000e+00, double 3.000000e+00 }
// A64-HFA2-DAG: @g1 = {{.*}}global %struct.F1 { float 7.000000e+00 }
// A64-HFA2-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-HFA2-PASS-DAG: @gd = {{.*}}global %struct.D3 zeroinitializer
// A64-HFA2-PASS-DAG: @g1 = {{.*}}global %struct.F1 zeroinitializer
// A64-HFA2-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_hfa2.cpp
// ARM-PAIR4: @pr = {{.*}}global %{{.*}}pair{{.*}} zeroinitializer
// ARM-PAIR4: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_pair4.cpp
// ARM-PAIR4-PASS: @pr = {{.*}}global %{{.*}}pair{{.*}} { i16 3, i16 4 }
// ARM-PAIR4-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-PAIR8: @pr = {{.*}}global %{{.*}}pair{{.*}} { i32 3, i32 4 }
// ARM-PAIR8-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-ONE: @one = {{.*}}global %struct.One { i32 7 }
// ARM-ONE-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-Q16: @q = {{.*}}global %struct.Q { i32 7, i32 2 }
// ARM-Q16-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-PTRBOX: @pb = {{.*}}global %struct.PtrBox { ptr @_ZL1x }
// ARM-PTRBOX-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-BYVAL-DAG: @ga = {{.*}}global i32 3
// ARM-BYVAL-DAG: @gb = {{.*}}global i32 4
// ARM-BYVAL-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-ASSIGN: @g4 = {{.*}}global %struct.R4 { i32 1, i32 2, i32 3, i32 4 }
// ARM-ASSIGN-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-ASSIGN-PASS: @g4 = {{.*}}global %struct.R4 zeroinitializer
// ARM-ASSIGN-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_assign.cpp
// ARM-ARG: @g4 = {{.*}}global %struct.R4 { i32 1, i32 2, i32 3, i32 4 }
// ARM-ARG-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-ARG-PASS: @g4 = {{.*}}global %struct.R4 zeroinitializer
// ARM-ARG-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_arg.cpp
// ARM-CHAIN: @g4 = {{.*}}global %struct.R4 { i32 1, i32 2, i32 3, i32 4 }
// ARM-CHAIN-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-CHAIN-PASS: @g4 = {{.*}}global %struct.R4 zeroinitializer
// ARM-CHAIN-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_chain.cpp
// ARM-LATE: @g4 = {{.*}}global %struct.R4 { i32 5, i32 6, i32 7, i32 8 }
// ARM-LATE-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LATE-PASS: @g4 = {{.*}}global %struct.R4 zeroinitializer
// ARM-LATE-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_late.cpp
// ARM-ASSIGNQ: @gq = {{.*}}global %struct.Q zeroinitializer
// ARM-ASSIGNQ: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_assignq.cpp
// ARM-PARTIAL: @g = {{.*}}global %struct.O { %struct.Q { i32 1, i32 2 }, i32 5 }
// ARM-PARTIAL-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-PARTIAL-PASS: @g = {{.*}}global %struct.O zeroinitializer
// ARM-PARTIAL-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_partial.cpp
// ARM-HFA: @gf = {{.*}}global %struct.F2 { float 1.000000e+00, float 2.000000e+00 }
// ARM-HFA-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-HFA-PASS: @gf = {{.*}}global %struct.F2 zeroinitializer
// ARM-HFA-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_hfa.cpp
// ARM-HFA2-DAG: @gd = {{.*}}global %struct.D3 { double 1.000000e+00, double 2.000000e+00, double 3.000000e+00 }
// ARM-HFA2-DAG: @g1 = {{.*}}global %struct.F1 { float 7.000000e+00 }
// ARM-HFA2-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-HFA2-PASS-DAG: @gd = {{.*}}global %struct.D3 zeroinitializer
// ARM-HFA2-PASS-DAG: @g1 = {{.*}}global %struct.F1 zeroinitializer
// ARM-HFA2-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_hfa2.cpp

//--- pair4.cpp
template <class A, class B> struct pair { A first; B second; };
template <class A, class B> pair<A, B> make_pair(A a, B b) {
  return pair<A, B>{a, b};
}
static short three = 3;
pair<short, short> pr = make_pair(three, (short)4);
short get() { return pr.first; }

//--- pair8.cpp
template <class A, class B> struct pair { A first; B second; };
template <class A, class B> pair<A, B> make_pair(A a, B b) {
  return pair<A, B>{a, b};
}
static int three = 3;
pair<int, int> pr = make_pair(three, 4);
int get() { return pr.first; }

//--- one.cpp
struct One { long v; };
static One mk(long x) { return One{x}; }
static long seven = 7;
One one = mk(seven);
long get() { return one.v; }

//--- q16.cpp
struct Q { long a; long b; };
static Q mk(long x) { return Q{x, 2}; }
static long seven = 7;
Q q = mk(seven);
long get() { return q.a; }

//--- ptrbox.cpp
struct PtrBox { int *p; };
static int x;
static PtrBox mk(int *q) { return PtrBox{q}; }
PtrBox pb = mk(&x);
int *get() { return pb.p; }

//--- byval.cpp
struct P { int a; int b; };
int ga, gb;
__attribute__((noinline)) static void put(P p) {
  ga = p.a;
  gb = p.b;
}
static int three = 3;
struct C { C() { put(P{three, 4}); } } c;

//--- assign.cpp
struct R4 { int a, b, c, d; };
R4 g4;
static R4 make4() { return R4{1, 2, 3, 4}; }
struct Init { Init() { g4 = make4(); } } init_obj;
int get() { return g4.a; }

//--- arg.cpp
struct R4 { int a, b, c, d; };
R4 g4;
static void set(R4 p) { g4 = p; }
struct Init { Init() { set(R4{1, 2, 3, 4}); } } init_obj;
int get() { return g4.a; }

//--- chain.cpp
struct R4 { int a, b, c, d; };
R4 g4;
static R4 make4() { return R4{1, 2, 3, 4}; }
struct Init { Init() { R4 t = make4(); R4 u = t; g4 = u; } } init_obj;
int get() { return g4.a; }

//--- late.cpp
struct R4 { int a, b, c, d; };
R4 g4;
static R4 make4() { return R4{1, 2, 3, 4}; }
struct Init {
  Init() {
    R4 u{5, 6, 7, 8};
    g4 = u;
    u = make4();
    (void)u;
  }
} init_obj;
int get() { return g4.a; }

//--- assignq.cpp
struct Q { long a, b; };
Q gq;
static Q makeq() { return Q{1, 2}; }
static void setq(Q p) { gq = p; }
struct Init { Init() { gq = makeq(); setq(Q{5, 6}); } } init_obj;
long get() { return gq.a; }

//--- partial.cpp
struct Q { long a, b; };
struct O { Q q; long x; };
O g;
static Q makeq() { return Q{1, 2}; }
struct Init { Init() { O o{makeq(), 5}; g = o; } } init_obj;
long get() { return g.x; }

//--- hfa.cpp
struct F2 { float a, b; };
F2 gf;
static void set(F2 p) { gf = p; }
struct Init { Init() { set(F2{1.0f, 2.0f}); } } init_obj;
float get() { return gf.a; }

//--- hfa2.cpp
struct D3 { double a, b, c; };
struct F1 { float a; };
D3 gd; F1 g1;
static D3 mkd() { return D3{1.0, 2.0, 3.0}; }
static void set1(F1 p) { g1 = p; }
struct Init { Init() { gd = mkd(); set1(F1{7.0f}); } } init_obj;
double get() { return gd.a + g1.a; }
