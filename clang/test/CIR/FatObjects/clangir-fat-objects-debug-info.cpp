// -fclangir-fat-objects-debug-info records on the fat object's ClangIR the
// compile unit and the subprograms this compile's lowering finished, as LLVM
// dialect attributes, so that a link that lowers the ClangIR without the AST
// can emit the same. Without the option, or without debug information, the
// ClangIR carries neither.
//
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info -O2 -g \
// RUN:     -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir -o - | FileCheck %s
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -O2 -g -c %s -o %t.plain.o
// RUN: llvm-objcopy --dump-section=.cir=%t.plain.cir %t.plain.o /dev/null
// RUN: cir-opt %t.plain.cir -o - | FileCheck %s --check-prefix=PLAIN
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info -O2 \
// RUN:     -c %s -o %t.nog.o
// RUN: llvm-objcopy --dump-section=.cir=%t.nog.cir %t.nog.o /dev/null
// RUN: cir-opt %t.nog.cir -o - | FileCheck %s --check-prefix=PLAIN
// RUN: not %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects-debug-info -c %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NOFAT

// CHECK-DAG: #[[CU:di_compile_unit[0-9]*]] = #llvm.di_compile_unit<{{.*}}producer = "clang
// CHECK-DAG: #[[GET:di_subprogram[0-9]*]] = #llvm.di_subprogram<{{.*}}compileUnit = #[[CU]], scope = #{{di_composite_type[0-9]*}}, name = "get", linkageName = "_ZNK1P3getEv"{{.*}}type = #di_subroutine_type
// CHECK-DAG: #[[F:di_subprogram[0-9]*]] = #llvm.di_subprogram<{{.*}}compileUnit = #[[CU]], scope = #{{di_file[0-9]*}}, name = "f", linkageName = "_Z1f1Pi"{{.*}}type = #di_subroutine_type
// CHECK: module {{.*}}cir.debug_harvested_cu = #[[CU]]
// CHECK: cir.func {{.*}}@_ZNK1P3getEv({{.*}}cir.debug_subprogram = #[[GET]]
// CHECK: cir.func {{.*}}@_Z1f1Pi({{.*}}cir.debug_subprogram = #[[F]]

// PLAIN-NOT: cir.debug_harvested_cu
// PLAIN-NOT: cir.debug_subprogram

// NOFAT: error: invalid argument '-fclangir-fat-objects-debug-info' only allowed with '-fclangir-fat-objects'

struct P {
  int x;
  int get() const { return x; }
};
int f(P p, int y) { return p.get() + y; }
