// The instructions of a CFI check carry the call's debug location, a CFI
// trap sits in the artificial `__clang_trap_msg$...` frame inlined at the
// check, and CFI traps share one block per function only when
// -fsanitize-merge asks for it, and __cfi_check_fail shares trap blocks the
// same way: in ClangIR as in classic codegen.

// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fsanitize=cfi-vcall,cfi-icall -fsanitize-trap=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-cfi-cross-dso -debug-info-kind=line-tables-only -O2 \
// RUN:   -disable-llvm-passes -emit-llvm -o - %s | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fsanitize=cfi-vcall,cfi-icall -fsanitize-trap=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-cfi-cross-dso -debug-info-kind=line-tables-only -O2 \
// RUN:   -disable-llvm-passes -fclangir -emit-llvm -o - %s | FileCheck %s

// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fsanitize=cfi-vcall,cfi-icall -fsanitize-trap=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-cfi-cross-dso -O2 -disable-llvm-passes -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefix=XDSOFAIL
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fsanitize=cfi-vcall,cfi-icall -fsanitize-trap=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-cfi-cross-dso -O2 -disable-llvm-passes -fclangir \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=XDSOFAIL

// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-icall -O2 -disable-llvm-passes \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=NOMERGE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-icall -O2 -disable-llvm-passes \
// RUN:   -fclangir -emit-llvm -o - %s | FileCheck %s --check-prefix=NOMERGE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-merge=cfi-vcall,cfi-icall -O2 -disable-llvm-passes \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefix=MERGE
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-merge=cfi-vcall,cfi-icall -O2 -disable-llvm-passes \
// RUN:   -fclangir -emit-llvm -o - %s | FileCheck %s --check-prefix=MERGE

namespace {
struct Anon {
  virtual int f() const;
};
int Anon::f() const { return 1; }
} // namespace
struct Ext {
  virtual int g() const;
};
Anon *ga;
int (*gfp)(int);

// CHECK-LABEL: define {{.*}}@_Z5vcallP3Ext(
// CHECK: call i1 @llvm.type.test({{.*}}!dbg [[VLOC:![0-9]+]]
// CHECK: call void @__cfi_slowpath({{.*}}!dbg [[VLOC]]
// CHECK: call {{.*}} %{{.*}}(ptr {{.*}}!dbg [[VLOC]]
int vcall(Ext *e) { return e->g(); }

// CHECK-LABEL: define {{.*}}@_Z5icalli(
// CHECK: call i1 @llvm.type.test({{.*}}!dbg [[ILOC:![0-9]+]]
// CHECK: call void @__cfi_slowpath({{.*}}!dbg [[ILOC]]
int icall(int v) { return gfp(v); }

// CHECK-LABEL: define {{.*}}@_Z8anonCallv(
// CHECK: call i1 @llvm.type.test({{.*}}!dbg [[ALOC:![0-9]+]]
// CHECK: call void @llvm.ubsantrap(i8 2) {{.*}}, !dbg [[TLOC:![0-9]+]]
int anonCall() { return ga->f(); }

// NOMERGE-LABEL: define {{.*}}@_Z4manyP3Ext(
// NOMERGE-COUNT-4: call void @llvm.ubsantrap(i8 2)
// NOMERGE-NOT: ubsantrap
// NOMERGE: ret i32
// MERGE-LABEL: define {{.*}}@_Z4manyP3Ext(
// MERGE: call void @llvm.ubsantrap(i8 2)
// MERGE-NOT: ubsantrap
// MERGE: ret i32
int many(Ext *e) { return e->g() + e->g() + gfp(1) + gfp(2); }

void make() { ga = new Anon; }

// __cfi_check_fail keeps one trap block per handler: the null check gets its
// own trap, the vcall trap is a new block (it may not merge), and the
// disabled kinds 1-3 reuse it; icall (kind 4) gets its own.
// XDSOFAIL-LABEL: define {{.*}}@__cfi_check_fail(
// XDSOFAIL: br i1 %{{.*}}, label %[[C0:[^,]+]], label %[[NULLTRAP:[^,]+]]
// XDSOFAIL: [[NULLTRAP]]:
// XDSOFAIL-NEXT: call void @llvm.ubsantrap(i8 2)
// XDSOFAIL: icmp ne i8 %{{.*}}, 0
// XDSOFAIL-NEXT: br i1 %{{.*}}, label %{{.*}}, label %[[KTRAP:[^,]+]]
// XDSOFAIL: icmp ne i8 %{{.*}}, 1
// XDSOFAIL-NEXT: br i1 %{{.*}}, label %{{.*}}, label %[[KTRAP]],
// XDSOFAIL: icmp ne i8 %{{.*}}, 3
// XDSOFAIL-NEXT: br i1 %{{.*}}, label %{{.*}}, label %[[KTRAP]],
// XDSOFAIL: icmp ne i8 %{{.*}}, 4
// XDSOFAIL-NEXT: br i1 %{{.*}}, label %{{.*}}, label %[[ITRAP:[^,]+]]
// XDSOFAIL-NOT: label %[[NULLTRAP]]

// CHECK-DAG: [[VLOC]] = !DILocation(line: 60, column: 31,
// CHECK-DAG: [[ILOC]] = !DILocation(line: 65, column: 27,
// CHECK-DAG: [[ALOC]] = !DILocation(line: 70, column: 29,
// CHECK-DAG: [[TLOC]] = !DILocation(line: 0, scope: [[TRAPSP:![0-9]+]], inlinedAt: [[ALOC]])
// CHECK-DAG: [[TRAPSP]] = distinct !DISubprogram(name: "__clang_trap_msg$Undefined Behavior Sanitizer$Control flow integrity check failed", {{.*}}flags: DIFlagArtificial, spFlags: DISPFlagDefinition
