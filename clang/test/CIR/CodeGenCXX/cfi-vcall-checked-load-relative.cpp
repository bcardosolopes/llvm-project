// With whole-program vtables, a virtual call on a class with hidden LTO
// visibility is checked in trap mode with a type-checked load, as in
// classic codegen: llvm.type.checked.load.relative for relative vtables,
// llvm.type.checked.load for absolute ones. A failed check traps in this
// DSO, with or without cross-DSO CFI; it never takes the slow path.

// Relative vtables, single DSO:
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fwhole-program-vtables -fexperimental-relative-c++-abi-vtables \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,REL \
// RUN:     --implicit-check-not=__cfi_slowpath
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fwhole-program-vtables -fexperimental-relative-c++-abi-vtables \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fclangir -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,REL \
// RUN:     --implicit-check-not=__cfi_slowpath

// Relative vtables, cross-DSO (the Android configuration):
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fwhole-program-vtables -fexperimental-relative-c++-abi-vtables \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,REL \
// RUN:     --implicit-check-not=__cfi_slowpath
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fwhole-program-vtables -fexperimental-relative-c++-abi-vtables \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall -fsanitize-trap=cfi-vcall \
// RUN:   -fsanitize-cfi-cross-dso -fclangir -emit-llvm -o - %s \
// RUN:   | FileCheck %s --check-prefixes=CHECK,REL \
// RUN:     --implicit-check-not=__cfi_slowpath

// Absolute vtables, cross-DSO:
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fwhole-program-vtables -fvisibility=hidden -fsanitize=cfi-vcall \
// RUN:   -fsanitize-trap=cfi-vcall -fsanitize-cfi-cross-dso -emit-llvm \
// RUN:   -o - %s | FileCheck %s --check-prefixes=CHECK,ABS \
// RUN:     --implicit-check-not=__cfi_slowpath
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fwhole-program-vtables -fvisibility=hidden -fsanitize=cfi-vcall \
// RUN:   -fsanitize-trap=cfi-vcall -fsanitize-cfi-cross-dso -fclangir \
// RUN:   -emit-llvm -o - %s | FileCheck %s --check-prefixes=CHECK,ABS \
// RUN:     --implicit-check-not=__cfi_slowpath

struct S {
  virtual void f();
  virtual int g(int);
};

// CHECK-LABEL: define {{.*}} @_Z5firstP1S(
// REL:        [[L:%.*]] = call { ptr, i1 } @llvm.type.checked.load.relative(ptr [[VT:%[^,]+]], i32 0, metadata !"_ZTS1S")
// ABS:        [[L:%.*]] = call { ptr, i1 } @llvm.type.checked.load(ptr [[VT:%[^,]+]], i32 0, metadata !"_ZTS1S")
// CHECK-NEXT: [[OK:%.*]] = extractvalue { ptr, i1 } [[L]], 1
// CHECK-NEXT: br i1 [[OK]], label %[[CONT:[a-z0-9._]+]], label %[[TRAP:[a-z0-9._]+]]
// CHECK:      [[TRAP]]:
// CHECK-NEXT: call void @llvm.ubsantrap(i8 2)
// CHECK-NEXT: unreachable
// CHECK:      [[CONT]]:
// CHECK-NEXT: [[FN:%.*]] = extractvalue { ptr, i1 } [[L]], 0
// CHECK-NEXT: call void [[FN]](ptr
void first(S *s) { s->f(); }

// CHECK-LABEL: define {{.*}} @_Z6secondP1S(
// REL:        [[L:%.*]] = call { ptr, i1 } @llvm.type.checked.load.relative(ptr [[VT:%[^,]+]], i32 4, metadata !"_ZTS1S")
// ABS:        [[L:%.*]] = call { ptr, i1 } @llvm.type.checked.load(ptr [[VT:%[^,]+]], i32 8, metadata !"_ZTS1S")
// CHECK-NEXT: [[OK:%.*]] = extractvalue { ptr, i1 } [[L]], 1
// CHECK-NEXT: br i1 [[OK]], label %[[CONT:[a-z0-9._]+]], label %[[TRAP:[a-z0-9._]+]]
// CHECK:      [[TRAP]]:
// CHECK-NEXT: call void @llvm.ubsantrap(i8 2)
// CHECK:      [[CONT]]:
// CHECK-NEXT: [[FN:%.*]] = extractvalue { ptr, i1 } [[L]], 0
// CHECK-NEXT: call noundef i32 [[FN]](ptr {{.*}}, i32 noundef 7)
int second(S *s) { return s->g(7); }
