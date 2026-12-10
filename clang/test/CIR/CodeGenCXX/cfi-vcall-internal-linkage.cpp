// Virtual-call CFI on a class with internal linkage: ClangIR must test the
// distinct type node the vtable carries, as classic codegen does, and must
// not give the class a cross-DSO id.

// Cross-DSO, trapping (the Android configuration):
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,XDSO
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -fclangir -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,XDSO

// Single DSO, hidden visibility, trapping:
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ONE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fclangir -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ONE

namespace {
struct Shape {
  virtual int area() const;
};
int Shape::area() const { return 1; }
} // namespace

struct Ext {
  virtual int f() const;
};

Shape *gShape;

// The vtable of the internal class carries one distinct node, and no
// numeric cross-DSO id, at its address point.
// CHECK: @_ZTVN12_GLOBAL__N_15ShapeE = internal {{.*}}, !type [[SHAPE_AP:![0-9]+]], !type [[SHAPE_VMP:![0-9]+]]{{$}}

// CHECK-LABEL: define {{.*}}i32 @_Z8callAnonv(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata [[SHAPE:![0-9]+]])
// CHECK-NOT: __cfi_slowpath
// CHECK: call void @llvm.ubsantrap(i8 2)
// CHECK-NOT: __cfi_slowpath
// CHECK: ret i32
int callAnon() { return gShape->area(); }

// An external class keeps its string id; under cross-DSO CFI a failed
// inline test asks the owning library through __cfi_slowpath.
// CHECK-LABEL: define {{.*}}i32 @_Z7callExtP3Ext(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata !"_ZTS3Ext")
// XDSO: call void @__cfi_slowpath(i64 -1936286966671098618, ptr
// ONE: call void @llvm.ubsantrap(i8 2)
// CHECK: ret i32
int callExt(Ext *e) { return e->f(); }

void make() { gShape = new Shape; }

// CHECK-DAG: [[SHAPE_AP]] = !{i64 16, [[SHAPE]]}
// CHECK-DAG: [[SHAPE]] = distinct !{}
// CHECK-DAG: [[SHAPE_VMP]] = !{i64 16, [[SHAPE_VMP_ID:![0-9]+]]}
// CHECK-DAG: [[SHAPE_VMP_ID]] = distinct !{}
