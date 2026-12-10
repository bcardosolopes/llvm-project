// The order of constructors in `cir-global-opt{static-ctors=true}`. An
// entry that fails stays in the list and runs at load time, before every
// entry after it. So no entry after a failed one is tried in that round,
// and no entry of a later priority is tried at all. LLVM's rule still tries
// the later entries of the failed entry's priority. Clang gives a partially
// ordered inline variable's initializer its own entry, before the unit's
// `_GLOBAL__sub_I_` at the same priority, and that entry always fails on its
// linkonce_odr store.
// -PASS rows are where the evaluation and classic differ, each named.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc1.cpp -o - | FileCheck %s --check-prefix=A64-SC1
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc1.cpp -o %t/sc1.A64.cir
// RUN: cir-opt %t/sc1.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc1.A64.sc.cir
// RUN: cir-translate %t/sc1.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SC1
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/min1.cpp -o - | FileCheck %s --check-prefix=A64-MIN1
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/min1.cpp -o %t/min1.A64.cir
// RUN: cir-opt %t/min1.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/min1.A64.sc.cir
// RUN: cir-translate %t/min1.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-MIN1-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/indep.cpp -o - | FileCheck %s --check-prefix=A64-INDEP
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/indep.cpp -o %t/indep.A64.cir
// RUN: cir-opt %t/indep.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/indep.A64.sc.cir
// RUN: cir-translate %t/indep.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-INDEP-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/unknownok.cpp -o - | FileCheck %s --check-prefix=A64-UNKNOWNOK
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/unknownok.cpp -o %t/unknownok.A64.cir
// RUN: cir-opt %t/unknownok.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/unknownok.A64.sc.cir
// RUN: cir-translate %t/unknownok.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-UNKNOWNOK-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/unknownread.cpp -o - | FileCheck %s --check-prefix=A64-UNKNOWNREAD
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/unknownread.cpp -o %t/unknownread.A64.cir
// RUN: cir-opt %t/unknownread.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/unknownread.A64.sc.cir
// RUN: cir-translate %t/unknownread.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-UNKNOWNREAD-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/selfw.cpp -o - | FileCheck %s --check-prefix=A64-SELFW
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/selfw.cpp -o %t/selfw.A64.cir
// RUN: cir-opt %t/selfw.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/selfw.A64.sc.cir
// RUN: cir-translate %t/selfw.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SELFW-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc2.cpp -o - | FileCheck %s --check-prefix=A64-SC2
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc2.cpp -o %t/sc2.A64.cir
// RUN: cir-opt %t/sc2.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc2.A64.sc.cir
// RUN: cir-translate %t/sc2.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SC2
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc2v.cpp -o - | FileCheck %s --check-prefix=A64-SC2V
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc2v.cpp -o %t/sc2v.A64.cir
// RUN: cir-opt %t/sc2v.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc2v.A64.sc.cir
// RUN: cir-translate %t/sc2v.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SC2V
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/copyp.cpp -o - | FileCheck %s --check-prefix=A64-COPYP
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/copyp.cpp -o %t/copyp.A64.cir
// RUN: cir-opt %t/copyp.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/copyp.A64.sc.cir
// RUN: cir-translate %t/copyp.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-COPYP
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc3.cpp -o - | FileCheck %s --check-prefix=A64-SC3
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc3.cpp -o %t/sc3.A64.cir
// RUN: cir-opt %t/sc3.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc3.A64.sc.cir
// RUN: cir-translate %t/sc3.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SC3-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc3u.cpp -o - | FileCheck %s --check-prefix=A64-SC3U
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc3u.cpp -o %t/sc3u.A64.cir
// RUN: cir-opt %t/sc3u.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc3u.A64.sc.cir
// RUN: cir-translate %t/sc3u.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SC3U
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc4a.cpp -o - | FileCheck %s --check-prefix=A64-SC4A
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc4a.cpp -o %t/sc4a.A64.cir
// RUN: cir-opt %t/sc4a.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc4a.A64.sc.cir
// RUN: cir-translate %t/sc4a.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SC4A
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc4f.cpp -o - | FileCheck %s --check-prefix=A64-SC4F
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc4f.cpp -o %t/sc4f.A64.cir
// RUN: cir-opt %t/sc4f.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc4f.A64.sc.cir
// RUN: cir-translate %t/sc4f.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-SC4F
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/early.cpp -o - | FileCheck %s --check-prefix=A64-EARLY
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/early.cpp -o %t/early.A64.cir
// RUN: cir-opt %t/early.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/early.A64.sc.cir
// RUN: cir-translate %t/early.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-EARLY-PASS
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/round2.cpp -o - | FileCheck %s --check-prefix=A64-ROUND2
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/round2.cpp -o %t/round2.A64.cir
// RUN: cir-opt %t/round2.A64.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/round2.A64.sc.cir
// RUN: cir-translate %t/round2.A64.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=A64-ROUND2-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc1.cpp -o - | FileCheck %s --check-prefix=ARM-SC1
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc1.cpp -o %t/sc1.ARM.cir
// RUN: cir-opt %t/sc1.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc1.ARM.sc.cir
// RUN: cir-translate %t/sc1.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SC1
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/min1.cpp -o - | FileCheck %s --check-prefix=ARM-MIN1
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/min1.cpp -o %t/min1.ARM.cir
// RUN: cir-opt %t/min1.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/min1.ARM.sc.cir
// RUN: cir-translate %t/min1.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-MIN1-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/indep.cpp -o - | FileCheck %s --check-prefix=ARM-INDEP
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/indep.cpp -o %t/indep.ARM.cir
// RUN: cir-opt %t/indep.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/indep.ARM.sc.cir
// RUN: cir-translate %t/indep.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-INDEP-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/unknownok.cpp -o - | FileCheck %s --check-prefix=ARM-UNKNOWNOK
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/unknownok.cpp -o %t/unknownok.ARM.cir
// RUN: cir-opt %t/unknownok.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/unknownok.ARM.sc.cir
// RUN: cir-translate %t/unknownok.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-UNKNOWNOK-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/unknownread.cpp -o - | FileCheck %s --check-prefix=ARM-UNKNOWNREAD
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/unknownread.cpp -o %t/unknownread.ARM.cir
// RUN: cir-opt %t/unknownread.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/unknownread.ARM.sc.cir
// RUN: cir-translate %t/unknownread.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-UNKNOWNREAD-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/selfw.cpp -o - | FileCheck %s --check-prefix=ARM-SELFW
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/selfw.cpp -o %t/selfw.ARM.cir
// RUN: cir-opt %t/selfw.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/selfw.ARM.sc.cir
// RUN: cir-translate %t/selfw.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SELFW-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc2.cpp -o - | FileCheck %s --check-prefix=ARM-SC2
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc2.cpp -o %t/sc2.ARM.cir
// RUN: cir-opt %t/sc2.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc2.ARM.sc.cir
// RUN: cir-translate %t/sc2.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SC2
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc2v.cpp -o - | FileCheck %s --check-prefix=ARM-SC2V
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc2v.cpp -o %t/sc2v.ARM.cir
// RUN: cir-opt %t/sc2v.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc2v.ARM.sc.cir
// RUN: cir-translate %t/sc2v.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SC2V
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/copyp.cpp -o - | FileCheck %s --check-prefix=ARM-COPYP
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/copyp.cpp -o %t/copyp.ARM.cir
// RUN: cir-opt %t/copyp.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/copyp.ARM.sc.cir
// RUN: cir-translate %t/copyp.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-COPYP
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc3.cpp -o - | FileCheck %s --check-prefix=ARM-SC3
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc3.cpp -o %t/sc3.ARM.cir
// RUN: cir-opt %t/sc3.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc3.ARM.sc.cir
// RUN: cir-translate %t/sc3.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SC3-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc3u.cpp -o - | FileCheck %s --check-prefix=ARM-SC3U
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc3u.cpp -o %t/sc3u.ARM.cir
// RUN: cir-opt %t/sc3u.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc3u.ARM.sc.cir
// RUN: cir-translate %t/sc3u.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SC3U
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc4a.cpp -o - | FileCheck %s --check-prefix=ARM-SC4A
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc4a.cpp -o %t/sc4a.ARM.cir
// RUN: cir-opt %t/sc4a.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc4a.ARM.sc.cir
// RUN: cir-translate %t/sc4a.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SC4A
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/sc4f.cpp -o - | FileCheck %s --check-prefix=ARM-SC4F
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/sc4f.cpp -o %t/sc4f.ARM.cir
// RUN: cir-opt %t/sc4f.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/sc4f.ARM.sc.cir
// RUN: cir-translate %t/sc4f.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-SC4F
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/early.cpp -o - | FileCheck %s --check-prefix=ARM-EARLY
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/early.cpp -o %t/early.ARM.cir
// RUN: cir-opt %t/early.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/early.ARM.sc.cir
// RUN: cir-translate %t/early.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-EARLY-PASS
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -flto=full -emit-llvm %t/round2.cpp -o - | FileCheck %s --check-prefix=ARM-ROUND2
// RUN: %clang_cc1 -triple armv7-unknown-linux-androideabi -std=c++17 -O2 -ftrivial-auto-var-init=zero -stack-protector 1 -fstack-clash-protection \
// RUN:   -fclangir -emit-cir %t/round2.cpp -o %t/round2.ARM.cir
// RUN: cir-opt %t/round2.ARM.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-global-opt{rules=none static-ctors=true})' -o %t/round2.ARM.sc.cir
// RUN: cir-translate %t/round2.ARM.sc.cir --cir-to-llvmir -o - | FileCheck %s --check-prefix=ARM-ROUND2-PASS

