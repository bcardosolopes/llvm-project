// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-containers %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies StdQueries::synchronizes recognizes `cir.asm` and synchronizing
// `cir.call_llvm_intrinsic` (such as `x86.sse2.mfence`) so:
// 1. `isReadOnlyNoCaptureOperand` rejects callees executing inline asm or a
//    hardware memory fence (preventing ContainerDataFlow from treating the
//    callee as read-only / non-synchronizing).
// 2. Direct `__builtin_ia32_mfence()` havocs escaped container facts in
//    ContainerDataFlow.
// 3. A pure read-only callee without asm/fences still folds `size()` and
//    elides `~basic_string()`.

#include "Inputs/std-containers.h"

static size_t pure_read(const std::string &s) noexcept { return s.size(); }

static size_t asm_fence_read(const std::string &s) noexcept {
  asm volatile("" ::: "memory");
  return s.size();
}

static size_t mfence_read(const std::string &s) noexcept {
  __builtin_ia32_mfence();
  return s.size();
}

void publish(std::string *);

// 1. Positive control: pure_read preserves `s` -> size() folds and ~string()
//    is elided.
// CIR-LABEL: cir.func dso_local @_Z12pos_pure_refv
// CIR-NOT: _ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// CIR: cir.return
size_t pos_pure_ref() {
  std::string s("hi");
  size_t a = pure_read(s);
  return a + s.size();
}

// 2. Negative: callee with inline asm MUST NOT pass isReadOnlyNoCaptureOperand
//    -> ~string() is NOT elided and post-call s.size() is NOT folded.
// CIR-LABEL: cir.func dso_local @_Z14neg_asm_calleev
// CIR: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv
// CIR: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// CIR: cir.return
size_t neg_asm_callee() {
  std::string s("hi");
  size_t a = asm_fence_read(s);
  return a + s.size();
}

// 3. Negative: callee with __builtin_ia32_mfence() MUST NOT pass
//    isReadOnlyNoCaptureOperand -> ~string() is NOT elided and s.size() stays.
// CIR-LABEL: cir.func dso_local @_Z17neg_mfence_calleev
// CIR: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv
// CIR: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
// CIR: cir.return
size_t neg_mfence_callee() {
  std::string s("hi");
  size_t a = mfence_read(s);
  return a + s.size();
}

// 4. Negative: direct __builtin_ia32_mfence() after escaping `s` MUST havoc
//    escaped facts so s.size() stays a call.
// CIR-LABEL: cir.func dso_local @_Z17neg_direct_mfencev
// CIR: cir.call_llvm_intrinsic "x86.sse2.mfence"
// CIR: cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE4sizeEv
// CIR: cir.return
size_t neg_direct_mfence() {
  std::string s("hi");
  publish(&s);
  s.clear();
  __builtin_ia32_mfence();
  return s.size();
}

// OFF-LABEL: cir.func dso_local @_Z12pos_pure_refv
// OFF: cir.call @_ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEED1Ev
