// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -std=c++20 -emit-llvm %s -o - | FileCheck %s --check-prefix=A64
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -std=c++20 -fclangir -emit-llvm %s -o - | FileCheck %s --check-prefix=ARM
// RUN: %clang_cc1 -triple armv7-none-linux-androideabi29 -std=c++20 -emit-llvm %s -o - | FileCheck %s --check-prefix=ARM
//
// An array of empty C++ records is not an empty field, even with
// [[no_unique_address]], so a record holding one is passed and returned as
// classic clang does: not ignored as empty.

struct E {};
struct NE16 { [[no_unique_address]] E e[16]; };
struct NA3 { [[no_unique_address]] E e[3]; };

// A64-LABEL: define {{.*}}void @_Z6take164NE16i([2 x i64] %{{.*}}, i32 noundef %
// ARM-LABEL: define {{.*}}void @_Z6take164NE16i([4 x i32] %{{.*}}, i32 noundef %
void take16(NE16, int) {}

// A64-LABEL: define {{.*}}i24 @_Z4get3v()
// ARM-LABEL: define {{.*}}i32 @_Z4get3v()
NA3 get3() { return {}; }