// iv's entry fails on its linkonce_odr store, and g, ordered after iv
// ([basic.start.dynamic]p3.1), reads iv (SC-1). With the release flags,
// classic gives up on gs's union copy and keeps the unit.
// A64-SC1: @g = {{.*}}global i32 0,
// A64-SC1: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc1.cpp

// The same without gs: classic folds g with iv still zero, which is
// LLVM's rule.
// A64-MIN1: @g = {{.*}}global i32 1,
// A64-MIN1-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-MIN1-PASS: @g = {{.*}}global i32 0,
// A64-MIN1-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_min1.cpp

// h's initializer touches nothing that iv's failed entry touches; classic
// folds it, the evaluation tries no entry after the failed one.
// A64-INDEP: @h = {{.*}}global i32 42
// A64-INDEP-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-INDEP-PASS: @h = {{.*}}global i32 0
// A64-INDEP-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_indep.cpp

// jv's entry calls code the module does not hold; classic folds b2, c2
// and r2 after it.
// A64-UNKNOWNOK-DAG: @b2 = {{.*}}global i32 8
// A64-UNKNOWNOK-DAG: @c2 = {{.*}}global i32 9
// A64-UNKNOWNOK-DAG: @r2 = {{.*}}global i32 6
// A64-UNKNOWNOK-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-UNKNOWNOK-PASS-DAG: @b2 = {{.*}}global i32 0
// A64-UNKNOWNOK-PASS-DAG: @c2 = {{.*}}global i32 0
// A64-UNKNOWNOK-PASS-DAG: @r2 = {{.*}}global i32 0
// A64-UNKNOWNOK-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_unknownok.cpp

