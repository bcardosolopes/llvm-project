// -fclangir-debug-info-at-cirgen describes the unit's debug information while
// CIRGen runs, with classic CodeGen's debug-information builder, and records
// it on the fat object's ClangIR in the format of
// -fclangir-fat-objects-debug-info: the compile unit on the module, each
// function's subprogram, each global's variable expressions, and each local
// variable on its alloca, the first in the harvest's attributes and the
// others (structured bindings) in `cir.debug_more_locals`. The lowering
// declares them; the ClangIR has no `cir.debug.declare` for the passes before
// it to see.
// Positions are scoped in the lexical blocks classic CodeGen opens. The
// attributes CIRGen leaves for a lowering without the AST
// (`cir.debug.builtin_name`, ...) are not on the ClangIR the option writes.
//
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-debug-info-at-cirgen -O1 -g \
// RUN:     -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir --mlir-print-debuginfo -o - | FileCheck %s
//
// Without the option the ClangIR carries none of it.
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -O1 -g -c %s -o %t.off.o
// RUN: llvm-objcopy --dump-section=.cir=%t.off.cir %t.off.o /dev/null
// RUN: cir-opt %t.off.cir -o - | FileCheck %s --check-prefix=OFF
//
// The option needs -fclangir (without fat objects, the object's lowering takes
// it), and replaces -fclangir-fat-objects-debug-info.
// RUN: not %clang_cc1 -triple aarch64-none-linux-android21 \
// RUN:     -fclangir-debug-info-at-cirgen -emit-obj %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NOFAT
// RUN: not %clang_cc1 -triple aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info \
// RUN:     -fclangir-debug-info-at-cirgen -emit-obj %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=BOTH
// RUN: %clang -### -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-debug-info-at-cirgen -g -c %s \
// RUN:     2>&1 | FileCheck %s --check-prefix=DRIVER

// CHECK-DAG: #[[SP:di_subprogram[0-9]*]] = #llvm.di_subprogram<{{.*}}name = "work", linkageName = "_Z4worki"{{.*}}flags = "Prototyped|AllCallsDescribed"
// CHECK-DAG: #[[N:di_local_variable[0-9]*]] = #llvm.di_local_variable<scope = #[[SP]], name = "n", {{.*}}line = 90, arg = 1,
// CHECK-DAG: #[[FOR:di_lexical_block[0-9]*]] = #llvm.di_lexical_block<scope = #[[SP]], {{.*}}line = 92, column = 3,
// CHECK-DAG: #[[COND:di_lexical_block[0-9]*]] = #llvm.di_lexical_block<scope = #[[FOR]], {{.*}}line = 92, column = 3,
// CHECK-DAG: #[[BODY:di_lexical_block[0-9]*]] = #llvm.di_lexical_block<scope = #[[COND]], {{.*}}line = 92, column = 31,
// CHECK-DAG: #[[I:di_local_variable[0-9]*]] = #llvm.di_local_variable<scope = #[[FOR]], name = "i",
// CHECK-DAG: #[[SQ:di_local_variable[0-9]*]] = #llvm.di_local_variable<scope = #[[BODY]], name = "sq",
// CHECK-DAG: #llvm.di_global_variable<scope = #{{di_compile_unit[0-9]*}}, name = "box", {{.*}}line = 87,
// CHECK-DAG: #llvm.di_global_variable<scope = #[[SP]], name = "calls", {{.*}}line = 96,
// CHECK-DAG: #llvm.di_global_variable<scope = #{{di_compile_unit[0-9]*}}, name = "_vtable$", linkageName = "_ZTV3BoxIlE",

// CHECK: module {{.*}}cir.debug_harvested_cu = #di_compile_unit
// CHECK-SAME: cir.debug_harvested_cu_lists =

// CHECK: cir.global {{.*}}@box = {{.*}}{alignment = 8 : i64, cir.debug_global_exprs = [#di_global_variable_expression{{[0-9]*}}]
// CHECK-NOT: cir.debug.

// CHECK: cir.func {{.*}}@_Z4worki({{.*}}attributes {cir.debug_subprogram = #[[SP]]}
// CHECK-NOT: cir.debug.declare
// CHECK: %[[NSLOT:.*]] = cir.alloca !s32i, !cir.ptr<!s32i>, ["n", init] {{.*}}cir.debug_local = #[[N]], cir.debug_local_loc =
// CHECK: %[[ISLOT:.*]] = cir.alloca !s32i, !cir.ptr<!s32i>, ["i", init] {{.*}}cir.debug_local = #[[I]],
// CHECK: %[[SQSLOT:.*]] = cir.alloca !s32i, !cir.ptr<!s32i>, ["sq", init] {{.*}}cir.debug_local = #[[SQ]],
// The loads of the loop body are in the body's block.
// CHECK-NEXT: cir.lifetime.start %[[SQSLOT]]
// CHECK-NEXT: cir.load {{.*}} loc(#[[LOADLOC:loc[0-9]+]])
// CHECK-NEXT: cir.load
// CHECK-NEXT: cir.binop(mul,
// A structured binding's slot: `x` first, `y` 4 bytes in.
// CHECK: cir.func {{.*}}@_Z4bind4Pair(
// CHECK: cir.alloca !rec_Pair, !cir.ptr<!rec_Pair>, ["", init] {{.*}}cir.debug_local = #{{di_local_variable[0-9]+}}, {{.*}}cir.debug_more_locals = {{\[\[}}#{{di_local_variable[0-9]+}}, #{{loc[0-9]+}}, #llvm.di_expression<[DW_OP_plus_uconst(4)]>]]}
// CHECK-NOT: cir.debug.declare
// CHECK: #[[LOADLOC]] = loc(fused<#[[BODY]]>[

// OFF-NOT: cir.debug_subprogram
// OFF-NOT: cir.debug.declare
// OFF-NOT: cir.debug_global_exprs
// NOFAT: error: invalid argument '-fclangir-debug-info-at-cirgen' only allowed with '-fclangir'
// BOTH: error: invalid argument '-fclangir-debug-info-at-cirgen' not allowed with '-fclangir-fat-objects-debug-info'
// DRIVER: "-cc1"{{.*}}"-fclangir-debug-info-at-cirgen"

struct Base {
  int b;
  virtual ~Base();
};
template <typename T> struct Box : Base {
  T value;
  T get() const { return value; }
};
Box<long> box;
int counter;

int work(int n) {
  int total = 0;
  for (int i = 0; i < n; ++i) {
    int sq = i * i;
    total += sq;
  }
  static int calls;
  ++calls;
  return total + box.get() + counter;
}

struct Pair {
  int a, b;
};
int bind(Pair p) {
  auto [x, y] = p;
  return x + y;
}
