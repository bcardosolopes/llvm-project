// Shape class C, loops. llvm::Evaluator runs no block twice, so classic
// folds a loop only after its pipeline unrolled it or made it a memset. The
// evaluation runs structured loops to completion, within a budget of loop
// iterations (static-ctors-loop-budget, 4096) and of operations
// (static-ctors-op-budget, 1000000) per constructor. A fold that ran a loop
// must write only the variable whose initializer ran ([basic.start.static]p3)
// and may make at most static-ctors-loop-nonzero-bytes bytes non-zero (no
// limit by default; a size-first app may set one).
// -PASS rows are where the evaluation and classic differ, each named.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop4self.cpp -o - | FileCheck %s --check-prefix=A64-LOOP4SELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop4self.cpp -o %t/loop4self.A64.cir
// RUN: cir-opt %t/loop4self.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop4self.A64.sc.cir
// RUN: cir-translate %t/loop4self.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOP4SELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop200self.cpp -o - | FileCheck %s --check-prefix=A64-LOOP200SELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop200self.cpp -o %t/loop200self.A64.cir
// RUN: cir-opt %t/loop200self.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop200self.A64.sc.cir
// RUN: cir-translate %t/loop200self.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOP200SELF-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop1000self.cpp -o - | FileCheck %s --check-prefix=A64-LOOP1000SELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop1000self.cpp -o %t/loop1000self.A64.cir
// RUN: cir-opt %t/loop1000self.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop1000self.A64.sc.cir
// RUN: cir-translate %t/loop1000self.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOP1000SELF-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop1000self.cpp -o %t/loop1000self.A64-cap.cir
// RUN: cir-opt %t/loop1000self.A64-cap.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true static-ctors-loop-nonzero-bytes=1024})' -o %t/loop1000self.A64-cap.sc.cir
// RUN: cir-translate %t/loop1000self.A64-cap.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOP1000SELF-CAP
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/zero1000self.cpp -o - | FileCheck %s --check-prefix=A64-ZERO1000SELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/zero1000self.cpp -o %t/zero1000self.A64.cir
// RUN: cir-opt %t/zero1000self.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/zero1000self.A64.sc.cir
// RUN: cir-translate %t/zero1000self.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-ZERO1000SELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop5000.cpp -o - | FileCheck %s --check-prefix=A64-LOOP5000
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop5000.cpp -o %t/loop5000.A64.cir
// RUN: cir-opt %t/loop5000.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop5000.A64.sc.cir
// RUN: cir-translate %t/loop5000.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOP5000
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loopfail.cpp -o - | FileCheck %s --check-prefix=A64-LOOPFAIL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loopfail.cpp -o %t/loopfail.A64.cir
// RUN: cir-opt %t/loopfail.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loopfail.A64.sc.cir
// RUN: cir-translate %t/loopfail.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOPFAIL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop4.cpp -o - | FileCheck %s --check-prefix=A64-LOOP4
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop4.cpp -o %t/loop4.A64.cir
// RUN: cir-opt %t/loop4.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop4.A64.sc.cir
// RUN: cir-translate %t/loop4.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOP4-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loopmix.cpp -o - | FileCheck %s --check-prefix=A64-LOOPMIX
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loopmix.cpp -o %t/loopmix.A64.cir
// RUN: cir-opt %t/loopmix.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loopmix.A64.sc.cir
// RUN: cir-translate %t/loopmix.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOPMIX-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/deepself.cpp -o - | FileCheck %s --check-prefix=A64-DEEPSELF
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/deepself.cpp -o %t/deepself.A64.cir
// RUN: cir-opt %t/deepself.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/deepself.A64.sc.cir
// RUN: cir-translate %t/deepself.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-DEEPSELF-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/deepself.cpp -o %t/deepself.A64-big.cir
// RUN: cir-opt %t/deepself.A64-big.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true static-ctors-op-budget=100000000})' -o %t/deepself.A64-big.sc.cir
// RUN: cir-translate %t/deepself.A64-big.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-DEEPSELF-BIG
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop4self.cpp -o %t/loop4self.A64-small.cir
// RUN: cir-opt %t/loop4self.A64-small.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true static-ctors-loop-budget=2})' -o %t/loop4self.A64-small.sc.cir
// RUN: cir-translate %t/loop4self.A64-small.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-LOOP4SELF-SMALL
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop4self.cpp -o - | FileCheck %s --check-prefix=ARM-LOOP4SELF
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop4self.cpp -o %t/loop4self.ARM.cir
// RUN: cir-opt %t/loop4self.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop4self.ARM.sc.cir
// RUN: cir-translate %t/loop4self.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOP4SELF
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop200self.cpp -o - | FileCheck %s --check-prefix=ARM-LOOP200SELF
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop200self.cpp -o %t/loop200self.ARM.cir
// RUN: cir-opt %t/loop200self.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop200self.ARM.sc.cir
// RUN: cir-translate %t/loop200self.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOP200SELF-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop1000self.cpp -o - | FileCheck %s --check-prefix=ARM-LOOP1000SELF
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop1000self.cpp -o %t/loop1000self.ARM.cir
// RUN: cir-opt %t/loop1000self.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop1000self.ARM.sc.cir
// RUN: cir-translate %t/loop1000self.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOP1000SELF-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop1000self.cpp -o %t/loop1000self.ARM-cap.cir
// RUN: cir-opt %t/loop1000self.ARM-cap.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true static-ctors-loop-nonzero-bytes=1024})' -o %t/loop1000self.ARM-cap.sc.cir
// RUN: cir-translate %t/loop1000self.ARM-cap.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOP1000SELF-CAP
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/zero1000self.cpp -o - | FileCheck %s --check-prefix=ARM-ZERO1000SELF
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/zero1000self.cpp -o %t/zero1000self.ARM.cir
// RUN: cir-opt %t/zero1000self.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/zero1000self.ARM.sc.cir
// RUN: cir-translate %t/zero1000self.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-ZERO1000SELF
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop5000.cpp -o - | FileCheck %s --check-prefix=ARM-LOOP5000
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop5000.cpp -o %t/loop5000.ARM.cir
// RUN: cir-opt %t/loop5000.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop5000.ARM.sc.cir
// RUN: cir-translate %t/loop5000.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOP5000
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loopfail.cpp -o - | FileCheck %s --check-prefix=ARM-LOOPFAIL
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loopfail.cpp -o %t/loopfail.ARM.cir
// RUN: cir-opt %t/loopfail.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loopfail.ARM.sc.cir
// RUN: cir-translate %t/loopfail.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOPFAIL
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loop4.cpp -o - | FileCheck %s --check-prefix=ARM-LOOP4
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop4.cpp -o %t/loop4.ARM.cir
// RUN: cir-opt %t/loop4.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loop4.ARM.sc.cir
// RUN: cir-translate %t/loop4.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOP4-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/loopmix.cpp -o - | FileCheck %s --check-prefix=ARM-LOOPMIX
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loopmix.cpp -o %t/loopmix.ARM.cir
// RUN: cir-opt %t/loopmix.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/loopmix.ARM.sc.cir
// RUN: cir-translate %t/loopmix.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOPMIX-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/deepself.cpp -o - | FileCheck %s --check-prefix=ARM-DEEPSELF
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/deepself.cpp -o %t/deepself.ARM.cir
// RUN: cir-opt %t/deepself.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/deepself.ARM.sc.cir
// RUN: cir-translate %t/deepself.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-DEEPSELF-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/deepself.cpp -o %t/deepself.ARM-big.cir
// RUN: cir-opt %t/deepself.ARM-big.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true static-ctors-op-budget=100000000})' -o %t/deepself.ARM-big.sc.cir
// RUN: cir-translate %t/deepself.ARM-big.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-DEEPSELF-BIG
// RUN: %clang_cc1 -triple armv7-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/loop4self.cpp -o %t/loop4self.ARM-small.cir
// RUN: cir-opt %t/loop4self.ARM-small.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true static-ctors-loop-budget=2})' -o %t/loop4self.ARM-small.sc.cir
// RUN: cir-translate %t/loop4self.ARM-small.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-LOOP4SELF-SMALL