// base is external, so ext_init may write it before r's initializer reads
// it: classic folds r.
// A64-UNKNOWNREAD: @r = {{.*}}global i32 6
// A64-UNKNOWNREAD-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-UNKNOWNREAD-PASS: @r = {{.*}}global i32 0
// A64-UNKNOWNREAD-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_unknownread.cpp

// iv's failed entry writes g, and g's initializer reads g. The program
// gives 8; classic folds g = 1.
// A64-SELFW: @g = {{.*}}global i32 1,
// A64-SELFW-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-SELFW-PASS: @g = {{.*}}global i32 0,
// A64-SELFW-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_selfw.cpp

// iv's failed entry calls through fp into code that writes the local s,
// which g reads (SC-2). Classic gives up on gs and keeps the unit.
// A64-SC2: @g = {{.*}}global i32 0,
// A64-SC2: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc2.cpp

// The same through a vtable.
// A64-SC2V: @g = {{.*}}global i32 0,
// A64-SC2V: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc2v.cpp

// iv's failed entry writes x through an address that it copied from gs
// into a local; g reads x. Classic gives up on gs2 and keeps the unit.
// A64-COPYP: @g = {{.*}}global i32 0,
// A64-COPYP: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_copyp.cpp

// iv's failed entry calls helper, which writes the local s, and ext
// (SC-3). The program gives 42; classic folds g = 1.
// A64-SC3: @g = {{.*}}global i32 1,
// A64-SC3-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-SC3-PASS: @g = {{.*}}global i32 0,
// A64-SC3-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc3.cpp

