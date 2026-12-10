// A unit's record tables can keep the entries of a record whose last use a
// later pass erased. cir-link drops them, so they cannot change how another
// unit's record of the same name is passed. Here the slot (a) pipeline erases
// the dead code of a.cpp, and with it a.cpp's `W`, which has a destructor and
// is passed by reference. b.cpp's trivially copyable `W` is passed in a
// register, as clang passes it.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir \
// RUN:   -mllvm -cir-record-layout-facts -O1 %t/a.cpp -o %t/a-x64.cir
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir \
// RUN:   -mllvm -cir-record-layout-facts -O1 %t/b.cpp -o %t/b-x64.cir
// RUN: cir-opt %t/a-x64.cir -o %t/a-x64.opt.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir.func(cir-structured-sccp{erase-dead-tails=true}),cir.func(cir-generic-canonicalize),cir-symbol-dce)'
// RUN: FileCheck %s --check-prefix=DEAD --input-file=%t/a-x64.opt.cir
// RUN: cir-link %t/a-x64.opt.cir %t/b-x64.cir --emit-llvm --emit-llvm-text \
// RUN:   -o - | FileCheck %s --check-prefix=X64
// RUN: cir-link %t/b-x64.cir %t/a-x64.opt.cir --emit-llvm --emit-llvm-text \
// RUN:   -o - | FileCheck %s --check-prefix=X64
//
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-cir \
// RUN:   -mllvm -cir-record-layout-facts -O1 %t/a.cpp -o %t/a-a64.cir
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-cir \
// RUN:   -mllvm -cir-record-layout-facts -O1 %t/b.cpp -o %t/b-a64.cir
// RUN: cir-opt %t/a-a64.cir -o %t/a-a64.opt.cir --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=slot-a},cir.func(cir-structured-mem2reg),cir.func(cir-structured-sccp{erase-dead-tails=true}),cir.func(cir-generic-canonicalize),cir-symbol-dce)'
// RUN: cir-link %t/a-a64.opt.cir %t/b-a64.cir --emit-llvm --emit-llvm-text \
// RUN:   -o - | FileCheck %s --check-prefix=A64
// RUN: cir-link %t/b-a64.cir %t/a-a64.opt.cir --emit-llvm --emit-llvm-text \
// RUN:   -o - | FileCheck %s --check-prefix=A64

// a.cpp's `W` is gone, and its entries are still in the tables.
// DEAD-NOT: !cir.record<struct "W"
// DEAD: cir.record_abi = {W =

// X64: define {{.*}} i32 @_Z6take_w1W(i32 %{{.*}})
// A64: define {{.*}} i32 @_Z6take_w1W(i64 %{{.*}})

//--- a.cpp
struct W { ~W(); int x; };
static int deadw(W w) { return w.x; }
int f(int x) {
  bool k = false;
  if (k) {
    W w;
    return deadw(w);
  }
  return x;
}

//--- b.cpp
struct W { int x; };
int take_w(W w) { return w.x; }
