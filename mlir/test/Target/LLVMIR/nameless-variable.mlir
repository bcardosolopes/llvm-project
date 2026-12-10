// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s

// A variable named with the prefix for nameless variables is written
// nameless: LLVM's WholeProgramDevirt leaves such a private variable (a
// vtable with the bytes of virtual constant propagation), and an MLIR symbol
// needs a name. The import's nameless variables keep their names.

// CHECK: @mlir.llvm.nameless_global_0 = private constant i32 1
// CHECK: @0 = private constant { [8 x i8], i32 } zeroinitializer
// CHECK: @a = internal alias i32, getelementptr inbounds ({ [8 x i8], i32 }, ptr @0, i32 0, i32 1)
llvm.mlir.global private constant @mlir.llvm.nameless_global_0(1 : i32) : i32
llvm.mlir.global private constant @mlir.llvm.nameless_variable.0() : !llvm.struct<(array<8 x i8>, i32)> {
  %0 = llvm.mlir.zero : !llvm.struct<(array<8 x i8>, i32)>
  llvm.return %0 : !llvm.struct<(array<8 x i8>, i32)>
}
llvm.mlir.alias internal @a : i32 {
  %0 = llvm.mlir.addressof @mlir.llvm.nameless_variable.0 : !llvm.ptr
  %1 = llvm.getelementptr inbounds %0[0, 1] {llvm.as_written} : (!llvm.ptr) -> !llvm.ptr, !llvm.struct<(array<8 x i8>, i32)>
  llvm.return %1 : !llvm.ptr
}
