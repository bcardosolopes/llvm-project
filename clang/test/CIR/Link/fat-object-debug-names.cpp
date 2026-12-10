// cir-link reads CIR back with no AST, so it names each function's
// subprogram from its symbol. DW_AT_name must still be the source name and
// the symbol must stay the linkage name, as classic CodeGen emits them:
// symbolizers and crash grouping read names like `sys_tgkill` from the DWARF.
// tgkill is inlined and gone, so its subprogram comes from the inlined frame;
// peek and use stay out of line.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -funique-internal-linkage-names -O2 -g \
// RUN:     -c %t/peek.cpp -o %t/peek.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -funique-internal-linkage-names -O2 -g \
// RUN:     -c %t/use.cpp -o %t/use.o
// RUN: cir-link %t/peek.o %t/use.o --inline --emit-llvm --emit-llvm-text \
// RUN:     -o %t/out.ll
// RUN: FileCheck --input-file=%t/out.ll %s
//
// CHECK-NOT: define {{.*}}@_ZN2nsL6tgkillEiii
// CHECK-DAG: !DISubprogram(name: "peek", linkageName: "_ZN2ns4peekEi",
// CHECK-DAG: !DISubprogram(name: "use", linkageName: "_Z3usei",
// CHECK-DAG: !DISubprogram(name: "tgkill", linkageName: "_ZN2nsL6tgkillEiii.__uniq.{{[0-9]+}}",
// CHECK-NOT: !DISubprogram(name: "_Z

//--- peek.cpp
namespace ns {
static inline int tgkill(int a, int b, int c) { return a + b * c; }
int peek(int k) { return tgkill(k, 2, 3); }
} // namespace ns

//--- use.cpp
namespace ns {
int peek(int k);
}
int use(int y) { return ns::peek(y + 1) * 2; }
