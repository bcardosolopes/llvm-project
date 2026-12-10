set(LLVM_LINK_COMPONENTS
  BitReader
  Core
  Linker
  Object
  Support
  TransformUtils
  )

get_property(dialect_libs GLOBAL PROPERTY MLIR_DIALECT_LIBS)

add_clang_library(clangCIRFrontendAction
  CIRGenAction.cpp
  ScopeChainMove.cpp

  DEPENDS
  MLIRCIROpsIncGen
  MLIRCIROpInterfacesIncGen
  MLIRBuiltinOpsIncGen

  LINK_LIBS
  clangAST
  clangBasic
  clangFrontend
  clangCIR
  clangCIRLoweringCommon
  clangCIRLoweringDirectToLLVM
  clangCIRLoweringThroughMLIR
  clangCodeGen
  MLIRBytecodeWriter
  MLIRTargetLLVMIRImport
  MLIRCIR
  MLIRIR
  )
