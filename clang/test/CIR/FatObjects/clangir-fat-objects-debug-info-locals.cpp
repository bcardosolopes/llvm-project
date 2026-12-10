// -fclangir-fat-objects-debug-info records on each alloca of the fat
// object's ClangIR the local variable the compile declared for it, with the
// location of the declaration in its lexical block. A temporary the compile
// gave no variable, such as the return value's slot, gets none. Without the
// option the ClangIR carries none.
//
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info -O1 -g \
// RUN:     -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir --mlir-print-debuginfo -o - | FileCheck %s
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -O1 -g -c %s -o %t.plain.o
// RUN: llvm-objcopy --dump-section=.cir=%t.plain.cir %t.plain.o /dev/null
// RUN: cir-opt %t.plain.cir -o - | FileCheck %s --check-prefix=PLAIN

// CHECK-DAG: #llvm.di_lexical_block<scope = #di_subprogram{{[0-9]*}}, file = #{{di_file[0-9]*}}, line = {{[0-9]+}}, column = 3,
// CHECK-DAG: #llvm.di_lexical_block<scope = #di_lexical_block{{[0-9]*}}, file = #{{di_file[0-9]*}}, line = {{[0-9]+}}, column = 31,
// CHECK-DAG: #llvm.di_local_variable<scope = #di_subprogram{{[0-9]*}}, name = "n", file = #{{di_file[0-9]*}}, line = {{[0-9]+}}, arg = 1,
// CHECK-DAG: #llvm.di_local_variable<scope = #di_lexical_block{{[0-9]*}}, name = "i", file = #{{di_file[0-9]*}}, line = {{[0-9]+}},
// CHECK-DAG: #llvm.di_local_variable<scope = #di_lexical_block{{[0-9]*}}, name = "sq", file = #{{di_file[0-9]*}}, line = {{[0-9]+}},
// CHECK-DAG: = loc(fused<#di_lexical_block{{[0-9]*}}>[
// CHECK: cir.func {{.*}}@_Z4worki(
// CHECK: cir.alloca {{.*}}["n", init] {{.*}}cir.debug_local = #di_local_variable{{[0-9]*}}, cir.debug_local_loc = #loc{{[0-9]+}}}
// CHECK: cir.alloca {{.*}}["__retval", return_slot] {alignment = 4 : i64} loc(
// CHECK: cir.alloca {{.*}}["i", init] {{.*}}cir.debug_local = #di_local_variable{{[0-9]*}}, cir.debug_local_loc = #loc{{[0-9]+}}}
// CHECK: cir.alloca {{.*}}["sq", init] {{.*}}cir.debug_local = #di_local_variable{{[0-9]*}}, cir.debug_local_loc = #loc{{[0-9]+}}}

// PLAIN-NOT: cir.debug_local

int work(int n) {
  int total = 0;
  for (int i = 0; i < n; ++i) {
    int sq = i * i;
    total += sq;
  }
  return total;
}