// The same with gs, which stops classic.
// A64-SC3U: @g = {{.*}}global i32 0,
// A64-SC3U: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc3u.cpp

// iv's failed entry writes g0 through the alias a0, and g reads g0
// (SC-4). Classic gives up on gs and keeps the unit.
// A64-SC4A: @g = {{.*}}global i32 0,
// A64-SC4A: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc4a.cpp

// iv's failed entry calls bump through the alias abump; bump writes the
// local s, which g reads (SC-4). Classic gives up on gs and keeps the unit.
// A64-SC4F: @g = {{.*}}global i32 0,
// A64-SC4F: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc4f.cpp

// early's entry has priority 101 and comes before iv's failed entry, so
// it folds. Classic also folds g, after the failed entry.
// A64-EARLY-DAG: @early = {{.*}}global %struct.W { i32 42 }
// A64-EARLY-DAG: @g = {{.*}}global i32 4
// A64-EARLY-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// A64-EARLY-PASS-DAG: @early = {{.*}}global {{.*}}{ i32 42 }
// A64-EARLY-PASS-DAG: @g = {{.*}}global i32 0
// A64-EARLY-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_early.cpp

// e's entry, priority 101, fails in the first round on registering E's
// empty destructor; that registration goes, and e folds in the next round.
// Like classic, the evaluation then tries no entry of a later priority.
// A64-ROUND2-DAG: @e = {{.*}}global %struct.E { i32 6 }
// A64-ROUND2-DAG: @g = {{.*}}global i32 0
// A64-ROUND2: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_round2.cpp
// A64-ROUND2-PASS-DAG: @e = {{.*}}global {{.*}}{ i32 6 }
// A64-ROUND2-PASS-DAG: @g = {{.*}}global i32 0
// A64-ROUND2-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_round2.cpp

// iv's entry fails on its linkonce_odr store, and g, ordered after iv
// ([basic.start.dynamic]p3.1), reads iv (SC-1). With the release flags,
// classic gives up on gs's union copy and keeps the unit.
// ARM-SC1: @g = {{.*}}global i32 0,
// ARM-SC1: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc1.cpp

// The same without gs: classic folds g with iv still zero, which is
// LLVM's rule.
// ARM-MIN1: @g = {{.*}}global i32 1,
// ARM-MIN1-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-MIN1-PASS: @g = {{.*}}global i32 0,
// ARM-MIN1-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_min1.cpp

// h's initializer touches nothing that iv's failed entry touches; classic
// folds it, the evaluation tries no entry after the failed one.
// ARM-INDEP: @h = {{.*}}global i32 42
// ARM-INDEP-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-INDEP-PASS: @h = {{.*}}global i32 0
// ARM-INDEP-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_indep.cpp

// jv's entry calls code the module does not hold; classic folds b2, c2
// and r2 after it.
// ARM-UNKNOWNOK-DAG: @b2 = {{.*}}global i32 8
// ARM-UNKNOWNOK-DAG: @c2 = {{.*}}global i32 9
// ARM-UNKNOWNOK-DAG: @r2 = {{.*}}global i32 6
// ARM-UNKNOWNOK-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-UNKNOWNOK-PASS-DAG: @b2 = {{.*}}global i32 0
// ARM-UNKNOWNOK-PASS-DAG: @c2 = {{.*}}global i32 0
// ARM-UNKNOWNOK-PASS-DAG: @r2 = {{.*}}global i32 0
// ARM-UNKNOWNOK-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_unknownok.cpp

