// A long double constant survives ClangIR printed as text.
//
// The parser reads a decimal float literal as a double and then converts it to
// the literal's type. #cir.fp printed every value in decimal, so a long double
// that a double does not hold exactly, such as 0.1L, came back from the text
// rounded to a double: cir-translate gave 0.1 as a double, and 1.e60L, which
// needs all 21 digits, as another long double. A value a double holds exactly
// is still printed in decimal; any other is printed as its bit pattern, which
// the parser reads exactly.
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s \
// RUN:   -o %t-x64.cir
// RUN: FileCheck --input-file=%t-x64.cir %s --check-prefix=CIR-X64
// RUN: cir-translate -cir-to-llvmir %t-x64.cir -o %t-x64.translated.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s \
// RUN:   -o %t-x64.ll
// RUN: FileCheck --input-file=%t-x64.translated.ll %s --check-prefix=X64
// RUN: FileCheck --input-file=%t-x64.ll %s --check-prefix=X64
//
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -fclangir -emit-cir \
// RUN:   %s -o %t-a64.cir
// RUN: FileCheck --input-file=%t-a64.cir %s --check-prefix=CIR-A64
// RUN: cir-translate -cir-to-llvmir %t-a64.cir -o %t-a64.translated.ll
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -fclangir -emit-llvm \
// RUN:   %s -o %t-a64.ll
// RUN: FileCheck --input-file=%t-a64.translated.ll %s --check-prefix=A64
// RUN: FileCheck --input-file=%t-a64.ll %s --check-prefix=A64

long double arr[2] = {0.7L, 1.e60L};
// CIR-X64: @arr = #cir.const_array<[#cir.fp<0x3FFEB333333333333333> : !cir.long_double<!cir.f80>, #cir.fp<0x40C69F4F2726179A2245> : !cir.long_double<!cir.f80>]>
// CIR-A64: @arr = #cir.const_array<[#cir.fp<0x3FFE6666666666666666666666666666> : !cir.long_double<!cir.f128>, #cir.fp<0x40C63E9E4E4C2F34448A03AEC4845929> : !cir.long_double<!cir.f128>]>
// X64: @arr = {{.*}}[2 x x86_fp80] [x86_fp80 0xK3FFEB333333333333333, x86_fp80 0xK40C69F4F2726179A2245]
// A64: @arr = {{.*}}[2 x fp128] [fp128 0xL66666666666666663FFE666666666666, fp128 0xL448A03AEC484592940C63E9E4E4C2F34]

long double tenth() { return 0.1L; }
// CIR-X64: cir.const #cir.fp<0x3FFBCCCCCCCCCCCCCCCD> : !cir.long_double<!cir.f80>
// CIR-A64: cir.const #cir.fp<0x3FFB999999999999999999999999999A> : !cir.long_double<!cir.f128>
// X64: ret x86_fp80 0xK3FFBCCCCCCCCCCCCCCCD
// A64: ret fp128 0xL999999999999999A3FFB999999999999

long double three() { return 3.0L; }
// CIR-X64: cir.const #cir.fp<3.000000e+00> : !cir.long_double<!cir.f80>
// CIR-A64: cir.const #cir.fp<3.000000e+00> : !cir.long_double<!cir.f128>
// X64: ret x86_fp80 0xK4000C000000000000000
// A64: ret fp128 0xL00000000000000004000800000000000
