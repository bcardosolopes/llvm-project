// RUN: mlir-opt %s | mlir-opt | FileCheck %s
// RUN: mlir-opt %s -emit-bytecode | mlir-opt | FileCheck %s

// A type descriptor with no members prints as `members = {}`: a scalar type
// of the struct-path format, or a record that holds only a vtable pointer,
// such as ClangIR lowering gives a polymorphic class without data members.
// Both read back, as text and as bytecode.

#tbaa_root = #llvm.tbaa_root<id = "Simple C++ TBAA">
#tbaa_char = #llvm.tbaa_type_desc<id = "omnipotent char", members = {<typeDesc = #tbaa_root, offset = 0>}>
#tbaa_int = #llvm.tbaa_type_desc<id = "int", members = {<typeDesc = #tbaa_char, offset = 0>}>
#tbaa_shape = #llvm.tbaa_type_desc<id = "_ZTS5Shape", members = {}>
#tbaa_sq = #llvm.tbaa_type_desc<id = "_ZTS2Sq", members = {<typeDesc = #tbaa_shape, offset = 0>, <typeDesc = #tbaa_int, offset = 8>}>
#tbaa_tag = #llvm.tbaa_tag<base_type = #tbaa_sq, access_type = #tbaa_int, offset = 8>
#tbaa_scalar = #llvm.tbaa_type_desc<id = "short", members = {}, parent = #tbaa_char, size = 2>
#tbaa_scalar_tag = #llvm.tbaa_tag<base_type = #tbaa_scalar, access_type = #tbaa_scalar, offset = 0>

// CHECK-DAG: #[[$SHAPE:.*]] = #llvm.tbaa_type_desc<id = "_ZTS5Shape", members = {}>
// CHECK-DAG: #llvm.tbaa_type_desc<id = "_ZTS2Sq", members = {<typeDesc = #[[$SHAPE]], offset = 0>, <typeDesc = #{{.*}}, offset = 8>}>
// CHECK-DAG: #llvm.tbaa_type_desc<id = "short", members = {}, parent = #{{.*}}, size = 2>

llvm.func @area(%arg0: !llvm.ptr, %arg1: !llvm.ptr) -> i32 {
  %0 = llvm.load %arg0 {tbaa = [#tbaa_tag]} : !llvm.ptr -> i32
  %1 = llvm.load %arg1 {tbaa = [#tbaa_scalar_tag]} : !llvm.ptr -> i16
  %2 = llvm.sext %1 : i16 to i32
  %3 = llvm.add %0, %2 : i32
  llvm.return %3 : i32
}
