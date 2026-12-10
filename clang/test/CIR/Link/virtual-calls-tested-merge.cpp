// cir.virtual_calls_tested is clang's "Virtual Calls Tested" module flag,
// whose behavior is Min: the IR linker makes it 0 when one input lacks it,
// and its readers take 0 as absent. A link of inputs with and without it, in
// either order, leaves it out; a link of inputs that all have it keeps it.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -flto -ffat-lto-objects \
// RUN:     -fwhole-program-vtables \
// RUN:     -mllvm -whole-program-vtables-test-all-calls \
// RUN:     -c %t/tested.cpp -o %t/tested.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -flto -ffat-lto-objects \
// RUN:     -fwhole-program-vtables \
// RUN:     -mllvm -whole-program-vtables-test-all-calls \
// RUN:     -c %t/tested2.cpp -o %t/tested2.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -c %t/untested.cpp -o %t/untested.o
// RUN: cir-link %t/tested.o %t/untested.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/tested-first.ll
// RUN: FileCheck --check-prefix=MIXED --input-file=%t/tested-first.ll %s
// RUN: cir-link %t/untested.o %t/tested.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/untested-first.ll
// RUN: FileCheck --check-prefix=MIXED --input-file=%t/untested-first.ll %s
// RUN: cir-link %t/tested.o %t/tested2.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/both.ll
// RUN: FileCheck --check-prefix=BOTH --input-file=%t/both.ll %s
//
// MIXED-NOT: Virtual Calls Tested
// BOTH: !{i32 8, !"Virtual Calls Tested", i32 1}

//--- tested.cpp
struct A {
  virtual int f();
};
int callA(A *a) { return a->f(); }

//--- tested2.cpp
struct B {
  virtual int g();
};
int callB(B *b) { return b->g(); }

//--- untested.cpp
int plain(int x) { return x + 1; }
