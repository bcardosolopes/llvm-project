// -fclangir-debug-info-at-cirgen without -fclangir-fat-objects: the object's
// own lowering takes the debug information CIRGen described, as cir-link
// takes it from a fat object. The variables are recorded on their slots
// before the lowering, which declares them, so CIR mem2reg runs in the
// lowering under full debug information as it does without it, and keeps
// them as debug values. Without the option, a compile with full debug
// information runs MLIR's LLVM-dialect mem2reg after the debug information
// instead, and its code here differs from the compile without it.
//
// The code with the option and full debug information is the code without
// debug information (instructions and labels; directives dropped).
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir \
// RUN:     -fclangir-mem2reg -S %s -o %t.plain.s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir \
// RUN:     -fclangir-mem2reg -debug-info-kind=constructor -dwarf-version=5 \
// RUN:     -fclangir-debug-info-at-cirgen -S %s -o %t.g.s
// RUN: grep -E '^[[:space:]]+[a-z]|^[A-Za-z_][A-Za-z0-9_.]*:' %t.plain.s \
// RUN:   | grep -vE '^[[:space:]]+\.' > %t.plain.code
// RUN: grep -E '^[[:space:]]+[a-z]|^[A-Za-z_][A-Za-z0-9_.]*:' %t.g.s \
// RUN:   | grep -vE '^[[:space:]]+\.' > %t.g.code
// RUN: diff %t.plain.code %t.g.code
//
// The variables keep their debug information: the parameter, whose slot CIR
// mem2reg promoted, as a debug value of the argument; the record, whose slot
// stays, as a declaration of it. The callee keeps the declaration CIRGen
// described for the call site, as classic CodeGen's EmitFuncDeclForCallSite
// gives it, so the call site's DWARF names it.
// RUN: %clang_cc1 -triple aarch64-linux-android29 -O2 -fclangir \
// RUN:     -fclangir-mem2reg -debug-info-kind=constructor -dwarf-version=5 \
// RUN:     -fclangir-debug-info-at-cirgen -emit-llvm -disable-llvm-passes \
// RUN:     %s -o - | FileCheck %s

struct S {
  unsigned a;
  int b : 9;
  int c;
};

static struct S g = {9, 5, 0};

void use(struct S);

void test(int cond) {
  struct S local = {908, 5, 3};
  if (cond)
    g = local;
  use(g);
}

// CHECK-LABEL: define dso_local void @test(
// CHECK-SAME:      i32 noundef %0) {{.*}}!dbg ![[SP:[0-9]+]] {
// CHECK:         %[[LOCAL:[0-9]+]] = alloca %struct.S
// CHECK:         #dbg_declare(ptr %[[LOCAL]], ![[LOCALVAR:[0-9]+]], !DIExpression(),
// CHECK:         #dbg_value(i32 %0, ![[CONDVAR:[0-9]+]], !DIExpression(),
// CHECK:       declare !dbg ![[USE:[0-9]+]] void @use(
// CHECK:       ![[SP]] = distinct !DISubprogram(name: "test",
// CHECK:       ![[LOCALVAR]] = !DILocalVariable(name: "local", scope: ![[SP]],
// CHECK:       ![[CONDVAR]] = !DILocalVariable(name: "cond", arg: 1, scope: ![[SP]],
// CHECK:       ![[USE]] = !DISubprogram(name: "use",
