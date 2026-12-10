// A release compile adds -ftrivial-auto-var-init=zero (with the other
// hardening flags), so each local starts with an auto-init memset of the
// whole alloca. The evaluation reads the zeros that memset writes, as classic
// does, and folds the same constructors to the same values. Without the flag,
// a read of a byte that nothing wrote is undef, and the evaluation keeps the
// constructor where classic commits undef or relies on the zero storage
// (the -PASS rows).
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -ftrivial-auto-var-init=zero -emit-llvm %t/part.cpp -o - | FileCheck %s --check-prefix=PART-AI
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir %t/part.cpp -o %t/part-ai.cir
// RUN: cir-opt %t/part-ai.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/part-ai.sc.cir
// RUN: cir-translate %t/part-ai.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=PART-AI
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/part.cpp -o - | FileCheck %s --check-prefix=PART
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/part.cpp -o %t/part.cir
// RUN: cir-opt %t/part.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/part.sc.cir
// RUN: cir-translate %t/part.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=PART-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -ftrivial-auto-var-init=zero -emit-llvm %t/arr.cpp -o - | FileCheck %s --check-prefix=ARR-AI
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir %t/arr.cpp -o %t/arr-ai.cir
// RUN: cir-opt %t/arr-ai.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/arr-ai.sc.cir
// RUN: cir-translate %t/arr-ai.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARR-AI
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/arr.cpp -o - | FileCheck %s --check-prefix=ARR
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/arr.cpp -o %t/arr.cir
// RUN: cir-opt %t/arr.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/arr.sc.cir
// RUN: cir-translate %t/arr.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARR-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -ftrivial-auto-var-init=zero -emit-llvm %t/tab.cpp -o - | FileCheck %s --check-prefix=TAB-AI
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -ftrivial-auto-var-init=zero -emit-cir %t/tab.cpp -o %t/tab-ai.cir
// RUN: cir-opt %t/tab-ai.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/tab-ai.sc.cir
// RUN: cir-translate %t/tab-ai.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=TAB-AI
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -flto=full \
// RUN:   -emit-llvm %t/tab.cpp -o - | FileCheck %s --check-prefix=TAB
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -fclangir \
// RUN:   -emit-cir %t/tab.cpp -o %t/tab.cir
// RUN: cir-opt %t/tab.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/tab.sc.cir
// RUN: cir-translate %t/tab.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=TAB

// With the auto-init memset, both fold.
// PART-AI: @prt = {{.*}}global %struct.Part { i32 9, [6 x i32] zeroinitializer }
// PART-AI-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARR-AI: @s = {{.*}}global i32 3
// ARR-AI-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// TAB-AI: @tab = {{.*}}global %struct.Tab { [8 x i32] [i32 0, i32 3, i32 6, i32 9, i32 12, i32 15, i32 18, i32 21] }
// TAB-AI-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

// Without it: classic builds the result in the variable's zero storage
// (part) or commits undef (arr); the evaluation reads undef from the local
// and keeps both constructors. The loop writes every element, so both fold.
// PART: @prt = {{.*}}global %struct.Part { i32 9, [6 x i32] zeroinitializer }
// PART-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// PART-PASS: @prt = {{.*}}global %struct.Part zeroinitializer
// PART-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_part.cpp
// ARR: @s = {{.*}}global i32 undef
// ARR-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARR-PASS: @s = {{.*}}global i32 0
// ARR-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_arr.cpp
// TAB: @tab = {{.*}}global %struct.Tab { [8 x i32] [i32 0, i32 3, i32 6, i32 9, i32 12, i32 15, i32 18, i32 21] }
// TAB-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I

//--- part.cpp
struct Part { int a; int b[6]; };
static Part part() { Part p; p.a = 9; return p; }
Part prt = part();

//--- arr.cpp
static int sum() { int a[16]; a[0] = 1; a[1] = 2; return a[0] + a[1] + a[5]; }
int s = sum();

//--- tab.cpp
struct Tab { int v[8]; };
static Tab fill() {
  Tab t;
  for (int i = 0; i < 8; ++i)
    t.v[i] = i * 3;
  return t;
}
Tab tab = fill();
