// With -cir-ast-free-lowering-prepare, LoweringPrepare runs without the
// ASTContext and reads the target and the language from module attributes.
// The output must be the same as with the ASTContext.

// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -complex-range=promoted -emit-cir %s -o %t.a64.cir
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -complex-range=promoted -emit-cir -mllvm -cir-ast-free-lowering-prepare %s -o %t.a64.free.cir
// RUN: diff %t.a64.cir %t.a64.free.cir
// RUN: FileCheck --input-file=%t.a64.cir %s --check-prefixes=CIR,ELF,LP64,PROMOTE
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -complex-range=promoted -emit-llvm %s -o %t.a64.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -complex-range=promoted -emit-llvm -mllvm -cir-ast-free-lowering-prepare %s -o %t.a64.free.ll
// RUN: diff %t.a64.ll %t.a64.free.ll

// RUN: %clang_cc1 -triple armv7-linux-androideabi29 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-cir %s -o %t.arm.cir
// RUN: %clang_cc1 -triple armv7-linux-androideabi29 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-cir -mllvm -cir-ast-free-lowering-prepare %s -o %t.arm.free.cir
// RUN: diff %t.arm.cir %t.arm.free.cir
// RUN: FileCheck --input-file=%t.arm.cir %s --check-prefixes=CIR,ELF,ILP32,REDUCE
// RUN: %clang_cc1 -triple armv7-linux-androideabi29 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-llvm %s -o %t.arm.ll
// RUN: %clang_cc1 -triple armv7-linux-androideabi29 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-llvm -mllvm -cir-ast-free-lowering-prepare %s -o %t.arm.free.ll
// RUN: diff %t.arm.ll %t.arm.free.ll

// RUN: %clang_cc1 -triple arm64-apple-ios15 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-cir %s -o %t.ios.cir
// RUN: %clang_cc1 -triple arm64-apple-ios15 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-cir -mllvm -cir-ast-free-lowering-prepare %s -o %t.ios.free.cir
// RUN: diff %t.ios.cir %t.ios.free.cir
// RUN: FileCheck --input-file=%t.ios.cir %s --check-prefixes=CIR,DARWIN,LP64,REDUCE
// RUN: %clang_cc1 -triple arm64-apple-ios15 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-llvm %s -o %t.ios.ll
// RUN: %clang_cc1 -triple arm64-apple-ios15 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-llvm -mllvm -cir-ast-free-lowering-prepare %s -o %t.ios.free.ll
// RUN: diff %t.ios.ll %t.ios.free.ll

// A long double format chosen by a flag comes from cir.long_double_size.
// RUN: %clang_cc1 -triple x86_64-linux-gnu -mlong-double-64 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-cir %s -o %t.ld64.cir
// RUN: %clang_cc1 -triple x86_64-linux-gnu -mlong-double-64 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-cir -mllvm -cir-ast-free-lowering-prepare %s -o %t.ld64.free.cir
// RUN: diff %t.ld64.cir %t.ld64.free.cir
// RUN: FileCheck --input-file=%t.ld64.cir %s --check-prefixes=REDUCE
// RUN: %clang_cc1 -triple x86_64-linux-gnu -mlong-double-128 -std=c++20 -fclangir -complex-range=promoted -emit-cir %s -o %t.ld128.cir
// RUN: %clang_cc1 -triple x86_64-linux-gnu -mlong-double-128 -std=c++20 -fclangir -complex-range=promoted -emit-cir -mllvm -cir-ast-free-lowering-prepare %s -o %t.ld128.free.cir
// RUN: diff %t.ld128.cir %t.ld128.free.cir
// RUN: FileCheck --input-file=%t.ld128.cir %s --check-prefixes=PROMOTE

// The module attributes give every fact for these targets, so no facts
// attribute is written. A Darwin SDK version is a target option that no other attribute
// carries, so it is written.
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=NO-FACTS
// RUN: %clang_cc1 -triple armv7-linux-androideabi29 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=NO-FACTS
// RUN: %clang_cc1 -triple i686-linux-android29 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=NO-FACTS
// RUN: %clang_cc1 -triple x86_64-linux-android29 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=NO-FACTS
// RUN: %clang_cc1 -triple x86_64-linux-gnu -mlong-double-64 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=NO-FACTS
// RUN: %clang_cc1 -triple x86_64-linux-gnu -mlong-double-128 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=NO-FACTS
// RUN: %clang_cc1 -triple arm64-apple-ios15 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=NO-FACTS
// RUN: %clang_cc1 -triple arm64-apple-macosx14.0.0 -target-sdk-version=14.2 -std=c++20 -fclangir -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2>&1 | FileCheck %s --check-prefix=SDK
// NO-FACTS: IR Dump Before LoweringPrepare
// NO-FACTS-NOT: cir.lowering_prepare_facts
// SDK: cir.lowering_prepare_facts = {sdk_version = "14.2"}