// Four iterations that initialize their own variable: classic unrolls, both fold.
// A64-LOOP4SELF: @once = {{.*}}global %struct.T { [4 x i32] [i32 1, i32 2, i32 3, i32 4] }
// A64-LOOP4SELF-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// Two hundred iterations (800 non-zero bytes): classic keeps the loop and
// the constructor; the evaluation folds (class C extra fold).
// A64-LOOP200SELF: @tab = {{.*}}global %struct.T zeroinitializer
// A64-LOOP200SELF: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop200self.cpp
// A64-LOOP200SELF-PASS: @tab = {{.*}}global %struct.T { [200 x i32] [i32 0, i32 3, i32 6, i32 9,
// A64-LOOP200SELF-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-LOOP200SELF-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A thousand (4000 non-zero bytes): classic keeps; the evaluation folds,
// as the non-zero cap has no default limit.
// A64-LOOP1000SELF: @big = {{.*}}global %struct.T zeroinitializer
// A64-LOOP1000SELF: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop1000self.cpp
// A64-LOOP1000SELF-PASS: @big = {{.*}}global %struct.T { [1000 x i32] [i32 0, i32 3, i32 6, i32 9,
// A64-LOOP1000SELF-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// With the cap set to 1024 bytes (a size-first app), it stays.
// A thousand zero stores: classic makes a memset and folds; so does the
// evaluation (nothing becomes non-zero).
// A64-ZERO1000SELF: @zeros = {{.*}}global %struct.T zeroinitializer
// A64-ZERO1000SELF-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// Five thousand iterations: past the loop budget, both keep.
// A64-LOOP5000: @huge = {{.*}}global [5000 x i32] zeroinitializer
// A64-LOOP5000: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop5000.cpp
// A refusal at the third iteration (an unknown call) commits nothing.
// A64-LOOPFAIL: @arr = {{.*}}global [4 x i32] zeroinitializer
// A64-LOOPFAIL: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loopfail.cpp
// The constructor of `l` writes `once`, another variable: classic folds
// it after unrolling; a fold a loop decided must initialize only its own
// variable, so the evaluation keeps it (a named p3 refusal).
// A64-LOOP4: @once = {{.*}}global [4 x i32] [i32 1, i32 2, i32 3, i32 4]
// A64-LOOP4-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-LOOP4-PASS: @once = {{.*}}global [4 x i32] zeroinitializer
// A64-LOOP4-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop4.cpp
// break in a switch and an inner loop, continue in a while loop, a local
// per iteration, return from inside the loop; `m` writes `a` and `s`, so
// the same p3 refusal applies.
// A64-LOOPMIX-DAG: @a = {{.*}}global [8 x i32] [i32 0, i32 2, i32 4, i32 6, i32 8, i32 0, i32 12, i32 8]
// A64-LOOPMIX-DAG: @s = {{.*}}global i32 6
// A64-LOOPMIX-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-LOOPMIX-PASS-DAG: @a = {{.*}}global [8 x i32] zeroinitializer
// A64-LOOPMIX-PASS-DAG: @s = {{.*}}global i32 0
// A64-LOOPMIX-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loopmix.cpp
// A thousand iterations of a 2047-call tree: classic reduces it to a
// closed form; the evaluation stops at the operation budget (named) and
// folds the same value with a larger budget.
// A64-DEEPSELF: @acc = {{.*}}global i32 516608000
// A64-DEEPSELF-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-DEEPSELF-PASS: @acc = {{.*}}global i32 0
// A64-DEEPSELF-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_deepself.cpp
// The loop budget is an option: two iterations stop four.
// ARM-LOOP4SELF: @once = {{.*}}global %struct.T { [4 x i32] [i32 1, i32 2, i32 3, i32 4] }
// ARM-LOOP4SELF-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LOOP200SELF: @tab = {{.*}}global %struct.T zeroinitializer
// ARM-LOOP200SELF: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop200self.cpp
// ARM-LOOP200SELF-PASS: @tab = {{.*}}global %struct.T { [200 x i32] [i32 0, i32 3, i32 6, i32 9,
// ARM-LOOP200SELF-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LOOP200SELF-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LOOP1000SELF: @big = {{.*}}global %struct.T zeroinitializer
// ARM-LOOP1000SELF: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop1000self.cpp
// ARM-LOOP1000SELF-PASS: @big = {{.*}}global %struct.T { [1000 x i32] [i32 0, i32 3, i32 6, i32 9,
// ARM-LOOP1000SELF-PASS-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-ZERO1000SELF: @zeros = {{.*}}global %struct.T zeroinitializer
// ARM-ZERO1000SELF-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LOOP5000: @huge = {{.*}}global [5000 x i32] zeroinitializer
// ARM-LOOP5000: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop5000.cpp
// ARM-LOOPFAIL: @arr = {{.*}}global [4 x i32] zeroinitializer
// ARM-LOOPFAIL: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loopfail.cpp
// ARM-LOOP4: @once = {{.*}}global [4 x i32] [i32 1, i32 2, i32 3, i32 4]
// ARM-LOOP4-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LOOP4-PASS: @once = {{.*}}global [4 x i32] zeroinitializer
// ARM-LOOP4-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop4.cpp
// ARM-LOOPMIX-DAG: @a = {{.*}}global [8 x i32] [i32 0, i32 2, i32 4, i32 6, i32 8, i32 0, i32 12, i32 8]
// ARM-LOOPMIX-DAG: @s = {{.*}}global i32 6
// ARM-LOOPMIX-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LOOPMIX-PASS-DAG: @a = {{.*}}global [8 x i32] zeroinitializer
// ARM-LOOPMIX-PASS-DAG: @s = {{.*}}global i32 0
// ARM-LOOPMIX-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loopmix.cpp
// ARM-DEEPSELF: @acc = {{.*}}global i32 516608000
// ARM-DEEPSELF-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-DEEPSELF-PASS: @acc = {{.*}}global i32 0
// ARM-DEEPSELF-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_deepself.cpp