// base is external, so ext_init may write it before r's initializer reads
// it: classic folds r.
// ARM-UNKNOWNREAD: @r = {{.*}}global i32 6
// ARM-UNKNOWNREAD-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-UNKNOWNREAD-PASS: @r = {{.*}}global i32 0
// ARM-UNKNOWNREAD-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_unknownread.cpp

// iv's failed entry writes g, and g's initializer reads g. The program
// gives 8; classic folds g = 1.
// ARM-SELFW: @g = {{.*}}global i32 1,
// ARM-SELFW-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-SELFW-PASS: @g = {{.*}}global i32 0,
// ARM-SELFW-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_selfw.cpp

// iv's failed entry calls through fp into code that writes the local s,
// which g reads (SC-2). Classic gives up on gs and keeps the unit.
// ARM-SC2: @g = {{.*}}global i32 0,
// ARM-SC2: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc2.cpp

// The same through a vtable.
// ARM-SC2V: @g = {{.*}}global i32 0,
// ARM-SC2V: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc2v.cpp

// iv's failed entry writes x through an address that it copied from gs
// into a local; g reads x. Classic gives up on gs2 and keeps the unit.
// ARM-COPYP: @g = {{.*}}global i32 0,
// ARM-COPYP: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_copyp.cpp

// iv's failed entry calls helper, which writes the local s, and ext
// (SC-3). The program gives 42; classic folds g = 1.
// ARM-SC3: @g = {{.*}}global i32 1,
// ARM-SC3-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-SC3-PASS: @g = {{.*}}global i32 0,
// ARM-SC3-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc3.cpp

// The same with gs, which stops classic.
// ARM-SC3U: @g = {{.*}}global i32 0,
// ARM-SC3U: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc3u.cpp

// iv's failed entry writes g0 through the alias a0, and g reads g0
// (SC-4). Classic gives up on gs and keeps the unit.
// ARM-SC4A: @g = {{.*}}global i32 0,
// ARM-SC4A: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc4a.cpp

// iv's failed entry calls bump through the alias abump; bump writes the
// local s, which g reads (SC-4). Classic gives up on gs and keeps the unit.
// ARM-SC4F: @g = {{.*}}global i32 0,
// ARM-SC4F: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_sc4f.cpp

// early's entry has priority 101 and comes before iv's failed entry, so
// it folds. Classic also folds g, after the failed entry.
// ARM-EARLY-DAG: @early = {{.*}}global %struct.W { i32 42 }
// ARM-EARLY-DAG: @g = {{.*}}global i32 4
// ARM-EARLY-NOT: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I
// ARM-EARLY-PASS-DAG: @early = {{.*}}global {{.*}}{ i32 42 }
// ARM-EARLY-PASS-DAG: @g = {{.*}}global i32 0
// ARM-EARLY-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_early.cpp

// e's entry, priority 101, fails in the first round on registering E's
// empty destructor; that registration goes, and e folds in the next round.
// Like classic, the evaluation then tries no entry of a later priority.
// ARM-ROUND2-DAG: @e = {{.*}}global %struct.E { i32 6 }
// ARM-ROUND2-DAG: @g = {{.*}}global i32 0
// ARM-ROUND2: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_round2.cpp
// ARM-ROUND2-PASS-DAG: @e = {{.*}}global {{.*}}{ i32 6 }
// ARM-ROUND2-PASS-DAG: @g = {{.*}}global i32 0
// ARM-ROUND2-PASS: @llvm.global_ctors = {{.*}}@_GLOBAL__sub_I_round2.cpp

//--- sc1.cpp
inline unsigned iv_init(unsigned k) { unsigned s = k; for (unsigned i = 0; i < 4u; ++i) s = s * 31u + i; return s; }
inline unsigned iv = iv_init(5u);
unsigned g = iv ^ 1u;
union U { int i; long long l; };
struct US { int tag; U u; };
static US mk() { US a; a.tag = 7; a.u.l = 9; US b = a; return b; }
US gs = mk();


