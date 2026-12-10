set(MLIR_INCLUDE_DIR ${LLVM_MAIN_SRC_DIR}/../mlir/include )
set(MLIR_TABLEGEN_OUTPUT_DIR ${CMAKE_BINARY_DIR}/tools/mlir/include)
include_directories(SYSTEM ${MLIR_INCLUDE_DIR})
include_directories(${MLIR_TABLEGEN_OUTPUT_DIR})

# PointsToAnalysisTest.cpp tests an implementation header of MLIRCIRTransforms.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../../lib/CIR/Dialect/Transforms)

add_distinct_clang_unittest(CIRUnitTests
  CIRGenModuleTest.cpp
  ConstPtrAttrTest.cpp
  ConstUnionAttrTest.cpp
  GlobalViewDiffAttrTest.cpp
  LoweringContextReuseTest.cpp
  MissingFeaturesTest.cpp
  OptAggregateChannelTest.cpp
  PointerLikeTest.cpp
  PointsToAnalysisTest.cpp
  ScopeChainMoveTest.cpp
  CLANG_LIBS
  clangAST
  clangBasic
  clangCIR
  clangCIRFrontendAction
  clangCIRLoweringDirectToLLVM
  clangFrontend
  clangLex
  clangSerialization
  clangTooling
  LLVM_COMPONENTS
  Core

  LINK_LIBS
  MLIRCIR
  MLIRCIRTransforms
  CIROpenACCSupport
  MLIRIR
  MLIROpenACCDialect
  MLIRParser
  )
