// __builtin_annotation names the file and the line of its call, as classic
// CodeGen does. A key-instruction atom can wrap a location that a lexical
// scope or a subprogram recorded at CIRGen already wraps, and the CIR
// inliner wraps an inlined call in its call site. The lowering reads the
// file and the line through every layer, with and without -g, so every
// build writes the same strings: one that records its debug information at
// CIRGen, as every -g compile that lowers its own module does with or
// without fat objects, and one with -clangir-debug-info-from-allocas, which
// does not.
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     %s -o %t.plain.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -debug-info-kind=constructor -dwarf-version=5 -gkey-instructions \
// RUN:     -fclangir-debug-info-at-cirgen %s -o %t.recorded.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -fclangir-inline -debug-info-kind=constructor -dwarf-version=5 \
// RUN:     -gkey-instructions -fclangir-debug-info-at-cirgen %s \
// RUN:     -o %t.inlined.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -debug-info-kind=constructor -dwarf-version=4 -gkey-instructions \
// RUN:     %s -o %t.dwarf4.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir \
// RUN:     -mllvm -clangir-debug-info-from-allocas -emit-llvm -debug-info-kind=constructor \
// RUN:     -dwarf-version=4 -gkey-instructions %s -o %t.atoms.ll
// RUN: FileCheck %s --input-file=%t.plain.ll
// RUN: FileCheck %s --input-file=%t.recorded.ll
// RUN: FileCheck %s --input-file=%t.inlined.ll
// RUN: FileCheck %s --input-file=%t.dwarf4.ll
// RUN: FileCheck %s --input-file=%t.atoms.ll
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir -emit-llvm \
// RUN:     -fclangir-inline %s -o %t.inlined-nodebug.ll
// RUN: FileCheck %s --input-file=%t.inlined-nodebug.ll
// RUN: not grep -F '<unknown>' %t.plain.ll %t.recorded.ll %t.inlined.ll \
// RUN:     %t.dwarf4.ll %t.atoms.ll %t.inlined-nodebug.ll

// CHECK: @.str.annotation.file = private unnamed_addr constant [{{[0-9]+}} x i8] c"{{[^"]*}}builtin-annotation-debug-info.cpp\00"

// The atom of the return wraps the scope of the block.
// CHECK-LABEL: define {{.*}} @_Z6nestedi(
// CHECK: call {{(noundef )?}}i32 @llvm.annotation.i32.p0(i32 %{{[^,]+}}, ptr {{[^,]*}}@.str.annotation{{[^,]*}}, ptr {{[^,]*}}@.str.annotation.file, i32 [[@LINE+3]])
int nested(int a) {
  {
    return __builtin_annotation(a, "nested");
  }
}

// The atom of a conditional operator's arm wraps nothing, so every build
// names this file here: a symbol table that read the file of `nested`
// otherwise than the lowering would name two strings.
// CHECK-LABEL: define {{.*}} @_Z4condi(
// CHECK: call {{(noundef )?}}i32 @llvm.annotation.i32.p0(i32 %{{[^,]+}}, ptr {{[^,]*}}@.str.annotation{{[^,]*}}, ptr {{[^,]*}}@.str.annotation.file, i32 [[@LINE+1]])
int cond(int a) { return a ? __builtin_annotation(a, "cond") : 3; }

static inline int callee(int x) {
  return __builtin_annotation(x, "inlined");
}
// CHECK-LABEL: define {{.*}} @_Z6calleri(
// CHECK: call {{(noundef )?}}i32 @llvm.annotation.i32.p0(i32 %{{[^,]+}}, ptr {{[^,]*}}@.str.annotation{{[^,]*}}, ptr {{[^,]*}}@.str.annotation.file, i32 [[@LINE-3]])
int caller(int a) { return callee(a) + 1; }