// cir-opt has no AST. It runs LoweringPrepare on the module as the compiler
// hands it to the pass, and gets the same lowering.
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++20 -fclangir -complex-range=promoted -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2> %t.a64.before.cir
// RUN: cir-opt %t.a64.before.cir -cir-lowering-prepare --verify-each=false --mlir-print-assume-verified -o %t.a64.opt.cir
// RUN: FileCheck --input-file=%t.a64.opt.cir %s --check-prefixes=CIR,ELF,LP64,PROMOTE
// RUN: %clang_cc1 -triple armv7-linux-androideabi29 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2> %t.arm.before.cir
// RUN: cir-opt %t.arm.before.cir -cir-lowering-prepare --verify-each=false --mlir-print-assume-verified -o %t.arm.opt.cir
// RUN: FileCheck --input-file=%t.arm.opt.cir %s --check-prefixes=CIR,ELF,ILP32,REDUCE
// RUN: %clang_cc1 -triple arm64-apple-ios15 -std=c++20 -fclangir -complex-range=promoted -Wno-higher-precision-for-complex-division -emit-cir -mllvm -cir-ast-free-lowering-prepare -mmlir --mlir-print-ir-before=cir-lowering-prepare %s -o /dev/null 2> %t.ios.before.cir
// RUN: cir-opt %t.ios.before.cir -cir-lowering-prepare --verify-each=false --mlir-print-assume-verified -o %t.ios.opt.cir
// RUN: FileCheck --input-file=%t.ios.opt.cir %s --check-prefixes=CIR,DARWIN,LP64,REDUCE

struct S { S(); ~S(); int x; };

// A global with a constructor and a destructor: an initializer in the static
// initialization section that registers the destructor with __cxa_atexit.
S g;

// CIR-DAG: cir.func private @__cxa_atexit(
// ELF-DAG: cir.func private @__cxa_thread_atexit(
// DARWIN-DAG: cir.func private @_tlv_atexit(
// ELF: cir.func {{.*}}@__cxx_global_var_init() section(".text.startup")
// DARWIN: cir.func {{.*}}@__cxx_global_var_init() section("__TEXT,__StaticInit,regular,pure_instructions")
// CIR: cir.call @__cxa_atexit(

// A thread_local: the TLS destructor goes through __cxa_thread_atexit, or
// _tlv_atexit on Darwin.
thread_local S tls;

// ELF: cir.func {{.*}}@__cxx_global_var_init.1() section(".text.startup")
// DARWIN: cir.func {{.*}}@__cxx_global_var_init.1() section("__TEXT,__StaticInit,regular,pure_instructions")
// ELF: cir.call @__cxa_thread_atexit(
// DARWIN: cir.call @_tlv_atexit(

// dynamic_cast to void* loads the offset to the top from the vtable as a
// ptrdiff_t, aligned as a pointer.
struct B { virtual ~B(); };
void *toVoid(B *b) { return dynamic_cast<void *>(b); }

// CIR: cir.func {{.*}}@_Z6toVoidP1B(
// CIR: cir.vtable.get_vptr
// LP64: cir.load align(8) %{{.*}} : !cir.ptr<!s64i>, !s64i
// ILP32: cir.load align(4) %{{.*}} : !cir.ptr<!s32i>, !s32i

// An array constructor and destructor loop count elements in the width of the
// signed size type.
void arrays() { S local[4]; }

// CIR: cir.func {{.*}}@_Z6arraysv()
// LP64: cir.const #cir.int<4> : !u64i
// ILP32: cir.const #cir.int<4> : !u32i

// CIRGen promotes float to double. LoweringPrepare then divides in long
// double when the long double format holds the squares of doubles, and uses
// range reduction otherwise.
_Complex float cdivf(_Complex float a, _Complex float b) { return a / b; }

// CIR: cir.func {{.*}}@_Z5cdivfCfS_(
// PROMOTE: cir.cast floating %{{.*}} : !cir.double -> !cir.long_double<!cir.f128>
// REDUCE-NOT: !cir.long_double
// REDUCE: cir.fabs %{{.*}} : !cir.double

// ELF: cir.func {{.*}}@_GLOBAL__sub_I_lowering_prepare_ast_free.cpp() section(".text.startup")
// DARWIN: cir.func {{.*}}@_GLOBAL__sub_I_lowering_prepare_ast_free.cpp() section("__TEXT,__StaticInit,regular,pure_instructions")
