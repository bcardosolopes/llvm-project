// The text form of a global keeps its type. A string with trailing zeros is
// typed by its characters, so the array's full length comes from the type
// after the attribute; and a global whose type is not its initializer's, such
// as a block literal, prints that type with sym_type(...).
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -fblocks \
// RUN:   -emit-cir -O1 %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
// RUN: cir-opt %t.cir -o %t-again.cir
// RUN: FileCheck --input-file=%t-again.cir %s --check-prefix=CIR
// RUN: cir-link %t.cir --emit-llvm --emit-llvm-text -o %t-text.ll
// RUN: FileCheck --input-file=%t-text.ll %s --check-prefix=LLVM
// RUN: %clang --target=aarch64-linux-android26 -fclangir -fblocks -O1 \
// RUN:   -fclangir-fat-objects -c %s -o %t.o
// RUN: cir-link %t.o --emit-llvm --emit-llvm-text -o %t-fat.ll
// RUN: FileCheck --input-file=%t-fat.ll %s --check-prefix=LLVM
// RUN: %clang --target=aarch64-linux-android26 -fclangir -fblocks -O1 \
// RUN:   -S -emit-llvm -Xclang -disable-llvm-passes %s -o %t-ast.ll
// RUN: FileCheck --input-file=%t-ast.ll %s --check-prefix=LLVM

char gExported[16] = "abc";
char *gp = gExported + 8;
int (^gb)(int) = ^(int x) { return x + 1; };

// CIR: @gExported = #cir.const_array<"abc" : !cir.array<!{{[su]}}8i x 3>, trailing_zeros> : !cir.array<!{{[su]}}8i x 16>
// CIR: @gb_block_invoke.literal = #cir.const_record<{{.*}} sym_type(!rec_

// LLVM-DAG: @gExported = {{.*}}global [16 x i8] c"abc\00\00\00\00\00\00\00\00\00\00\00\00\00"
// LLVM-DAG: @gp = {{.*}}global ptr getelementptr (i8, ptr @gExported, i64 8)
// LLVM-DAG: @gb_block_invoke.literal = internal constant { ptr, i32, i32, ptr, ptr }
