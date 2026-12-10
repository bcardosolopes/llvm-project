set(
  LLVM_LINK_COMPONENTS
  Core
  ProfileData
  Support
)

get_property(dialect_libs GLOBAL PROPERTY MLIR_DIALECT_LIBS)

add_clang_library(clangCIR
  CIRGenerator.cpp
  CIRGenAsm.cpp
  CIRGenAtomic.cpp
  CIRGenBuilder.cpp
  CIRGenBuiltin.cpp
  CIRGenBuiltinAArch64.cpp
  CIRGenBuiltinNVPTX.cpp
  CIRGenBuiltinX86.cpp
  CIRGenCUDANV.cpp
  CIRGenCUDARuntime.cpp
  CIRGenCall.cpp
  CIRGenClass.cpp
  CIRGenClassHierarchy.cpp
  CIRGenCleanup.cpp
  CIRGenCoroutine.cpp
  CIRGenCXX.cpp
  CIRGenCXXABI.cpp
  CIRGenDebugInfo.cpp
  CIRGenDecl.cpp
  CIRGenDeclCXX.cpp
  CIRGenDeclOpenACC.cpp
  CIRGenDeclOpenMP.cpp
  CIRGenException.cpp
  CIRGenExpr.cpp
  CIRGenExprAggregate.cpp
  CIRGenExprComplex.cpp
  CIRGenExprConstant.cpp
  CIRGenExprCXX.cpp
  CIRGenExprScalar.cpp
  CIRGenFunction.cpp
  CIRGenItaniumCXXABI.cpp
  CIRGenObjectOps.cpp
  CIRGenPGO.cpp
  CIRGenModule.cpp
  CIRGenRefcountedMember.cpp
  CIRGenOpenACC.cpp
  CIRGenOpenACCClause.cpp
  CIRGenOpenACCRecipe.cpp
  CIRGenOpenMPClause.cpp
  CIRGenPointerAuth.cpp
  CIRGenRecordLayoutBuilder.cpp
  CIRGenStatistics.cpp
  CIRGenStmt.cpp
  CIRGenStmtOpenACC.cpp
  CIRGenStmtOpenACCLoop.cpp
  CIRGenStmtOpenMP.cpp
  CIRGenTBAA.cpp
  CIRGenTypes.cpp
  CIRGenVTables.cpp
  CIRVarBypassDetector.cpp
  TargetInfo.cpp

  DEPENDS
  MLIRCIR
  MLIRCIROpInterfacesIncGen
  ${dialect_libs}

  LINK_LIBS
  clangAST
  clangBasic
  clangCodeGen
  clangLex
  ${dialect_libs}
  CIROpenACCSupport
  CIROpenMPSupport
  MLIRCIR
  MLIRCIRInterfaces
  MLIRTargetLLVMIRImport
)

# CIRGenDebugInfo.cpp drives classic CodeGen's debug info builder.
set_source_files_properties(CIRGenDebugInfo.cpp PROPERTIES
  INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/../../CodeGen)
