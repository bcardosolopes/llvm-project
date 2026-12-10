// RUN: %clang_cc1 -std=c++17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-classic-debug-types -emit-llvm -O2 \
// RUN:   -debug-info-kind=constructor -dwarf-version=5 %s -o - \
// RUN:   | FileCheck %s --implicit-check-not='name: "Inner"'

// ClangIR describes every field of every record it lays out. With
// -fclangir-classic-debug-types, a record that only such a field refers to
// gets no classic type: classic CodeGen does not describe it, and the type
// would stay in the compile unit's retained types.

// A constexpr constructor keeps the class out of constructor homing, so
// classic CodeGen describes it in full wherever it describes it at all.
struct Inner {
  constexpr Inner(int v) : a(v) {}
  int a;
};

// Homed in another compile unit through its constructor.
struct Outer {
  Outer();
  Inner in;
};

long f(Outer *o) { return o != nullptr; }

// CHECK: !DICompositeType(tag: DW_TAG_structure_type, name: "Outer", {{.*}}flags: DIFlagFwdDecl{{.*}}, identifier: "_ZTS5Outer")
