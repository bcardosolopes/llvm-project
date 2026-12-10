// A second handler for a type that an earlier handler already catches cannot
// match, but it keeps its region and its entry in the handler types, so the
// types stay aligned with the regions. ClangIR used to drop the entry, and
// the compile crashed in LowerToLLVM on the misplaced handler. The landing
// pad lists each type once, as in classic codegen.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes -w %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -emit-llvm \
// RUN:   -disable-llvm-passes -w %s -o %t-ogcg.ll
// RUN: FileCheck --input-file=%t-ogcg.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-cir -w %s -o - \
// RUN:   | FileCheck %s --check-prefix=CIR

void use(int);

int sameType(int k) {
  try {
    use(k);
  } catch (const int &e) {
    return 10 + e;
  } catch (int e) {
    return 20 + e;
  }
  return 0;
}

int nested(int k) {
  try {
    try { use(k); } catch (const int &) { return 1; } catch (int) { return 2; }
  } catch (...) {
    return 3;
  }
  return 0;
}

// Without crashing, master sent the catch-all to the repeated handler.
int withCatchAll(int k) {
  try {
    use(k);
  } catch (int) {
    return 1;
  } catch (int) {
    return 2;
  } catch (...) {
    return 3;
  }
  return 0;
}

// In a noexcept function, the terminate catch-all went to it too.
int inNoexcept(int k) noexcept {
  try {
    use(k);
  } catch (int) {
    return 1;
  } catch (const int &) {
    return 2;
  }
  return 0;
}

// CHECK-LABEL: define {{.*}}@_Z8sameTypei(
// CHECK: landingpad { ptr, i32 }
// CHECK-NEXT: catch ptr @_ZTIi
// CHECK-NOT: catch ptr
// CHECK: {{^}$}}

// CHECK-LABEL: define {{.*}}@_Z6nestedi(
// CHECK: landingpad { ptr, i32 }
// CHECK-NEXT: catch ptr @_ZTIi
// CHECK-NEXT: catch ptr null

// CIR-LABEL: cir.func {{.*}}@_Z12withCatchAlli(
// CIR: } catch [type #cir.global_view<@_ZTIi>
// CIR: cir.const #cir.int<1>
// CIR: } catch [type #cir.global_view<@_ZTIi>
// CIR: cir.const #cir.int<2>
// CIR: } catch all {
// CIR: cir.const #cir.int<3>

// CIR-LABEL: cir.func {{.*}}@_Z10inNoexcepti(
// CIR: } catch [type #cir.global_view<@_ZTIi>
// CIR: } catch [type #cir.global_view<@_ZTIi>
// CIR: } catch all {
// CIR-NEXT: cir.catch_param
// CIR-NEXT: cir.call @_ZSt9terminatev()
