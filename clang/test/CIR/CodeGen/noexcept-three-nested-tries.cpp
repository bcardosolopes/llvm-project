// In a noexcept function, an exception that the inner tries of three do not
// catch reaches the outermost try's handler, as in classic codegen. It must
// not terminate at the middle try: an enclosing try's catch scope comes
// before the function's terminate scope.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-ogcg.ll
// RUN: FileCheck --input-file=%t-ogcg.ll %s

void thr();
void use(int);

void threeDeep() noexcept {
  try {
    try {
      try { thr(); } catch (long) {}
    } catch (char) {}
  } catch (int) { use(1); }
}

// The innermost landing pad lists every handler of the three tries, and the
// function's terminate pad comes after them.
// CHECK-LABEL: define {{.*}}@_Z9threeDeepv(
// CHECK: landingpad { ptr, i32 }
// CHECK-NEXT: catch ptr @_ZTIl
// CHECK-NEXT: catch ptr @_ZTIc
// CHECK-NEXT: catch ptr @_ZTIi
// CHECK-NEXT: catch ptr null
// CHECK: {{call|invoke}} void @_Z3usei(i32 noundef 1)
// CHECK: {{^}$}}
