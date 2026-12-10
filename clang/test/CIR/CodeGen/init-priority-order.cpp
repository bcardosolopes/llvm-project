// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 -fclangir \
// RUN:   -emit-llvm %s -o %t.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -O1 -emit-llvm \
// RUN:   %s -o %t.ogcg.ll
// RUN: FileCheck --check-prefix=LLVM --input-file=%t.ogcg.ll %s

// Initializers that share an init_priority run in the order classic CodeGen
// emits them, not in the order their variables were first referenced. b is
// referenced before a is defined, but a's definition comes first, so a must
// be initialized first; b reads it. K::c is an inline variable (partially
// ordered) defined after a, and classic CodeGen also initializes it after a.

struct Obj {
  int v;
  Obj(int x);
};
struct K {
  static Obj c;
};
extern Obj b;
extern "C" __attribute__((used)) int peek() { return b.v + K::c.v; }
Obj a __attribute__((init_priority(200)))(7);
Obj b __attribute__((init_priority(200)))(a.v + 1);
inline Obj K::c __attribute__((init_priority(200)))(a.v + 3);

// LLVM-LABEL: define internal void @_GLOBAL__I_000200()
// LLVM: call void @_ZN3ObjC1Ei(ptr {{.*}}@a, i32 noundef 7)
// LLVM: call void @_ZN3ObjC1Ei(ptr {{.*}}@b,
// LLVM: call void @_ZN3ObjC1Ei(ptr {{.*}}@_ZN1K1cE,
// LLVM: ret void
