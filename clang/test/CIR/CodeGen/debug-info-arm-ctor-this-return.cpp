// REQUIRES: arm-registered-target
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi24 -fclangir -emit-llvm -debug-info-kind=constructor -dwarf-version=4 %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi24 -fclangir -emit-llvm -O2 -debug-info-kind=constructor -dwarf-version=4 %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-llvm -debug-info-kind=constructor -dwarf-version=4 %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple thumbv7-none-linux-androideabi24 -fclangir -emit-obj -O2 -debug-info-kind=constructor -dwarf-version=4 %s -o %t.o

// On 32-bit ARM a constructor returns `this`, so its debug signature has a
// `T *` return slot that the source signature rewrites to void. That rewrite
// must stay local to the slot: the by-value parameter `v`, passed indirectly
// and described through a `T *`, keeps its type in both the base-object (C2)
// and the complete-object (C1) constructor. Without it the ARM AsmPrinter
// asserted on the untyped variable.

struct tag {};
struct T {
  T();
  T(const T &);
  ~T();
  int *p;
  static T make(T &&);
  T(tag, T v);
};
T::T(tag, T v) : T(make(static_cast<T &&>(v))) {}

// CHECK-DAG: ![[C2:[0-9]+]] = distinct !DISubprogram(name: "T", linkageName: "_ZN1TC2E3tagS_"
// CHECK-DAG: ![[C1:[0-9]+]] = distinct !DISubprogram(name: "T", linkageName: "_ZN1TC1E3tagS_"
// CHECK-DAG: !DILocalVariable(name: "v", arg: 3, scope: ![[C2]], file: !{{[0-9]+}}, line: {{[0-9]+}}, type: ![[TY:[0-9]+]])
// CHECK-DAG: !DILocalVariable(name: "v", arg: 3, scope: ![[C1]], file: !{{[0-9]+}}, line: {{[0-9]+}}, type: ![[TY]])
