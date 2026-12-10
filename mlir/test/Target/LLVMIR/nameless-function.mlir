// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s --check-prefix=DEFAULT

// With -moved-pass-translation, a function named with the import's prefix
// for nameless globals is written nameless: LLVM's MergeFunctions leaves such
// a private function when it merges two interposable ones, and an MLIR symbol
// needs a name. Without it the function keeps the name.

// DEFAULT: define private i32 @mlir.llvm.nameless_global.mergefunc.0(i32 %0)

// CHECK: define private i32 @0(i32 %0)
llvm.func private @mlir.llvm.nameless_global.mergefunc.0(%arg0: i32) -> i32 {
  llvm.return %arg0 : i32
}

// CHECK: define weak i32 @w(i32 %0)
// CHECK:   tail call i32 @0(i32 %0)
llvm.func weak @w(%arg0: i32) -> i32 {
  %0 = llvm.call tail @mlir.llvm.nameless_global.mergefunc.0(%arg0) : (i32) -> i32
  llvm.return %0 : i32
}
