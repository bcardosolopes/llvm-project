// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -fclangir-debug-info-at-cirgen \
// RUN:   -fcxx-exceptions -fexceptions -debug-info-kind=limited -emit-llvm %s \
// RUN:   -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 \
// RUN:   -fcxx-exceptions -fexceptions -debug-info-kind=limited -emit-llvm %s \
// RUN:   -o - | FileCheck %s

// When CIRGen describes the debug information, the functions the lowering
// makes (the TLS wrapper and initializer, the terminate handler) are in the
// unit's one compile unit, as in classic CodeGen. They were in a second
// compile unit, which listed the globals again.

struct G { G(); ~G(); int v; };
thread_local G tls;
int g1 = 1;
struct S { S(); ~S(); };
void may_throw();
int use() { return tls.v + g1; }
void f() noexcept { S s; may_throw(); }

// CHECK: !llvm.dbg.cu = !{![[CU:[0-9]+]]}
// CHECK: ![[CU]] = distinct !DICompileUnit(
// CHECK-NOT: !DICompileUnit(