//--- min1.cpp
inline unsigned iv_init(unsigned k) { unsigned s = k; for (unsigned i = 0; i < 4u; ++i) s = s * 31u + i; return s; }
inline unsigned iv = iv_init(5u);
unsigned g = iv ^ 1u;


//--- indep.cpp
inline unsigned iv_init(unsigned k) { unsigned s = k; for (unsigned i = 0; i < 4u; ++i) s = s * 31u + i; return s; }
inline unsigned iv = iv_init(5u);
static unsigned twice(unsigned x) { return x * 2u; }
unsigned h = twice(21u);


//--- unknownok.cpp
unsigned ext_init(unsigned);
inline unsigned jv = ext_init(1u);
static unsigned twice(unsigned x) { return x * 2u; }
static unsigned lbase = 5u;
unsigned b2 = twice(4u);
unsigned c2 = b2 + 1u;
unsigned r2 = lbase + 1u;


//--- unknownread.cpp
unsigned ext_init(unsigned);
inline unsigned jv = ext_init(1u);
unsigned base = 5u;
unsigned r = base + 1u;


//--- selfw.cpp
extern int g;
inline int iv = (g = 7, 1);
int g = g + 1;


//--- sc2.cpp
static int s = 1;
static void bump() { s = 42; }
void (*fp)() = bump;
inline int iv = (fp(), 3);
int g = s;
union U { int i; long long l; };
struct US { int tag; U u; };
static US mk() { US a; a.tag = 7; a.u.l = 9; US b = a; return b; }
US gs = mk();


//--- sc2v.cpp
static int s = 1;
struct B { virtual void f(); };
struct D : B { void f() override { s = 42; } };
D d;
B *pb = &d;
inline int iv = (pb->f(), 3);
int g = s;
union U { int i; long long l; };
struct US { int tag; U u; };
static US mk() { US a; a.tag = 7; a.u.l = 9; US b = a; return b; }
US gs = mk();


//--- copyp.cpp
struct S { int *p; };
static int x;
S gs = {&x};
inline int iv = (S{gs}.p[0] = 42, 0);
int g = x + 1;
union U { int i; long long l; };
struct US { int tag; U u; };
static US mk() { US a; a.tag = 7; a.u.l = 9; US b = a; return b; }
US gs2 = mk();


//--- sc3.cpp
int ext();
static int s = 1;
static void helper() { s = 42; }
inline int iv = (helper(), ext(), 3);
int g = s;


//--- sc3u.cpp
int ext();
static int s = 1;
static void helper() { s = 42; }
inline int iv = (helper(), ext(), 3);
int g = s;
union U { int i; long long l; };
struct US { int tag; U u; };
static US mk() { US a; a.tag = 7; a.u.l = 9; US b = a; return b; }
US gs = mk();


//--- sc4a.cpp
static int g0 = 1;
extern int a0 __attribute__((alias("_ZL2g0")));
inline int iv = (a0 = 42, 3);
int g = g0;
union U { int i; long long l; };
struct US { int tag; U u; };
static US mk() { US a; a.tag = 7; a.u.l = 9; US b = a; return b; }
US gs = mk();

//--- sc4f.cpp
static int s = 1;
static void bump() { s = 42; }
extern "C" void abump() __attribute__((alias("_ZL4bumpv")));
inline int iv = (abump(), 3);
int g = s;
union U { int i; long long l; };
struct US { int tag; U u; };
static US mk() { US a; a.tag = 7; a.u.l = 9; US b = a; return b; }
US gs = mk();

//--- early.cpp
static int twice(int x) { return x * 2; }
struct W { int v; W() : v(twice(21)) {} };
W early __attribute__((init_priority(101)));
inline int iv = (early.v = 5, 3);
int g = twice(2);

//--- round2.cpp
static int twice(int x) { return x * 2; }
struct E { int v; E() : v(twice(3)) {} ~E() {} };
E e __attribute__((init_priority(101)));
int g = twice(4);