// A64-DEEPSELF-BIG: @acc = {{.*}}global i32 516608000
// A64-DEEPSELF-BIG-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-LOOP1000SELF-CAP: @big = {{.*}}global %struct.T zeroinitializer
// A64-LOOP1000SELF-CAP: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop1000self.cpp
// A64-LOOP4SELF-SMALL: @once = {{.*}}global %struct.T zeroinitializer
// A64-LOOP4SELF-SMALL: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop4self.cpp
// ARM-DEEPSELF-BIG: @acc = {{.*}}global i32 516608000
// ARM-DEEPSELF-BIG-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-LOOP1000SELF-CAP: @big = {{.*}}global %struct.T zeroinitializer
// ARM-LOOP1000SELF-CAP: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop1000self.cpp
// ARM-LOOP4SELF-SMALL: @once = {{.*}}global %struct.T zeroinitializer
// ARM-LOOP4SELF-SMALL: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_loop4self.cpp

//--- loop4self.cpp
struct T { int v[4]; T() { for (int i = 0; i < 4; ++i) v[i] = i + 1; } };
T once;
int get(int i) { return once.v[i]; }

//--- loop200self.cpp
struct T { int v[200]; T() { for (int i = 0; i < 200; ++i) v[i] = i * 3; } };
T tab;
int get(int i) { return tab.v[i]; }

