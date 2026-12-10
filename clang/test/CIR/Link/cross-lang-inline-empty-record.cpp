// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -mllvm -cir-record-layout-facts %t/cxx_tu.cpp -o %t/cxx_tu.cir
// RUN: %clang --target=aarch64-unknown-linux-android -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -mllvm -cir-record-layout-facts %t/c_tu.c -o %t/c_tu.cir
// RUN: cir-link %t/cxx_tu.cir %t/c_tu.cir -o %t/linked.cir
// RUN: cir-opt --cir-inline %t/linked.cir -o %t/inlined.cir
// RUN: FileCheck --input-file=%t/inlined.cir %s --check-prefixes=CIR,CIR-INLINE
// RUN: cir-translate --cir-to-llvmir %t/inlined.cir -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
// RUN: cir-opt --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=all})' %t/linked.cir -o %t/sinlined.cir
// RUN: FileCheck --input-file=%t/sinlined.cir %s --check-prefix=CIR
// RUN: cir-translate --cir-to-llvmir %t/sinlined.cir -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM
// RUN: cir-opt --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a})' %t/linked.cir -o %t/slot_a.cir
// RUN: FileCheck --input-file=%t/slot_a.cir %s --check-prefix=CIR
// RUN: cir-translate --cir-to-llvmir %t/slot_a.cir -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM

// Verifies neither `CIRInliner` nor `StructuredInliner` inlines across
// differing per-function `cir.lang` attributes (`#cir.lang<c>` vs
// `#cir.lang<cxx>`). Moving a C++ indirect call taking an empty record into a
// C caller causes `CallConvLowering` (AArch64.cpp) to drop the empty-record
// argument under C's ABI, shifting `x` from `w1` to `w0`. Same-language
// inlining stays enabled under both inliners.

//--- cxx_tu.cpp
struct Empty {};
extern "C" __attribute__((always_inline)) int
cxx_call_indirect(int (*fn)(Empty, int), int x) {
  Empty e;
  return fn(e, x);
}

extern "C" __attribute__((always_inline)) inline int cxx_inc(int x) {
  return x + 1;
}

int cxx_same_lang_caller(int (*fn)(Empty, int), int x) {
  return cxx_call_indirect(fn, x);
}

int cxx_same_lang_inc(int x) { return cxx_inc(x); }

//--- c_tu.c
struct Empty {};
int cxx_call_indirect(int (*fn)(struct Empty, int), int x);
int cxx_inc(int x);

int c_caller(int (*fn)(struct Empty, int), int x) {
  return cxx_call_indirect(fn, x);
}

int c_caller_inc(int x) { return cxx_inc(x); }

// Same-language inlining stays enabled:
// CIR-INLINE-LABEL: cir.func dso_local @_Z20cxx_same_lang_callerPFi5EmptyiEi
// CIR-INLINE-NOT: cir.call @cxx_call_indirect
// CIR-INLINE: cir.return
// CIR-LABEL: cir.func dso_local @_Z17cxx_same_lang_inci
// CIR-NOT: cir.call @cxx_inc
// CIR: cir.return
//
// Cross-language callers (`cir.lang = #cir.lang<c>`) MUST NOT inline C++
// callees under either `--cir-inline` or `--cir-structured-inline`:
// CIR-LABEL: cir.func dso_local @c_caller(
// CIR: cir.call @cxx_call_indirect
// CIR: cir.return
// CIR-LABEL: cir.func dso_local @c_caller_inc(
// CIR: cir.call @cxx_inc
// CIR: cir.return

// After lowering, `cxx_call_indirect` preserves its C++ empty-record argument
// (`i64`) ahead of `i32`, and `c_caller` calls `@cxx_call_indirect` rather than
// emitting a C-ABI indirect call that drops the empty-record argument.
// LLVM-LABEL: define dso_local i32 @cxx_call_indirect(
// LLVM: call noundef i32 %0(i64 {{.*}}, i32 noundef %1)
// LLVM-LABEL: define dso_local i32 @c_caller(
// LLVM: call i32 @cxx_call_indirect(ptr noundef %0, i32 noundef %1)
