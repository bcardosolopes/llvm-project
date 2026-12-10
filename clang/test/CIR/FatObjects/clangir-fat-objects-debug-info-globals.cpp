// -fclangir-fat-objects-debug-info records on each variable of the fat
// object's ClangIR the global variable expressions the compile gave it,
// namespace members and static locals included. Without the option the
// ClangIR carries none.
//
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info -O1 -g \
// RUN:     -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir -o - | FileCheck %s
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:     -fclangir-fat-objects -O1 -g -c %s -o %t.plain.o
// RUN: llvm-objcopy --dump-section=.cir=%t.plain.cir %t.plain.o /dev/null
// RUN: cir-opt %t.plain.cir -o - | FileCheck %s --check-prefix=PLAIN

// CHECK-DAG: #[[COUNTER:di_global_variable[0-9]*]] = #llvm.di_global_variable<scope = #di_compile_unit, name = "counter",
// CHECK-DAG: #[[CALLS:di_global_variable[0-9]*]] = #llvm.di_global_variable<scope = #di_subprogram{{[0-9]*}}, name = "calls",{{.*}}isLocalToUnit = true
// CHECK-DAG: #[[Q:di_global_variable[0-9]*]] = #llvm.di_global_variable<scope = #di_namespace, name = "q", linkageName = "_ZN2ns1qE",{{.*}}type = #di_composite_type
// CHECK-DAG: #[[COUNTERX:di_global_variable_expression[0-9]*]] = #llvm.di_global_variable_expression<var = #[[COUNTER]], expr = <>>
// CHECK-DAG: #[[CALLSX:di_global_variable_expression[0-9]*]] = #llvm.di_global_variable_expression<var = #[[CALLS]], expr = <>>
// CHECK-DAG: #[[QX:di_global_variable_expression[0-9]*]] = #llvm.di_global_variable_expression<var = #[[Q]], expr = <>>
// CHECK-DAG: cir.global {{.*}}@_ZZ3useiE5calls = {{.*}}cir.debug_global_exprs = [#[[CALLSX]]]
// CHECK-DAG: cir.global {{.*}}@_ZN2ns1qE = {{.*}}cir.debug_global_exprs = [#[[QX]]]
// CHECK-DAG: cir.global {{.*}}@counter = {{.*}}cir.debug_global_exprs = [#[[COUNTERX]]]

// PLAIN-NOT: cir.debug_global_exprs

namespace ns {
struct Q {
  int a;
  long b;
};
Q q = {1, 2};
} // namespace ns
int counter;
int use(int i) {
  static int calls;
  ++calls;
  counter += i;
  return ns::q.a + calls;
}
