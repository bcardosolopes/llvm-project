// CFI checks honour the per-function sanitizer set: a function the
// ignorelist names (fun:), a function defined in an ignorelisted file
// (src:) and a function with no_sanitize get no check, in ClangIR as in
// classic codegen. A class the ignorelist names (type:) is not checked.

// RUN: split-file %s %t
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall,cfi-nvcall,cfi-mfcall \
// RUN:   -fsanitize=cfi-derived-cast,cfi-unrelated-cast,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-nvcall,cfi-mfcall \
// RUN:   -fsanitize-trap=cfi-derived-cast,cfi-unrelated-cast,cfi-icall \
// RUN:   -fsanitize-ignorelist=%t/ignorelist.txt -I %t -emit-llvm \
// RUN:   -o - %t/main.cpp | FileCheck %t/main.cpp
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall,cfi-nvcall,cfi-mfcall \
// RUN:   -fsanitize=cfi-derived-cast,cfi-unrelated-cast,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-nvcall,cfi-mfcall \
// RUN:   -fsanitize-trap=cfi-derived-cast,cfi-unrelated-cast,cfi-icall \
// RUN:   -fsanitize-ignorelist=%t/ignorelist.txt -I %t -fclangir \
// RUN:   -emit-llvm -o - %t/main.cpp | FileCheck %t/main.cpp

// The same checks under cross-DSO CFI, the Android configuration:
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fsanitize=cfi-vcall,cfi-icall -fsanitize-trap=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-cfi-cross-dso -fsanitize-ignorelist=%t/ignorelist.txt \
// RUN:   -I %t -emit-llvm -o - %t/main.cpp \
// RUN:   | FileCheck %t/main.cpp --check-prefix=XDSO
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fsanitize=cfi-vcall,cfi-icall -fsanitize-trap=cfi-vcall,cfi-icall \
// RUN:   -fsanitize-cfi-cross-dso -fsanitize-ignorelist=%t/ignorelist.txt \
// RUN:   -I %t -fclangir -emit-llvm -o - %t/main.cpp \
// RUN:   | FileCheck %t/main.cpp --check-prefix=XDSO

//--- ignorelist.txt
[cfi-vcall]
src:*ignored.h
fun:_Z10funIgnoredP1A
type:TypeIgnored
[cfi-nvcall]
src:*ignored.h
fun:_Z10funIgnoredP1A
[cfi-mfcall]
src:*ignored.h
fun:_Z10funIgnoredP1A
[cfi-derived-cast]
src:*ignored.h
fun:_Z10funIgnoredP1A
[cfi-unrelated-cast]
src:*ignored.h
fun:_Z10funIgnoredP1A
[cfi-icall]
src:*ignored.h
fun:_Z10funIgnoredP1A

//--- defs.h
struct A {
  virtual int v() const;
  int nv() const;
  int x;
};
struct B : A {
  int y;
};
struct TypeIgnored {
  virtual int t() const;
};
typedef int (A::*MFP)() const;
extern int (*gfp)(int);

#define ALL_CHECKS(a, p, raw)                                                \
  ((a)->v() + (a)->nv() + ((a)->*(p))() + static_cast<B *>(a)->y +            \
   static_cast<A *>(raw)->x + gfp(1))

//--- ignored.h
#include "defs.h"
int srcIgnored(A *a, MFP p, void *raw) { return ALL_CHECKS(a, p, raw); }

//--- main.cpp
#include "ignored.h"

// srcIgnored, defined in the ignorelisted header, comes first.
// CHECK-LABEL: define {{.*}}@_Z10srcIgnoredP1AMS_KFivEPv(
// CHECK-NOT: llvm.type.test
// CHECK-NOT: ubsantrap
// CHECK: ret i32
// XDSO-LABEL: define {{.*}}@_Z10srcIgnoredP1AMS_KFivEPv(
// XDSO-NOT: __cfi_slowpath
// XDSO: ret i32

// Control: every check is emitted.
// CHECK-LABEL: define {{.*}}@_Z7checkedP1AMS_KFivEPv(
// CHECK-COUNT-7: call i1 @llvm.type.test(
// CHECK: ret i32
// XDSO-LABEL: define {{.*}}@_Z7checkedP1AMS_KFivEPv(
// XDSO: call i1 @llvm.type.test(ptr %{{.*}}, metadata !"_ZTS1A")
// XDSO: call void @__cfi_slowpath(
// XDSO: ret i32
int checked(A *a, MFP p, void *raw) { return ALL_CHECKS(a, p, raw); }

// CHECK-LABEL: define {{.*}}@_Z10funIgnoredP1A(
// CHECK-NOT: llvm.type.test
// CHECK-NOT: ubsantrap
// CHECK: ret i32
// XDSO-LABEL: define {{.*}}@_Z10funIgnoredP1A(
// XDSO-NOT: __cfi_slowpath
// XDSO: ret i32
int funIgnored(A *a) { return ALL_CHECKS(a, &A::nv, a); }

// CHECK-LABEL: define {{.*}}@_Z11attrIgnoredP1AMS_KFivEPv(
// CHECK-NOT: llvm.type.test
// CHECK: ret i32
// XDSO-LABEL: define {{.*}}@_Z11attrIgnoredP1AMS_KFivEPv(
// XDSO-NOT: __cfi_slowpath
// XDSO: ret i32
__attribute__((no_sanitize("cfi"))) int attrIgnored(A *a, MFP p, void *raw) {
  return ALL_CHECKS(a, p, raw);
}

// Only the vcall check is off; the type is named, so the other checks stay.
// CHECK-LABEL: define {{.*}}@_Z16vcallAttrIgnoredP1A(
// CHECK-NOT: metadata !"_ZTS1A"
// CHECK: ret i32
__attribute__((no_sanitize("cfi-vcall"))) int vcallAttrIgnored(A *a) {
  return a->v();
}

// CHECK-LABEL: define {{.*}}@_Z11typeIgnoredP11TypeIgnored(
// CHECK-NOT: llvm.type.test
// CHECK: ret i32
// XDSO-LABEL: define {{.*}}@_Z11typeIgnoredP11TypeIgnored(
// XDSO-NOT: __cfi_slowpath
// XDSO: ret i32
int typeIgnored(TypeIgnored *t) { return t->t(); }
