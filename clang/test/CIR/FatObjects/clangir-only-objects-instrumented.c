// RUN: not %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-only-objects -flto=full \
// RUN:   -ffat-lto-objects -fprofile-generate -O2 -c %s -o %t.o 2>&1 \
// RUN:   | FileCheck %s --check-prefix=IR
// RUN: not %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-only-objects -flto=full \
// RUN:   -ffat-lto-objects -fcs-profile-generate -O2 -c %s -o %t.o 2>&1 \
// RUN:   | FileCheck %s --check-prefix=CS
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-only-objects -fprofile-generate \
// RUN:   -O2 -c %s -o %t.o
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-only-objects -flto=full \
// RUN:   -ffat-lto-objects -O2 -c %s -o %t.o

// -fclangir-only-objects writes an LTO compile's bitcode without clang's
// pipeline, and that pipeline is what inserts profile instrumentation, so an
// instrumented LTO compile is refused by name. A compile without LTO writes
// its fat object as before, instrumented or not.

// IR: error: invalid argument '-fclangir-only-objects' not allowed with '-fprofile-instrument=llvm'
// CS: error: invalid argument '-fclangir-only-objects' not allowed with '-fprofile-instrument=csllvm'

int f(int x) { return x + 1; }
