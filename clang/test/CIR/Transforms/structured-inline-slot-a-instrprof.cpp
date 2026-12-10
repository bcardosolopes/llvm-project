// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++17 -O2 -fclangir \
// RUN:   -fcxx-exceptions -fexceptions -fprofile-instrument=clang \
// RUN:   -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: cir-opt %t.cir -pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a remarks=true})' \
// RUN:   -o %t.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: cir-translate --cir-to-llvmir %t.out.cir -o %t.ll
// RUN: opt -passes=verify -disable-output %t.ll
// RUN: FileCheck --input-file=%t.ll %s --check-prefix=LLVM
//
// A counter of -fprofile-instr-generate is a call that cannot throw: it
// becomes llvm.instrprof.increment, which an invoke may not call. Inlined
// into a try, it stays a call.

int may_throw(int);

static inline int counted(int x) {
  int s = 0;
  for (int i = 0; i < x; ++i)
    if (i & 1)
      s += i;
  return s;
}

int caller(int x) {
  try {
    return counted(x) + may_throw(x);
  } catch (...) {
    return -1;
  }
}

// CIR: cir.call @__cir_instrprof_increment({{.*}}) nothrow

// REMARK: remark: {{.*}}inlined{{.*}}counted

// LLVM-LABEL: define {{.*}}i32 @_Z6calleri(
// LLVM-NOT: invoke void @llvm.instrprof.increment
// LLVM: call void @llvm.instrprof.increment(ptr {{.*}}@__profn_{{.*}}ZL7countedi
// LLVM-NOT: invoke void @llvm.instrprof.increment
// LLVM: invoke {{.*}}i32 @_Z9may_throwi(
// LLVM-NOT: invoke void @llvm.instrprof.increment
// LLVM: {{^}}}
