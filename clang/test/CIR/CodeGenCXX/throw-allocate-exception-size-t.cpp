// `__cxa_allocate_exception(size_t)`: the lowering declares and calls it
// with a pointer-wide size, as classic CodeGen does (i32 on armv7, i64 on
// aarch64), whether or not the unit declares the function itself. A unit
// that declares it (as <cxxabi.h> does) gives the declaration that type; a
// call of another width is invalid IR, which -cir-lower-verify reports.

// RUN: %clang_cc1 -std=c++20 -triple armv7-unknown-linux-androideabi29 -fcxx-exceptions -fexceptions -fclangir -emit-llvm -mllvm -cir-lower-verify %s -o %t.arm.ll
// RUN: %clang_cc1 -std=c++20 -triple armv7-unknown-linux-androideabi29 -fcxx-exceptions -fexceptions -fclangir -emit-llvm -mllvm -cir-lower-verify -DDECLARE %s -o %t.arm-decl.ll
// RUN: %clang_cc1 -std=c++20 -triple aarch64-unknown-linux-android29 -fcxx-exceptions -fexceptions -fclangir -emit-llvm -mllvm -cir-lower-verify %s -o %t.a64.ll
// RUN: %clang_cc1 -std=c++20 -triple aarch64-unknown-linux-android29 -fcxx-exceptions -fexceptions -fclangir -emit-llvm -mllvm -cir-lower-verify -DDECLARE %s -o %t.a64-decl.ll
// RUN: FileCheck --check-prefix=ARM --input-file=%t.arm.ll %s
// RUN: FileCheck --check-prefix=ARM --input-file=%t.arm-decl.ll %s
// RUN: FileCheck --check-prefix=ARM-DECLARATION --input-file=%t.arm.ll %s
// RUN: FileCheck --check-prefix=ARM-DECLARATION --input-file=%t.arm-decl.ll %s
// RUN: FileCheck --check-prefix=A64 --input-file=%t.a64.ll %s
// RUN: FileCheck --check-prefix=A64 --input-file=%t.a64-decl.ll %s
// RUN: FileCheck --check-prefix=A64-DECLARATION --input-file=%t.a64.ll %s
// RUN: FileCheck --check-prefix=A64-DECLARATION --input-file=%t.a64-decl.ll %s

// Classic CodeGen, for the same widths.
// RUN: %clang_cc1 -std=c++20 -triple armv7-unknown-linux-androideabi29 -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.arm-classic.ll
// RUN: FileCheck --check-prefix=ARM --input-file=%t.arm-classic.ll %s
// RUN: FileCheck --check-prefix=ARM-DECLARATION --input-file=%t.arm-classic.ll %s
// RUN: %clang_cc1 -std=c++20 -triple aarch64-unknown-linux-android29 -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.a64-classic.ll
// RUN: FileCheck --check-prefix=A64 --input-file=%t.a64-classic.ll %s
// RUN: FileCheck --check-prefix=A64-DECLARATION --input-file=%t.a64-classic.ll %s

#ifdef DECLARE
typedef __SIZE_TYPE__ size_t;
extern "C" void *__cxa_allocate_exception(size_t) noexcept;
void *allocateDirectly() { return __cxa_allocate_exception(16); }
#endif

struct E {
  long long a, b;
};

void throwInt() { throw 1; }
void throwRecord() { throw E{1, 2}; }

// ARM-LABEL: define {{.*}}@_Z8throwIntv(
// ARM: call ptr @__cxa_allocate_exception(i32 4)
// ARM-LABEL: define {{.*}}@_Z11throwRecordv(
// ARM: call ptr @__cxa_allocate_exception(i32 16)

// ARM-DECLARATION: {{^}}declare ptr @__cxa_allocate_exception(i32{{( noundef)?}})
// ARM-DECLARATION-NOT: __cxa_allocate_exception(i64

// A64-LABEL: define {{.*}}@_Z8throwIntv(
// A64: call ptr @__cxa_allocate_exception(i64 4)
// A64-LABEL: define {{.*}}@_Z11throwRecordv(
// A64: call ptr @__cxa_allocate_exception(i64 16)

// A64-DECLARATION: {{^}}declare ptr @__cxa_allocate_exception(i64{{( noundef)?}})
