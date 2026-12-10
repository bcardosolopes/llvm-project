// Verifies `cir-link` + `CallConvLowering` + CIR inliners localize differing
// `-fclang-abi-compat=` (`cir.clang_abi_compat`) settings per function:
// 1. x86-64 `<1 x long long>` MMX vs SSE (`Ver3_8` vs `Latest`)
// 2. x86-64 256-bit `<2 x __int128>` register vs memory (`Ver9` vs `Latest`)
// 3. x86-64 >128-bit AVX-base C++ record return (`Ver20` vs `Latest`)
// 4. ARM32 empty-record argument (`Ver19` vs `Latest`)
// 5. Uniform links strip redundant per-function attrs; pre-ABI inliners block
//    cross-compat inlining; malformed values are refused.
//
// RUN: rm -rf %t && split-file %s %t
//
// --- x86-64 (-mavx): mix -fclang-abi-compat=3.8, 9, 20, and Latest ---
// RUN: %clang --target=x86_64-unknown-linux-gnu -mavx -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -fclang-abi-compat=3.8 -mllvm -cir-record-layout-facts %t/v38.cpp -o %t/v38.cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -mavx -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -fclang-abi-compat=9 -mllvm -cir-record-layout-facts %t/v9.cpp -o %t/v9.cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -mavx -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -fclang-abi-compat=20 -mllvm -cir-record-layout-facts %t/v20.cpp -o %t/v20.cir
// RUN: %clang --target=x86_64-unknown-linux-gnu -mavx -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -mllvm -cir-record-layout-facts %t/latest.cpp -o %t/latest.cir
// RUN: cir-link %t/v38.cir %t/v9.cir %t/v20.cir %t/latest.cir -o %t/x86_linked.cir
// RUN: FileCheck --input-file=%t/x86_linked.cir %s --check-prefix=X86-LINK
// RUN: cir-translate --cir-to-llvmir %t/x86_linked.cir -o %t/x86_linked.ll
// RUN: FileCheck --input-file=%t/x86_linked.ll %s --check-prefix=X86-LLVM --implicit-check-not=cir.clang_abi_compat
//
// Pre-ABI inliners must block cross-compat inlining:
// RUN: cir-opt --cir-inline %t/x86_linked.cir -o %t/x86_inl.cir
// RUN: FileCheck --input-file=%t/x86_inl.cir %s --check-prefix=NOINLINE
// RUN: cir-opt --pass-pipeline='builtin.module(cir.func(cir-structured-mem2reg),cir-structured-inline{policy=all})' \
// RUN:   %t/x86_linked.cir -o %t/x86_sinl.cir
// RUN: FileCheck --input-file=%t/x86_sinl.cir %s --check-prefix=NOINLINE
//
// Uniform link keeps module attr and strips per-function attrs (byte identity):
// RUN: %clang --target=x86_64-unknown-linux-gnu -mavx -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -fclang-abi-compat=9 -mllvm -cir-record-layout-facts %t/v9_b.cpp -o %t/v9_b.cir
// RUN: cir-link %t/v9.cir %t/v9_b.cir -o %t/same_v9.cir
// RUN: FileCheck --input-file=%t/same_v9.cir %s --check-prefix=SAME
//
// 2-stage incremental link preserves earlier per-function compat marks:
// RUN: cir-link %t/x86_linked.cir %t/v9_b.cir -o %t/x86_2stage.cir
// RUN: cir-translate --cir-to-llvmir %t/x86_2stage.cir -o %t/x86_2stage.ll
// RUN: FileCheck --input-file=%t/x86_2stage.ll %s --check-prefix=X86-LLVM
//
// --- ARM32: mix -fclang-abi-compat=19 and Latest (empty record arg) ---
// RUN: %clang --target=armv7a-unknown-linux-androideabi -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -fclang-abi-compat=19 -mllvm -cir-record-layout-facts %t/arm19.cpp -o %t/arm19.cir
// RUN: %clang --target=armv7a-unknown-linux-androideabi -O1 -fclangir -Xclang -emit-cir \
// RUN:   -S -mllvm -cir-record-layout-facts %t/armlatest.cpp -o %t/armlatest.cir
// RUN: cir-link %t/arm19.cir %t/armlatest.cir -o %t/arm_linked.cir
// RUN: cir-translate --cir-to-llvmir %t/arm_linked.cir -o %t/arm_linked.ll
// RUN: FileCheck --input-file=%t/arm_linked.ll %s --check-prefix=ARM-LLVM
//
// Malformed `cir.clang_abi_compat` is refused:
// RUN: sed -E 's/cir\.clang_abi_compat = [0-9]+ : i32/cir.clang_abi_compat = "bad"/' %t/v9.cir > %t/bad.cir
// RUN: not cir-link %t/latest.cir %t/bad.cir -o %t/err.cir 2>&1 | FileCheck %s --check-prefix=ERR-BAD
// ERR-BAD: error: module attribute 'cir.clang_abi_compat' is "bad" here but (absent) in earlier inputs, and there is no rule for merging it

