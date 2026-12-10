// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O2 \
// RUN:   -emit-llvm %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -O2 -emit-llvm %s \
// RUN:   -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O2 \
// RUN:   -mllvm -cir-fix-coerced-alignment=false -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=OFF
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fclangir -O2 \
// RUN:   -mllvm -cir-fix-coerced-alignment=false \
// RUN:   -mllvm -cir-report-coerced-alignment -emit-llvm %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=REPORT
// REPORT: CIRALIGN{{.}}align{{.}}packed_member{{.}}loc({{.*}}){{.}}0{{.}}2{{.}}
// REPORT: CIRALIGN{{.}}align{{.}}member{{.}}loc({{.*}}){{.}}0{{.}}4{{.}}
//
// The load CallConvLowering makes to pass a member of a record behind a
// pointer by value claims the member's own alignment, as classic CodeGen's
// does. With -cir-fix-coerced-alignment=false, the load has no alignment and
// claims the coerced type's: 8 bytes, at an address that `#pragma pack(2)`
// leaves 2 mod 4.

#pragma pack(push, 2)
struct S { int a, b; };
struct O { short x; struct S s; };
#pragma pack(pop)
void take_s(struct S);

void packed_member(struct O *o) { take_s(o->s); }
// CHECK-LABEL: @packed_member(
// CHECK: load i64, ptr %{{.*}}, align 2
// CHECK: call void @take_s(i64
// OFF-LABEL: @packed_member(
// OFF: load i64, ptr %{{.*}}, align 8

struct T { int a, b; };
struct U { int x; struct T t; };
void take_t(struct T);

void member(struct U *u) { take_t(u->t); }
// CHECK-LABEL: @member(
// CHECK: load i64, ptr %{{.*}}, align 4
// CHECK: call void @take_t(i64
// OFF-LABEL: @member(
// OFF: load i64, ptr %{{.*}}, align 8
