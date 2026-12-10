// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s

// A global initializer or an alias converted before the
// ifuncs can take an ifunc's address. The first such reference converts all
// the ifuncs, in their order, including one whose resolver is an alias.

// CHECK: @table = internal constant [2 x ptr] [ptr @second, ptr @first]
llvm.mlir.global internal constant @table() {addr_space = 0 : i32} : !llvm.array<2 x ptr> {
  %0 = llvm.mlir.addressof @second : !llvm.ptr
  %1 = llvm.mlir.addressof @first : !llvm.ptr
  %2 = llvm.mlir.undef : !llvm.array<2 x ptr>
  %3 = llvm.insertvalue %0, %2[0] : !llvm.array<2 x ptr>
  %4 = llvm.insertvalue %1, %3[1] : !llvm.array<2 x ptr>
  llvm.return %4 : !llvm.array<2 x ptr>
}

// CHECK: @second_alias = alias ptr, ptr @second
llvm.mlir.alias external @second_alias : !llvm.ptr {
  %0 = llvm.mlir.addressof @second : !llvm.ptr
  llvm.return %0 : !llvm.ptr
}

llvm.mlir.alias external @resolver_alias : !llvm.func<ptr ()> {
  %0 = llvm.mlir.addressof @resolve : !llvm.ptr
  llvm.return %0 : !llvm.ptr
}

// CHECK: @first = internal ifunc i32 (i32), ptr @resolve
// CHECK-NEXT: @second = ifunc i32 (i32), ptr @resolver_alias
llvm.mlir.ifunc internal @first : !llvm.func<i32 (i32)>, !llvm.ptr @resolve
llvm.mlir.ifunc external @second : !llvm.func<i32 (i32)>, !llvm.ptr @resolver_alias

llvm.func internal @resolve() -> !llvm.ptr {
  %0 = llvm.mlir.zero : !llvm.ptr
  llvm.return %0 : !llvm.ptr
}
