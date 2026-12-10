// RUN: mlir-opt %s -split-input-file -verify-diagnostics

// The type test and checked-load intrinsics take a pointer in address space 0
// and the checked loads return `{ptr, i1}`, so export can call them.

llvm.func @type_test_addrspace(%p: !llvm.ptr<1>) -> i1 {
  // expected-error@+1 {{'llvm.intr.type.test' op operand #0 must be LLVM pointer in address space 0}}
  %0 = llvm.intr.type.test %p {type_id = "s"} : !llvm.ptr<1>
  llvm.return %0 : i1
}

// -----

llvm.func @public_type_test_addrspace(%p: !llvm.ptr<1>) -> i1 {
  // expected-error@+1 {{'llvm.intr.public.type.test' op operand #0 must be LLVM pointer in address space 0}}
  %0 = llvm.intr.public.type.test %p {type_id = "s"} : !llvm.ptr<1>
  llvm.return %0 : i1
}

// -----

llvm.func @checked_load_addrspace(%p: !llvm.ptr<1>, %o: i32) {
  // expected-error@+1 {{'llvm.intr.type.checked.load' op operand #0 must be LLVM pointer in address space 0}}
  %0 = llvm.intr.type.checked.load %p, %o {type_id = "s"} : !llvm.ptr<1> -> !llvm.struct<(ptr, i1)>
  llvm.return
}

// -----

llvm.func @checked_load_result(%p: !llvm.ptr, %o: i32) {
  // expected-error@+1 {{'llvm.intr.type.checked.load' op result #0 must be LLVM structure type `{ptr, i1}`}}
  %0 = llvm.intr.type.checked.load %p, %o {type_id = "s"} : !llvm.ptr -> !llvm.struct<(i32, i1)>
  llvm.return
}

// -----

llvm.func @checked_load_relative_result(%p: !llvm.ptr, %o: i32) {
  // expected-error@+1 {{'llvm.intr.type.checked.load.relative' op result #0 must be LLVM structure type `{ptr, i1}`}}
  %0 = llvm.intr.type.checked.load.relative %p, %o {type_id = "s"} : !llvm.ptr -> !llvm.struct<packed (ptr, i1)>
  llvm.return
}