//--- v38.cpp
typedef long long v1ll __attribute__((vector_size(8)));
extern "C" long long take_mmx_v38(v1ll v) { return v[0]; }

//--- v9.cpp
typedef __int128 v2i128 __attribute__((vector_size(32)));
extern "C" long long take_i128_v9(v2i128 v) { return (long long)v[0] + (long long)v[1]; }
extern "C" __attribute__((always_inline)) inline int v9_inc(int x) {
  return x + 1;
}

//--- v9_b.cpp
extern "C" int v9_other(int x) { return x + 2; }

//--- v20.cpp
typedef double v2d __attribute__((vector_size(16)));
struct B1 {
  v2d a;
};
struct B2 {
  v2d b;
};
struct Derived : B1, B2 {};
Derived ret_derived_v20(double x) {
  Derived d;
  d.a = (v2d){x, x + 1.0};
  d.b = (v2d){x + 2.0, x + 3.0};
  return d;
}

//--- latest.cpp
typedef long long v1ll __attribute__((vector_size(8)));
typedef __int128 v2i128 __attribute__((vector_size(32)));
typedef double v2d __attribute__((vector_size(16)));
struct B1 {
  v2d a;
};
struct B2 {
  v2d b;
};
struct Derived : B1, B2 {};
extern "C" int v9_inc(int x);
extern "C" long long take_mmx_latest(v1ll v) { return v[0]; }
extern "C" long long take_i128_latest(v2i128 v) { return (long long)v[0] + (long long)v[1]; }
Derived ret_derived_latest(double x) {
  Derived d;
  d.a = (v2d){x, x + 1.0};
  d.b = (v2d){x + 2.0, x + 3.0};
  return d;
}
extern "C" int latest_calls_v9_inc(int x) { return v9_inc(x); }

//--- arm19.cpp
struct Empty {};
extern "C" int arm_empty_v19(Empty e, int x) { return x + 1; }

//--- armlatest.cpp
struct Empty {};
extern "C" int arm_empty_latest(Empty e, int x) { return x + 2; }

// Disagreement removes module-level `cir.clang_abi_compat` and keeps per-fn attrs:
// X86-LINK-NOT: cir.clang_abi_compat =
// X86-LINK: module
// X86-LINK-DAG: cir.func{{.*}}@take_mmx_v38{{.*}}cir.clang_abi_compat =
// X86-LINK-DAG: cir.func{{.*}}@take_i128_v9{{.*}}cir.clang_abi_compat =
// X86-LINK-DAG: cir.func{{.*}}@_Z15ret_derived_v20d{{.*}}cir.clang_abi_compat =

// Uniform link strips per-function attrs:
// SAME: module {{.*}}cir.clang_abi_compat =
// SAME-NOT: cir.func{{.*}}cir.clang_abi_compat

// Pre-ABI inliners keep the call across differing compat:
// NOINLINE-LABEL: cir.func dso_local @latest_calls_v9_inc
// NOINLINE: cir.call @v9_inc

// x86-64 LLVM IR ABI verification (all 3 x86-64 rules visibly differ in one module!):
// 1) MMX `<1 x long long>`: Ver3_8 -> INTEGER `i64`; Latest -> SSE `double`
// X86-LLVM-DAG: define dso_local i64 @take_mmx_v38(i64
// X86-LLVM-DAG: define dso_local i64 @take_mmx_latest(double
// 2) 256-bit `<2 x __int128>`: Ver9 -> register `<2 x i128>`; Latest -> `byval` memory
// X86-LLVM-DAG: define dso_local i64 @take_i128_v9(<2 x i128>
// X86-LLVM-DAG: define dso_local i64 @take_i128_latest(ptr {{.*}}byval(<2 x i128>)
// 3) >128-bit multi-base C++ record: Ver20 -> register; Latest -> `sret` memory
// X86-LLVM-DAG: define dso_local <4 x double> @_Z15ret_derived_v20d(double
// X86-LLVM-DAG: define dso_local void @_Z18ret_derived_latestd(ptr {{.*}}sret

// ARM32 LLVM IR ABI verification:
// Ver19 ignores empty-record argument -> `(i32)`; Latest passes it -> `(i8, i32)`
// ARM-LLVM-DAG: define dso_local i32 @arm_empty_v19(i32 noundef
// ARM-LLVM-DAG: define dso_local i32 @arm_empty_latest(i8 {{.*}}, i32 noundef
