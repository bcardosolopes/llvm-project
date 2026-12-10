// RUN: mlir-opt %s -split-input-file -verify-diagnostics

// expected-error @below {{value of a debug info annotation must be a StringAttr or an IntegerAttr}}
#ann = #llvm.di_annotation<name = "bad", value = 1.0 : f32>

// -----

// expected-error @below {{integer value of a debug info annotation must have a signless integer type}}
#ann = #llvm.di_annotation<name = "bad", value = 1 : si32>

// -----

#file = #llvm.di_file<"m.cpp" in "">
// expected-error @below {{declaration of a subprogram must be a DISubprogramAttr}}
#sp = #llvm.di_subprogram<scope = #file, name = "f", file = #file, declaration = #file>
