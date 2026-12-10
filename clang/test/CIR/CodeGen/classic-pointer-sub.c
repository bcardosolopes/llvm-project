// -fclangir-classic-pointer-sub widens the index of `pointer - integer` to
// the pointer's index width before negating it, as classic CodeGen does.
// Without it ClangIR negates in the index's own type and widens afterwards,
// which turns `p - u` into `p + (2^32 - u)`-sized garbage for an unsigned `u`
// of 2^31 or more, and keeps the widening from folding into the load.

// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -fclangir-classic-pointer-sub -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefix=FIX
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=DEFAULT
// RUN: %clang_cc1 -triple aarch64-linux-android30 -O1 -disable-llvm-passes \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=OGCG

char *sub_unsigned(char *p, unsigned u) { return p - u; }
// FIX-LABEL: define {{.*}} @sub_unsigned(
// FIX: %[[W:.*]] = zext i32 %{{.*}} to i64
// FIX: %[[N:.*]] = sub i64 0, %[[W]]
// FIX: getelementptr inbounds i8, ptr %{{.*}}, i64 %[[N]]
// DEFAULT-LABEL: define {{.*}} @sub_unsigned(
// DEFAULT: %[[N:.*]] = sub {{.*}}i32 0, %{{.*}}
// DEFAULT: sext i32 %[[N]] to i64
// OGCG-LABEL: define {{.*}} @sub_unsigned(
// OGCG: %[[W:.*]] = zext i32 %{{.*}} to i64
// OGCG: sub i64 0, %[[W]]

int *sub_loaded(int *p, const int *q) { return p - *q; }
// FIX-LABEL: define {{.*}} @sub_loaded(
// FIX: %[[L:.*]] = load i32, ptr
// FIX: %[[W:.*]] = sext i32 %[[L]] to i64
// FIX: %[[N:.*]] = sub i64 0, %[[W]]
// FIX: getelementptr inbounds i32, ptr %{{.*}}, i64 %[[N]]
// OGCG-LABEL: define {{.*}} @sub_loaded(
// OGCG: %[[W:.*]] = sext i32 %{{.*}} to i64
// OGCG: sub i64 0, %[[W]]

// A 64-bit index needs no widening and is negated as before.
char *sub_long(char *p, long n) { return p - n; }
// FIX-LABEL: define {{.*}} @sub_long(
// FIX-NOT: ext
// FIX: sub i64 0, %{{.*}}
