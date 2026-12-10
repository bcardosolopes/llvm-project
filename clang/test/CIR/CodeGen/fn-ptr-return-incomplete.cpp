// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fclangir \
// RUN:   -emit-cir -clangir-disable-passes %s -o - | FileCheck %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -fclangir \
// RUN:   -emit-llvm -mllvm -cir-lower-verify=true %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
// RUN: %clang_cc1 -triple aarch64-linux-android -std=c++17 -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM

// `Printer` points to a function returning `Opt<int>`, which is not yet
// instantiated when `get` is emitted: `get` returns, and calls `load` as
// returning, the placeholder `!cir.func<()>` pointer. The definition of `load`
// comes after `Opt<int>` is complete and returns the full function pointer.
// The call in `get` is rewritten to the definition, and its users get the
// result cast back to the type they were built for (absl's
// GetStatusPayloadPrinter).

template <class T> struct Opt { T v; };
using Printer = Opt<int> (*)(int);
Printer load();

// CIR-LABEL: cir.func {{.*}}@_Z3getv() -> !cir.ptr<!cir.func<()>>
// CIR: %[[R:.*]] = cir.call @_Z4loadv() : () -> !cir.ptr<!cir.func<(!s32i) -> !rec_Opt3Cint3E>>
// CIR-NEXT: %[[C:.*]] = cir.cast bitcast %[[R]] : !cir.ptr<!cir.func<(!s32i) -> !rec_Opt3Cint3E>> -> !cir.ptr<!cir.func<()>>
// CIR-NEXT: cir.store %[[C]], %{{.*}} : !cir.ptr<!cir.func<()>>, !cir.ptr<!cir.ptr<!cir.func<()>>>
// LLVM-LABEL: define {{.*}}ptr @_Z3getv()
// LLVM: %[[R:.*]] = call {{.*}}ptr @_Z4loadv()
// LLVM: ret ptr
Printer get() { return load(); }

Opt<int> dummy(int) { return Opt<int>(); }

// CIR-LABEL: cir.func {{.*}}@_Z4loadv() -> !cir.ptr<!cir.func<(!s32i) -> !rec_Opt3Cint3E>>
Printer load() { return dummy; }
