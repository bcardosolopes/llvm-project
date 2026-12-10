// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -Oz -fclangir \
// RUN:   -mllvm -clangir-debug-info-from-allocas -fclangir-mem2reg -emit-llvm \
// RUN:   -debug-info-kind=constructor -dwarf-version=4 -gkey-instructions %s \
// RUN:   -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -Oz -fclangir \
// RUN:   -fclangir-mem2reg -emit-llvm -debug-info-kind=constructor \
// RUN:   -dwarf-version=4 -gkey-instructions %s -o - \
// RUN:   | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang_cc1 -triple aarch64-none-linux-android26 -Oz -emit-llvm \
// RUN:   -debug-info-kind=constructor -dwarf-version=4 -gkey-instructions %s \
// RUN:   -o - | FileCheck %s --check-prefix=DEFAULT

// Promoting a debug-tracked alloca after a byte store must rebuild the
// variable location from live SSA values only. The rebuilt dbg.value may refer
// to the masked intermediate together with a DIExpression describing the final
// byte update, but it must not keep a stale SSA use that crashes lowering.
// That is the lowering's promotion after it builds the variables' debug
// information, with -clangir-debug-info-from-allocas. Without it, CIRGen
// records the variables
// and the promotion before the lowering keeps them: the byte and the rest of
// `x` are pieces of the variable, as in classic CodeGen.

int f(int y) {
  int x = y;
  ((char *)&x)[0] = 1;
  return x;
}

// CHECK-LABEL: define dso_local range(i32 1, -254) i32 @f(
// CHECK:         #dbg_value(i32 %0, ![[Y:[0-9]+]], !DIExpression(), ![[YLOC:[0-9]+]])
// CHECK:         #dbg_value(i32 %0, ![[X:[0-9]+]], !DIExpression(), ![[XLOC:[0-9]+]])
// CHECK:         %[[MASK:[0-9]+]] = and i32 %0, -256, !dbg ![[STORE_LOC:[0-9]+]]
// CHECK:         #dbg_value(i32 %[[MASK]], ![[X]], !DIExpression(DW_OP_constu, 1, DW_OP_or, DW_OP_stack_value), ![[XLOC]])
// CHECK:         %[[MERGED:[0-9]+]] = or disjoint i32 %[[MASK]], 1, !dbg ![[STORE_LOC]]
// CHECK:         ret i32 %[[MERGED]]

// DEFAULT-LABEL: define dso_local range(i32 1, -254) i32 @f(
// DEFAULT:         #dbg_value(i32 %{{.*}}, ![[DY:[0-9]+]], !DIExpression(),
// DEFAULT:         %[[DMASK:.*]] = and i32 %{{.*}}, -256
// DEFAULT:         #dbg_value(i8 1, ![[DX:[0-9]+]], !DIExpression(DW_OP_LLVM_fragment, 0, 8),
// DEFAULT:         #dbg_value(i32 %{{.*}}, ![[DX]], !DIExpression(DW_OP_constu, 8, DW_OP_shr, DW_OP_stack_value, DW_OP_LLVM_fragment, 8, 24),
// DEFAULT:         %[[DMERGED:.*]] = or disjoint i32 %[[DMASK]], 1
// DEFAULT:         ret i32 %[[DMERGED]]
// DEFAULT-DAG:   ![[DY]] = !DILocalVariable(name: "y", arg: 1
// DEFAULT-DAG:   ![[DX]] = !DILocalVariable(name: "x"
