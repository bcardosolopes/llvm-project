// REQUIRES: aarch64-registered-target
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O0 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen -debug-info-kind=limited -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefixes=CHECK,MEM
// RUN: %clang_cc1 -triple x86_64-linux-android29 -O0 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen -debug-info-kind=limited -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefixes=CHECK,MEM
// RUN: %clang_cc1 -triple armv7-linux-androideabi29 -O0 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen -debug-info-kind=limited -emit-llvm \
// RUN:   %s -o - | FileCheck %s --check-prefixes=CHECK,ARM
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen -fclangir-mem2reg \
// RUN:   -debug-info-kind=limited -emit-obj %s -o %t.o
// RUN: llvm-dwarfdump --name=b %t.o | FileCheck %s --check-prefix=DWARF

// A record parameter over-aligned by a typedef. Passed in memory aligned to
// less than that (aarch64 Indirect, x86_64 byval), the parameter's local
// stays its own and is filled from that memory with one memcpy at entry, so
// the variable is declared on the local, the memory the function uses. On
// armv7 the parameter comes in registers and the local is its slot, as in
// classic CodeGen.

typedef struct B { int a[8]; } B;
typedef B B64 __attribute__((aligned(64)));
void use(B64 *);

// CHECK-LABEL: define dso_local void @f(
// CHECK: %[[L:[0-9]+]] = alloca %struct.B, i64 1, align 64
// CHECK-NEXT: #dbg_declare(ptr %[[L]], ![[B:[0-9]+]], !DIExpression(),
// MEM-NEXT: call void @llvm.memcpy.p0.p0.i64(ptr align 64 %[[L]], ptr align {{[48]}} %{{[0-9]+}}, i64 32, i1 false)
// ARM-NEXT: store [8 x i32] %0, ptr %[[L]], align 64
// CHECK-NEXT: call void @use(ptr noundef %[[L]])
// CHECK-NOT: #dbg_
// CHECK: ret void
// CHECK: ![[B]] = !DILocalVariable(name: "b", arg: 1,
void f(B64 b) { use(&b); }

// DWARF: DW_TAG_formal_parameter
// DWARF-NEXT: DW_AT_location (DW_OP_breg31 WSP+0)
// DWARF-NEXT: DW_AT_name ("b")