//--- loop1000self.cpp
struct T { int v[1000]; T() { for (int i = 0; i < 1000; ++i) v[i] = i * 3; } };
T big;
int get(int i) { return big.v[i]; }

//--- zero1000self.cpp
struct T { int v[1000]; T() { for (int i = 0; i < 1000; ++i) v[i] = 0; } };
T zeros;
int get(int i) { return zeros.v[i]; }

//--- loop5000.cpp
int huge[5000];
struct L { L() { for (int i = 0; i < 5000; ++i) huge[i] = i; } } l;
int get(int i) { return huge[i]; }

//--- loopfail.cpp
extern void ext();
int arr[4];
struct L { L() { for (int i = 0; i < 4; ++i) { arr[i] = i + 1; if (i == 2) ext(); } } } l;
int get(int i) { return arr[i]; }

//--- loop4.cpp
int once[4];
struct L { L() { for (int i = 0; i < 4; ++i) once[i] = i + 1; } } l;
int get(int i) { return once[i]; }

//--- loopmix.cpp
int a[8];
int s;
static int f() {
  for (int i = 0; i < 8; ++i) {
    int t = i * 2;
    switch (i) {
    case 5:
      break;
    default:
      a[i] = t;
    }
    for (int k = 0; k < 3; ++k)
      if (k == 1)
        break;
    if (i == 6)
      return i;
  }
  return -1;
}
struct M {
  M() {
    s = f();
    int j = 0;
    while (j < 4) {
      ++j;
      if (j == 2)
        continue;
      a[7] += j;
    }
  }
} m;
int get(int i) { return a[i] + s; }

//--- deepself.cpp
template <int N> int t(int x) { return t<N - 1>(x) + t<N - 1>(x + 1); }
template <> int t<0>(int x) { return x; }
static int compute() { int a = 0; for (int i = 0; i < 1000; ++i) a += t<10>(i); return a; }
int acc = compute();
int get() { return acc; }
