// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O2 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen \
// RUN:   -fclangir-mem2reg -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,X86,CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O2 \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,X86,OGCG
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O2 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen \
// RUN:   -fclangir-mem2reg -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,A64,CIR
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O2 \
// RUN:   -debug-info-kind=limited -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,A64,OGCG

// Variables whose storage another pointer gives, when CIRGen describes the
// debug information, as in classic CodeGen:
// - a reference binding: a debug value of the referenced pointer, which
//   DW_OP_deref reads. A member at an offset is in memory at the offset
//   address, where classic CodeGen's promotion gives it no location
//   (poison). A bit-field, or a member wider than a pointer, has no location
//   in both.
// - a large aggregate parameter: on x86-64 it is passed byval and declared on
//   the incoming pointer; on AArch64 it is passed indirectly and is a debug
//   value of the incoming pointer with DW_OP_deref.

struct Pair { long a, b; };
struct Big { long v[5]; };
long sink(long);

long bind(Pair &p) {
  auto &[c, d] = p;
  return sink(c) + sink(d);
}
// CHECK-LABEL: define {{.*}} @_Z4bindR4Pair(
// CHECK-DAG: #dbg_value(ptr %{{.*}}, ![[C:[0-9]+]], !DIExpression(DW_OP_deref),
// CIR-DAG: #dbg_value(ptr %{{.*}}, ![[D:[0-9]+]], !DIExpression(DW_OP_plus_uconst, 8, DW_OP_deref),
// OGCG-DAG: #dbg_value(ptr poison, ![[D:[0-9]+]], !DIExpression(DW_OP_deref, DW_OP_plus_uconst, 8),

struct Bits { int c; unsigned a : 3; unsigned b : 6; };
long bits(Bits &bf) {
  auto &[c, a, b] = bf;
  return sink(c) + sink(a) + sink(b);
}
// CHECK-LABEL: define {{.*}} @_Z4bitsR4Bits(
// CHECK-DAG: #dbg_value(ptr poison, ![[B:[0-9]+]], !DIExpression(DW_OP_deref, DW_OP_plus_uconst, 4, DW_OP_LLVM_extract_bits_zext, 3, 6),

struct Wide { long a; long b[2]; };
long wide(Wide &w) {
  auto &[a, b] = w;
  return sink(a) + sink(b[1]);
}
// CHECK-LABEL: define {{.*}} @_Z4wideR4Wide(
// CHECK-DAG: #dbg_value(ptr poison, ![[WB:[0-9]+]], !DIExpression(DW_OP_deref, DW_OP_plus_uconst, 8),

long byv(Big p) { return sink(p.v[1]); }
// CHECK-LABEL: define {{.*}} @_Z3byv3Big(
// X86: #dbg_declare(ptr %{{.*}}, ![[P:[0-9]+]], !DIExpression(),
// A64: #dbg_value(ptr %{{.*}}, ![[P:[0-9]+]], !DIExpression(DW_OP_deref),

// CHECK-DAG: ![[C]] = !DILocalVariable(name: "c",
// CHECK-DAG: ![[D]] = !DILocalVariable(name: "d",
// CHECK-DAG: ![[B]] = !DILocalVariable(name: "b",
// CHECK-DAG: ![[WB]] = !DILocalVariable(name: "b",
// CHECK-DAG: ![[P]] = !DILocalVariable(name: "p", arg: 1,
