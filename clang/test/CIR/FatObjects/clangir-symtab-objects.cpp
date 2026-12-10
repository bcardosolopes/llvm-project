// RUN: %clang -target aarch64-none-linux-android21 -fPIC -O2 -flto=full \
// RUN:   -ffat-lto-objects -fclangir -fclangir-fat-objects \
// RUN:   -fclangir-only-objects -c %s -o %t.only.o
// RUN: %clang -target aarch64-none-linux-android21 -fPIC -O2 -flto=full \
// RUN:   -ffat-lto-objects -fclangir -fclangir-fat-objects \
// RUN:   -fclangir-only-objects -fclangir-symtab-objects -c %s -o %t.symtab.o
// RUN: llvm-objcopy --dump-section=.llvm.lto=%t.only.bc %t.only.o /dev/null
// RUN: llvm-objcopy --dump-section=.llvm.lto=%t.symtab.bc %t.symtab.o \
// RUN:   /dev/null
// RUN: llvm-lto2 dump-symtab %t.only.bc > %t.only.symtab
// RUN: llvm-lto2 dump-symtab %t.symtab.bc > %t.symtab.symtab
// RUN: diff %t.only.symtab %t.symtab.symtab
// RUN: llvm-dis %t.symtab.bc -o - | FileCheck %s
// RUN: not %clang -target aarch64-none-linux-android21 -flto=full -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-symtab-objects -c %s -o %t.o 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NEEDS

// With -fclangir-symtab-objects the bitcode a link reads only for symbol
// resolution carries only the symbols: its symbol table (irsymtab) is that
// of -fclangir-only-objects, function bodies are unreachable, variables are
// zero, and `clangir.symbols-only` makes LTO refuse to generate code from
// it.

// CHECK: @tl = thread_local global i32 0
// CHECK: @table = constant [8 x i8] zeroinitializer
// CHECK: define {{.*}}@_Z3usei(
// CHECK-NEXT: unreachable
// CHECK: !{i32 7, !"clangir.symbols-only", i32 1}

// NEEDS: error: invalid argument '-fclangir-symtab-objects' only allowed with '-fclangir-only-objects'

struct Err {
  Err(const char *s) : m(s) {}
  virtual ~Err();
  const char *m;
};
Err::~Err() {}
thread_local int tl = 3;
extern const char table[8] = "abcdefg";
__attribute__((used)) static int keep = 7;
inline int twice(int x) { return x * 2; }
int use(int x) {
  try {
    if (x < 0)
      throw Err("negative");
    return twice(x) + table[x & 7] + tl;
  } catch (const Err &) {
    return -1;
  }
}
