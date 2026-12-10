//===-- CIROps.td - CIR dialect definition -----------------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Definition of the CIR dialect
///
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_IR_CIROPS_TD
#define CLANG_CIR_DIALECT_IR_CIROPS_TD

include "clang/CIR/Dialect/IR/CIRDialect.td"
include "clang/CIR/Dialect/IR/CIRTypes.td"
include "clang/CIR/Dialect/IR/CIRAttrs.td"
include "clang/CIR/Dialect/IR/CIRAttrConstraints.td"

include "clang/CIR/Interfaces/CIROpInterfaces.td"
include "clang/CIR/Interfaces/CIRLoopOpInterface.td"

include "mlir/IR/BuiltinAttributeInterfaces.td"
include "mlir/IR/EnumAttr.td"
include "mlir/IR/SymbolInterfaces.td"
include "mlir/IR/CommonAttrConstraints.td"
include "mlir/Interfaces/ControlFlowInterfaces.td"
include "mlir/Interfaces/FunctionInterfaces.td"
include "mlir/Interfaces/InferTypeOpInterface.td"
include "mlir/Interfaces/LoopLikeInterface.td"
include "mlir/Interfaces/MemorySlotInterfaces.td"
include "mlir/Interfaces/SideEffectInterfaces.td"

//===----------------------------------------------------------------------===//
// CIR Ops
//===----------------------------------------------------------------------===//

// LLVMLoweringInfo is used by cir-tablegen to generate LLVM lowering logic
// automatically for CIR operations. The `llvmOp` field gives the name of the
// LLVM IR dialect operation that the CIR operation will be lowered to. The
// input arguments of the CIR operation will be passed in the same order to the
// lowered LLVM IR operation.
//
// Example:
//
// For the following CIR operation definition:
//
//   def FooOp : CIR_Op<"foo"> {
//     // ...
//     let arguments = (ins CIR_AnyType:$arg1, CIR_AnyType:$arg2);
//     let llvmOp = "BarOp";
//   }
//
// cir-tablegen will generate LLVM lowering code for the FooOp similar to the
// following:
//
//   class CIRFooOpLowering
//       : public mlir::OpConversionPattern<cir::FooOp> {
//   public:
//     using OpConversionPattern<cir::FooOp>::OpConversionPattern;
//
//     mlir::LogicalResult matchAndRewrite(
//         cir::FooOp op,
//         OpAdaptor adaptor,
//         mlir::ConversionPatternRewriter &rewriter) const override {
//       rewriter.replaceOpWithNewOp<mlir::LLVM::BarOp>(
//         op, adaptor.getOperands()[0], adaptor.getOperands()[1]);
//       return mlir::success();
//     }
//   }
//
// If you want fully customized LLVM IR lowering logic, simply exclude the
// `llvmOp` field from your CIR operation definition.
class LLVMLoweringInfo { string llvmOp = ""; }

class CIR_Op<string mnemonic, list<Trait> traits = []>
    : Op<CIR_Dialect, mnemonic, traits>, LLVMLoweringInfo {
  // Should we generate an ABI lowering pattern for this op?
  bit hasCXXABILowering = false;
  // Should we generate an LLVM lowering pattern for this op?
  bit hasLLVMLowering = true;
  // Is the LLVM lowering pattern for this operation recursive?
  bit isLLVMLoweringRecursive = false;
  // Extra class declarations to be included in the generated LLVM lowering
  // pattern.
  code extraLLVMLoweringPatternDecl = "";
}

//===----------------------------------------------------------------------===//
// CIR Operation Traits
//===----------------------------------------------------------------------===//

class HasAtMostOneOfAttrsPred<list<string> names>
    : CPred<!foldl("0", names, acc, name, acc#" + ("#name#" ? 1 : 0)")#" <= 1">;

class HasAtMostOneOfAttrs<list<string> names>
    : PredOpTrait<"has only one of the optional attributes: "#!interleave(names,
                                                                          ", "),
                  HasAtMostOneOfAttrsPred<!foreach(name, names, "$"#name)>>;

//===----------------------------------------------------------------------===//
// CastOp
//===----------------------------------------------------------------------===//

def CIR_CastKind
    : CIR_I32EnumAttr<
          "CastKind", "cast kind",
          [I32EnumAttrCase<"bitcast", 1>,
           // CK_LValueBitCast
           // CK_LValueToRValueBitCast
           // CK_LValueToRValue
           // CK_NoOp
           // CK_BaseToDerived
           // CK_DerivedToBase
           // CK_UncheckedDerivedToBase
           // CK_Dynamic
           // CK_ToUnion
           I32EnumAttrCase<"array_to_ptrdecay", 11>,
           // CK_FunctionToPointerDecay
           // CK_NullToPointer
           // CK_NullToMemberPointer
           // CK_BaseToDerivedMemberPointer
           // CK_DerivedToBaseMemberPointer
           I32EnumAttrCase<"member_ptr_to_bool", 17>,
           // CK_ReinterpretMemberPointer
           // CK_UserDefinedConversion
           // CK_ConstructorConversion
           I32EnumAttrCase<"int_to_ptr", 21>, I32EnumAttrCase<"ptr_to_int", 22>,
           I32EnumAttrCase<"ptr_to_bool", 23>,
           // CK_ToVoid
           // CK_MatrixCast
           // CK_VectorSplat
           I32EnumAttrCase<"integral", 27>, I32EnumAttrCase<"int_to_bool", 28>,
           I32EnumAttrCase<"int_to_float", 29>,
           // CK_FloatingToFixedPoint
           // CK_FixedPointToFloating
           // CK_FixedPointCast
           // CK_FixedPointToIntegral
           // CK_IntegralToFixedPoint
           // CK_FixedPointToBoolean
           I32EnumAttrCase<"float_to_int", 36>,
           I32EnumAttrCase<"float_to_bool", 37>,
           I32EnumAttrCase<"bool_to_int", 38>, I32EnumAttrCase<"floating", 39>,
           // CK_CPointerToObjCPointerCast
           // CK_BlockPointerToObjCPointerCast
           // CK_AnyPointerToBlockPointerCast
           // CK_ObjCObjectLValueCast
           I32EnumAttrCase<"float_to_complex", 44>,
           I32EnumAttrCase<"float_complex_to_real", 45>,
           I32EnumAttrCase<"float_complex_to_bool", 46>,
           I32EnumAttrCase<"float_complex", 47>,
           I32EnumAttrCase<"float_complex_to_int_complex", 48>,
           I32EnumAttrCase<"int_to_complex", 49>,
           I32EnumAttrCase<"int_complex_to_real", 50>,
           I32EnumAttrCase<"int_complex_to_bool", 51>,
           I32EnumAttrCase<"int_complex", 52>,
           I32EnumAttrCase<"int_complex_to_float_complex", 53>,
           // CK_ARCProduceObject
           // CK_ARCConsumeObject
           // CK_ARCReclaimReturnedObject
           // CK_ARCExtendBlockObject
           // CK_AtomicToNonAtomic
           // CK_NonAtomicToAtomic
           // CK_CopyAndAutoreleaseBlockObject
           // CK_BuiltinFnToFnPtr
           // CK_ZeroToOCLOpaqueType
           I32EnumAttrCase<"address_space", 63>,
           // CK_IntToOCLSampler
           // CK_HLSLVectorTruncation
           // CK_HLSLArrayRValue
           // CK_HLSLElementwiseCast
           // CK_HLSLAggregateSplatCast

           // Enums below are specific to CIR and don't have a correspondence to
           // classic codegen:
           I32EnumAttrCase<"bool_to_float", 1000>,
           I32EnumAttrCase<"float_to_int_sat", 1001>,
]>;

//===----------------------------------------------------------------------===//
// FastMathFlags
//===----------------------------------------------------------------------===//

// These mirror the FastmathFlags in the LLVM IR Dialect.
def CIR_FMFNone     : I32BitEnumCaseNone<"none">;
def CIR_FMFNnan     : I32BitEnumCaseBit<"nnan", 0>;
def CIR_FMFNinf     : I32BitEnumCaseBit<"ninf", 1>;
def CIR_FMFNsz      : I32BitEnumCaseBit<"nsz", 2>;
def CIR_FMFArcp     : I32BitEnumCaseBit<"arcp", 3>;
def CIR_FMFContract : I32BitEnumCaseBit<"contract", 4>;
def CIR_FMFAfn      : I32BitEnumCaseBit<"afn", 5>;
def CIR_FMFReassoc  : I32BitEnumCaseBit<"reassoc", 6>;
def CIR_FMFFast     : BitEnumCaseGroup<"fast",
    [CIR_FMFNnan, CIR_FMFNinf, CIR_FMFNsz, CIR_FMFArcp, CIR_FMFContract,
     CIR_FMFAfn, CIR_FMFReassoc]>;

def CIR_FastMathFlags
    : CIR_I32BitEnum<"FastMathFlags", "fast-math flags",
                     [CIR_FMFNone, CIR_FMFNnan, CIR_FMFNinf, CIR_FMFNsz,
                      CIR_FMFArcp, CIR_FMFContract, CIR_FMFAfn,
                      CIR_FMFReassoc, CIR_FMFFast]> {
  let printBitEnumPrimaryGroups = 1;
}

def CIR_FastMathFlagsProp : EnumProp<CIR_FastMathFlags> {
  let defaultValue = enum.cppType#"::"#"none";
}

//===----------------------------------------------------------------------===//
// CastOp
//===----------------------------------------------------------------------===//

def CIR_CastOp
    : CIR_Op<"cast", [Pure, DeclareOpInterfaceMethods<PromotableOpInterface>,
                      DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>]> {
  // FIXME: not all conversions are free of side effects.
  let summary = "Conversion between values of different types";
  let description = [{
    Apply the usual C/C++ conversion rules between values. This operation models
    a subset of conversions as defined in Clang's `OperationKinds.def`
    (`llvm-project/clang/include/clang/AST/OperationKinds.def`).

    Note: not all conversions are implemented using `cir.cast`. For instance,
    lvalue-to-rvalue conversion is modeled as a `cir.load` instead.  Currently
    supported kinds:

    - `bitcast`
    - `array_to_ptrdecay`
    - `member_ptr_to_bool
    - `int_to_ptr`
    - `ptr_to_int`
    - `ptr_to_bool`
    - `integral`
    - `int_to_bool`
    - `int_to_float`
    - `float_to_int`
    - `float_to_bool`
    - `bool_to_int`
    - `floating`
    - `float_complex`
    - `int_complex_to_real`
    - `int_complex_to_bool`
    - `int_complex`
    - `int_complex_to_float_complex`
    - `address_space`

    CIR also supports some additional conversions that are not part of the classic
    Clang codegen:

    - `bool_to_float`

    Example:

    ```mlir
    %4 = cir.cast int_to_bool %3 : i32 -> !cir.bool
    ...
    %x = cir.cast array_to_ptrdecay %0 
       : !cir.ptr<!cir.array<i32 x 10>> -> !cir.ptr<i32>
    ```
  }];

  let arguments = (ins CIR_CastKind:$kind, CIR_AnyType:$src,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let results = (outs CIR_AnyType:$result);

  let assemblyFormat = [{
    $kind $src ($fastMathFlags^)? `:` type($src) `->` type($result) attr-dict
  }];

  // The input and output types should match the cast kind.
  let hasVerifier = 1;
  let hasFolder = 1;
  let hasCXXABILowering = 1;

  let extraLLVMLoweringPatternDecl = [{
    mlir::Type convertTy(mlir::Type ty) const;

    mlir::LogicalResult
    lowerBoolToIntCast(cir::CastOp castOp, mlir::Value srcValue,
                       mlir::Type dstType,
                       mlir::ConversionPatternRewriter &rewriter) const;
  }];
}

//===----------------------------------------------------------------------===//
// DynamicCastOp
//===----------------------------------------------------------------------===//

def CIR_DynamicCastKind
    : CIR_I32EnumAttr<"DynamicCastKind", "dynamic cast kind",
                      [I32EnumAttrCase<"Ptr", 0, "ptr">,
                       I32EnumAttrCase<"Ref", 1, "ref">]>;

def CIR_DynamicCastOp : CIR_Op<"dyn_cast"> {
  let summary = "Perform dynamic cast on record pointers";
  let description = [{
    The `cir.dyn_cast` operation models part of the semantics of the
    `dynamic_cast` operator in C++. It can be used to perform 3 kinds of casts
    on record pointers:

    - Down-cast, which casts a base class pointer to a derived class pointer;
    - Side-cast, which casts a class pointer to a sibling class pointer;
    - Cast-to-complete, which casts a class pointer to a void pointer.

    The input of the operation must be a record pointer. The result of the
    operation is either a record pointer or a void pointer.

    The parameter `kind` specifies the semantics of this operation. If its value
    is `ptr`, then the operation models dynamic casts on pointers. Otherwise, if
    its value is `ref`, the operation models dynamic casts on references.
    Specifically:

    - When the input pointer is a null pointer value:
      - If `kind` is `ref`, the operation will invoke undefined behavior. A
        sanitizer check will be emitted if sanitizer is on.
      - Otherwise, the operation will return a null pointer value as its result.
    - When the runtime type check fails:
      - If `kind` is `ref`, the operation will throw a `bad_cast` exception.
      - Otherwise, the operation will return a null pointer value as its result.

    The `info` argument gives detailed information about the requested dynamic
    cast operation. It is an optional `#cir.dyn_cast_info` attribute that is
    only present when the operation models a down-cast or a side-cast.

    The `relative_layout` argument specifies whether the Itanium C++ ABI vtable
    uses relative layout. It is only meaningful when the operation models a
    cast-to-complete operation.

    Examples:

    ```mlir
    %0 = cir.dyn_cast ptr %p : !cir.ptr<!rec_Base> -> !cir.ptr<!rec_Derived>
    %1 = cir.dyn_cast ptr relative_layout %p : !cir.ptr<!rec_Base>
              -> !cir.ptr<!rec_Derived>
    %2 = cir.dyn_cast ref %r : !cir.ptr<!rec_Base> -> !cir.ptr<!rec_Derived>
              #cir.dyn_cast_info<
                srcRtti = #cir.global_view<@_ZTI4Base> : !cir.ptr<!u8i>,
                destRtti = #cir.global_view<@_ZTI7Derived> : !cir.ptr<!u8i>,
                runtimeFunc = @__dynamic_cast,
                badCastFunc = @__cxa_bad_cast,
                offsetHint = #cir.int<0> : !s64i
              >
    ```
  }];

  let arguments = (ins CIR_DynamicCastKind:$kind, CIR_PtrToRecordType:$src,
      OptionalAttr<CIR_DynamicCastInfoAttr>:$info, UnitAttr:$relative_layout);

  let results = (outs CIR_PtrToAnyOf<[CIR_VoidType, CIR_RecordType]>:$result);

  // Optional `cleanup` region. A failed `ref` cast throws `std::bad_cast`, whose
  // `__cxa_bad_cast` call is only synthesized later in LoweringPrepare. When the
  // cast is inside a user try with active RAII cleanups, CIRGen populates this
  // region with the destructor bodies of the locals live between the cast and
  // the enclosing try; LoweringPrepare transfers it onto the `__cxa_bad_cast`
  // call's per-call cleanup region so FlattenCFG runs them on the unwind edge.
  // The region is omitted (empty) when no such cleanups are live.
  let regions = (region AnyRegion:$cleanup);

  let assemblyFormat = [{
    $kind (`relative_layout` $relative_layout^)? $src
    `:` qualified(type($src)) `->` qualified(type($result))
    (qualified($info)^)? (`cleanup` $cleanup^)? attr-dict
  }];

  let extraClassDeclaration = [{
    /// Determine whether this operation models reference casting in C++.
    bool isRefCast() {
      return getKind() == ::cir::DynamicCastKind::Ref;
    }

    /// Determine whether this operation represents a dynamic cast to a void
    /// pointer.
    bool isCastToVoid() {
      return getType().isVoidPtr();
    }
  }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// PtrStrideOp
//===----------------------------------------------------------------------===//

// These mirror the GEPNoWrapFlags in LLVM IR Dialect.
def CIR_GEPNone : I32BitEnumCaseNone<"none">;
def CIR_GEPInboundsFlag : I32BitEnumCaseBit<"inboundsFlag", 0, "inbounds_flag">;
def CIR_GEPNusw : I32BitEnumCaseBit<"nusw", 1>;
def CIR_GEPNuw : I32BitEnumCaseBit<"nuw", 2>;
def CIR_GEPInbounds
    : BitEnumCaseGroup<"inbounds", [CIR_GEPInboundsFlag, CIR_GEPNusw]>;

def CIR_GEPNoWrapFlags
    : CIR_I32BitEnum<"GEPNoWrapFlags", "no-wrap flags",
                     [CIR_GEPNone, CIR_GEPInboundsFlag, CIR_GEPNusw, CIR_GEPNuw,
                      CIR_GEPInbounds]> {
  let printBitEnumPrimaryGroups = 1;
}

def CIR_GEPNoWrapFlagsProp : EnumProp<CIR_GEPNoWrapFlags> {
  let defaultValue = enum.cppType#"::"#"none";
}

def CIR_PtrStrideOp
    : CIR_Op<"ptr_stride", [Pure, AllTypesMatch<["base", "result"]>]> {
  let summary = "Pointer access with stride";
  let description = [{
    The `cir.ptr_stride` operation computes a new pointer from a base pointer
    and an integer stride, similar to a single-index `getelementptr` in LLVM IR.
    It moves the pointer by `stride * sizeof(element_type)` bytes.

    Optional no-wrap flags refine pointer arithmetic semantics, that mirror
    LLVM's GEP no-wrap semantics.

    Example:

    ```mlir
    %3 = cir.ptr_stride %1, %2 : (!cir.ptr<i32>, i32) -> !cir.ptr<i32>
    %4 = cir.ptr_stride inbounds %1, %2 : (!cir.ptr<i32>, i32) -> !cir.ptr<i32>
    %5 = cir.ptr_stride inbounds|nuw %1, %2 : (!cir.ptr<i32>, i32) -> !cir.ptr<i32>
    ```
  }];

  let arguments = (ins CIR_PointerType:$base, CIR_AnyFundamentalIntType:$stride,
      CIR_GEPNoWrapFlagsProp:$noWrapFlags);

  let results = (outs CIR_PointerType:$result);

  let assemblyFormat = [{
    ($noWrapFlags^)? $base`,` $stride `:` functional-type(operands, results)
    attr-dict
  }];

  let extraClassDeclaration = [{
    // Get type pointed by the base pointer.
    mlir::Type getElementType() {
      return getBase().getType().getPointee();
    }
  }];
}

def CIR_PtrMaskOp
    : CIR_Op<"ptr_mask", [Pure]> {
  let summary = "Apply a mask to a pointer, preserving provenance";
  let description = [{
    The `cir.ptr_mask` operation applies a bitwise AND mask to a pointer,
    producing a new pointer with the same provenance. This lowers to the
    `@llvm.ptrmask` intrinsic, which preserves pointer provenance information
    unlike a `ptrtoint` / `and` / `inttoptr` sequence.

    Used by `__builtin_align_down` and `__builtin_align_up` to align pointers.

    Example:

    ```mlir
    %result = cir.ptr_mask %ptr, %mask : (!cir.ptr<!void>, !u64i) -> !cir.ptr<!void>
    ```
  }];

  let arguments = (ins CIR_PointerType:$ptr, CIR_IntType:$mask);
  let results = (outs CIR_PointerType:$result);

  let assemblyFormat = [{
    $ptr `,` $mask `:` functional-type(operands, results) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// ConstantOp
//===----------------------------------------------------------------------===//

def CIR_ConstantOp
    : CIR_Op<"const", [ConstantLike, Pure, AllTypesMatch<["value", "res"]>]> {
  let summary = "Create a CIR constant from a literal attribute";
  let description = [{
    The `cir.const` operation turns a literal into an SSA value. The data is
    attached to the operation as an attribute.

    ```mlir
      %0 = cir.const #cir.int<4> : !u32i
      %1 = cir.const #cir.fp<1.500000e+00> : !cir.float
      %2 = cir.const #cir.ptr<null> : !cir.ptr<!void>
    ```
  }];

  let arguments = (ins TypedAttrInterface:$value);
  let results = (outs CIR_AnyType:$res);

  let assemblyFormat = "$value attr-dict";

  let hasVerifier = 1;

  let extraClassDeclaration = [{
    bool isNullPtr() {
      if (const auto ptrAttr = mlir::dyn_cast<cir::ConstPtrAttr>(getValue()))
        return ptrAttr.isNullValue();
      return false;
    }

    template <typename T>
    T getValueAttr() { return mlir::dyn_cast<T>(getValue()); }

    llvm::APInt getIntValue() {
      if (const auto intAttr = getValueAttr<cir::IntAttr>())
        return intAttr.getValue();
      llvm_unreachable("Expected an IntAttr in ConstantOp");
    }

    llvm::APFloat getFloatValue() {
      if (const auto fpAttr = getValueAttr<cir::FPAttr>())
        return fpAttr.getValue();
      llvm_unreachable("Expected an FPAttr in ConstantOp");
    }

    bool getBoolValue() {
      if (const auto boolAttr = getValueAttr<cir::BoolAttr>())
        return boolAttr.getValue();
      llvm_unreachable("Expected a BoolAttr in ConstantOp");
    }

    bool isAllOnesValue() {
      // Check for -1 integers
      if (auto intAttr = getValueAttr<cir::IntAttr>())
        return intAttr.getValue().isAllOnes();

      // Check for FP which are bitcasted from -1 integers
      if (auto fpAttr = getValueAttr<cir::FPAttr>())
        return fpAttr.getValue().bitcastToAPInt().isAllOnes();

      // Check for constant vectors with splat values
      if (cir::VectorType v = mlir::dyn_cast<cir::VectorType>(getType()))
        if (auto vecAttr = getValueAttr<mlir::DenseElementsAttr>())
          if (vecAttr.isSplat()) {
            auto splatAttr = vecAttr.getSplatValue<mlir::Attribute>();
            if (auto splatInt = mlir::dyn_cast<cir::IntAttr>(splatAttr)) {
              return splatInt.getValue().isAllOnes();
          }
      }

      return false;
    }
  }];

  let hasFolder = 1;

  let hasCXXABILowering = true;
  let isLLVMLoweringRecursive = true;
}

//===----------------------------------------------------------------------===//
// C/C++ memory order definitions
//===----------------------------------------------------------------------===//

def CIR_MemOrder
    : CIR_I32EnumAttr<
          "MemOrder", "Memory order according to C++11 memory model",
          [I32EnumAttrCase<"Relaxed", 0, "relaxed">,
           I32EnumAttrCase<"Consume", 1, "consume">,
           I32EnumAttrCase<"Acquire", 2, "acquire">,
           I32EnumAttrCase<"Release", 3, "release">,
           I32EnumAttrCase<"AcquireRelease", 4, "acq_rel">,
           I32EnumAttrCase<"SequentiallyConsistent", 5, "seq_cst">,
           I32EnumAttrCase<"Unordered", 6, "unordered">]>;

//===----------------------------------------------------------------------===//
// C/C++ sync scope definitions
//===----------------------------------------------------------------------===//

def CIR_SyncScopeKind
    : CIR_I32EnumAttr<"SyncScopeKind", "sync scope kind",
                      [I32EnumAttrCase<"SingleThread", 0, "single_thread">,
                       I32EnumAttrCase<"System", 1, "system">,
                       I32EnumAttrCase<"Device", 2, "device">,
                       I32EnumAttrCase<"Workgroup", 3, "workgroup">,
                       I32EnumAttrCase<"Cluster", 4, "cluster">,
                       I32EnumAttrCase<"Wavefront", 5, "wavefront">]>;

//===----------------------------------------------------------------------===//
// AllocaOp
//===----------------------------------------------------------------------===//

class CIR_AllocaTypesMatchWith<string summary, string lhsArg, string rhsArg,
                               string transform,
                               string comparator = "std::equal_to<>()">
    : PredOpTrait<summary,
                  CPred<comparator#"("#!subst("$_self", "$"#lhsArg#".getType()",
                                              transform)#", $"#rhsArg#")">> {
  string lhs = lhsArg;
  string rhs = rhsArg;
  string transformer = transform;
}

def CIR_AllocaOp
    : CIR_Op<"alloca",
             [CIR_AllocaTypesMatchWith<
                  "'allocaType' matches pointee type of 'addr'", "addr",
                  "allocaType",
                  "mlir::cast<cir::PointerType>($_self).getPointee()">,
              DeclareOpInterfaceMethods<PromotableAllocationOpInterface>,
              DeclareOpInterfaceMethods<DestructurableAllocationOpInterface>]> {
  let summary = "Defines a scope-local variable";
  let description = [{
    The `cir.alloca` operation defines a scope-local variable.

    The presence of the `const` attribute indicates that the local variable is
    declared with C/C++ `const` keyword.

    The `dynAllocSize` specifies the size to dynamically allocate on the stack
    and ignores the allocation size based on the original type. This is useful
    when handling VLAs or the `alloca` builtin and is omitted when declaring
    regular local variables.

    The result type is a pointer to the input's type.

    The `return_slot` flag marks the slot that holds the function's return
    value, which CIRGen makes for a function that returns a value. Lowering
    finds the return slot by this flag, never by the alloca's name; a pass
    that copies allocas into another function, such as an inliner, clears it.

    Example:

    ```mlir
    // int count;
    %0 = cir.alloca i32, !cir.ptr<i32>, ["count"] {alignment = 4 : i64}

    // int *ptr;
    %1 = cir.alloca !cir.ptr<i32>, !cir.ptr<!cir.ptr<i32>>, ["ptr"] {alignment = 8 : i64}
    ...
    ```
  }];

  let arguments = (ins
    Optional<CIR_AnyFundamentalIntType>:$dynAllocSize,
    TypeAttr:$allocaType,
    StrAttr:$name,
    UnitAttr:$init,
    UnitAttr:$constant,
    UnitAttr:$return_slot,
    ConfinedAttr<OptionalAttr<I64Attr>, [IntMinValue<0>]>:$alignment,
    OptionalAttr<ArrayAttr>:$annotations
  );

  let results =
      (outs Res<CIR_PointerType,
                "", [MemAlloc<AutomaticAllocationScopeResource>]>:$addr);

  let skipDefaultBuilders = 1;
  let builders = [OpBuilder<(ins "mlir::Type":$addr, "mlir::Type":$allocaType,
                      "llvm::StringRef":$name, "mlir::IntegerAttr":$alignment)>,

                  OpBuilder<(ins "mlir::Type":$addr, "mlir::Type":$allocaType,
                                "llvm::StringRef":$name,
                                "mlir::IntegerAttr":$alignment,
                                "mlir::Value":$dynAllocSize),
                            [{
      if (dynAllocSize)
        $_state.addOperands(dynAllocSize);
      build($_builder, $_state, addr, allocaType, name, alignment);
    }]>];

  let extraClassDeclaration = [{
    // Whether the alloca input type is a pointer.
    bool isPointerType() { return ::mlir::isa<::cir::PointerType>(getAllocaType()); }
    bool isDynamic() { return (bool)getDynAllocSize(); }
  }];

  let assemblyFormat = [{
    $allocaType `,` qualified(type($addr)) `,`
    ($dynAllocSize^ `:` type($dynAllocSize) `,`)?
    `[` custom<AllocaFlags>($name, $init, $constant, $return_slot) `]`
    ($annotations^)? attr-dict
  }];

  let hasCXXABILowering = true;
}

//===----------------------------------------------------------------------===//
// LoadOp
//===----------------------------------------------------------------------===//

def CIR_LoadOp
    : CIR_Op<"load", [TypesMatchWith<
                          "type of 'result' matches pointee type of 'addr'",
                          "addr", "result",
                          "mlir::cast<cir::PointerType>($_self).getPointee()">,
                      DeclareOpInterfaceMethods<PromotableMemOpInterface>,
                      DeclareOpInterfaceMethods<SafeMemorySlotAccessOpInterface>,
                      DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>,
                      DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Load value from memory adddress";
  let description = [{
    `cir.load` reads a value (lvalue to rvalue conversion) given an address
    backed up by a `cir.ptr` type. A unit attribute `deref` can be used to
    mark the resulting value as used by another operation to dereference
    a pointer. A unit attribute `volatile` can be used to indicate a volatile
    loading. Load can be marked atomic by using `atomic(<mem_order>)`.

    `alignment` can be used to specify an alignment that's different from the
    default, which is computed from `result`'s type ABI data layout.

    Example:

    ```mlir

    // Read from local variable, address in %0.
    %1 = cir.load %0 : !cir.ptr<i32>, i32

    // Load address from memory at address %0. %3 is used by at least one
    // operation that dereferences a pointer.
    %3 = cir.load deref %0 : !cir.ptr<!cir.ptr<i32>>

    // Perform a volatile load from address in %0.
    %4 = cir.load volatile %0 : !cir.ptr<i32>, i32

    // Others
    %x = cir.load align(16) atomic(seq_cst) %0 : !cir.ptr<i32>, i32
    ```
  }];

  let arguments =
      (ins CIR_PointerType:$addr,
          UnitAttr:$isDeref, UnitAttr:$is_volatile, UnitAttr:$is_nontemporal,
          OptionalAttr<I64Attr>:$alignment,
          OptionalAttr<CIR_SyncScopeKind>:$sync_scope,
          OptionalAttr<CIR_MemOrder>:$mem_order,
          OptionalAttr<CIR_AnyTBAAAttr>:$tbaa);
  let results = (outs CIR_AnyType:$result);

  let assemblyFormat = [{
    (`deref` $isDeref^)?
    (`volatile` $is_volatile^)?
    (`nontemporal` $is_nontemporal^)?
    (`align` `(` $alignment^ `)`)?
    (`syncscope` `(` $sync_scope^ `)`)?
    (`atomic` `(` $mem_order^ `)`)?
    $addr `:` qualified(type($addr)) `,` type($result) attr-dict
    (`tbaa` `(` $tbaa^ `)`)?
  }];

  // FIXME: add verifier.
}

//===----------------------------------------------------------------------===//
// StoreOp
//===----------------------------------------------------------------------===//

def CIR_StoreOp
    : CIR_Op<"store", [DeclareOpInterfaceMethods<PromotableMemOpInterface>,
                       DeclareOpInterfaceMethods<SafeMemorySlotAccessOpInterface>,
                       DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>,
                       DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Store value to memory address";
  let description = [{
    `cir.store` stores a value (first operand) to the memory address specified
    in the second operand. A unit attribute `volatile` can be used to indicate
    a volatile store. Store's can be marked atomic by using
    `atomic(<mem_order>)`.

    `alignment` can be used to specify an alignment that's different from the
    default, which is computed from `result`'s type ABI data layout.

    Example:

    ```mlir
    // Store a function argument to local storage, address in %0.
    cir.store %arg0, %0 : i32, !cir.ptr<i32>

    // Perform a volatile store into memory location at the address in %0.
    cir.store volatile %arg0, %0 : i32, !cir.ptr<i32>

    // Others
    cir.store align(16) atomic(seq_cst) %x, %addr : i32, !cir.ptr<i32>
    ```
  }];

  let arguments = (ins CIR_AnyType:$value,
      Arg<CIR_PointerType, "the address to store the value">:$addr,
      UnitAttr:$is_volatile, UnitAttr:$is_nontemporal,
      OptionalAttr<I64Attr>:$alignment,
      OptionalAttr<CIR_SyncScopeKind>:$sync_scope,
      OptionalAttr<CIR_MemOrder>:$mem_order,
      OptionalAttr<CIR_AnyTBAAAttr>:$tbaa);

  let assemblyFormat = [{
    (`volatile` $is_volatile^)?
    (`nontemporal` $is_nontemporal^)?
    (`align` `(` $alignment^ `)`)?
    (`syncscope` `(` $sync_scope^ `)`)?
    (`atomic` `(` $mem_order^ `)`)?
    $value `,` $addr attr-dict `:` type($value) `,` qualified(type($addr))
    (`tbaa` `(` $tbaa^ `)`)?
  }];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// ReturnOp
//===----------------------------------------------------------------------===//

defvar CIR_ReturnableScopes = ["FuncOp", "ScopeOp", "IfOp", "SwitchOp",
                               "CaseOp", "DoWhileOp", "WhileOp", "ForOp",
                               "TryOp"];

def CIR_ReturnOp
    : CIR_Op<"return", [ParentOneOf<CIR_ReturnableScopes>, Terminator]> {
  let summary = "Return from function";
  let description = [{
    The "return" operation represents a return operation within a function.
    The operation takes an optional operand and produces no results.
    The operand type must match the signature of the function that contains
    the operation.

    ```mlir
      func @foo() -> i32 {
        ...
        cir.return %0 : i32
      }
    ```
  }];

  // The return operation takes an optional input operand to return. This
  // value must match the return type of the enclosing function.
  let arguments = (ins Variadic<CIR_AnyType>:$input);

  // The return operation only emits the input in the format if it is present.
  let assemblyFormat = "($input^ `:` type($input))? attr-dict ";

  // Allow building a ReturnOp with no return operand.
  let builders = [OpBuilder<(ins), [{ build($_builder, $_state, {}); }]>];

  // Provide extra utility definitions on the c++ operation class definition.
  let extraClassDeclaration = [{
    bool hasOperand() { return getNumOperands() != 0; }
  }];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// IfOp
//===----------------------------------------------------------------------===//

def CIR_IfOp
    : CIR_Op<"if", [DeclareOpInterfaceMethods<
                        RegionBranchOpInterface>,
                    RecursivelySpeculatable, AutomaticAllocationScope,
                    NoRegionArguments]> {
  let summary = "the if-then-else operation";
  let description = [{
    The `cir.if` operation represents an if-then-else construct for
    conditionally executing two regions of code. The operand is a `cir.bool`
    type.

    Examples:

    ```mlir
    cir.if %cond  {
      ...
    } else {
      ...
    }

    cir.if %cond  {
      ...
    }

    cir.if %cond  {
      ...
      cir.br ^a
    ^a:
      cir.yield
    }
    ```

    The 'else' can be omitted. The if/else regions must be terminated. If the
    region has only one block, the terminator can be left out, and `cir.yield`
    terminator will be inserted implictly. Otherwise, the region must be
    explicitly terminated.

    `cir.if` may define values, as `scf.if` does: each `cir.yield` that ends
    a block of either region yields one value per result, and the op's
    results are the values the region that ran yielded. An `if` with results
    has an 'else' region. Its result types follow the condition:

    ```mlir
    %r = cir.if %cond -> !s32i {
      cir.yield %a : !s32i
    } else {
      cir.yield %b : !s32i
    }
    ```
  }];
  let arguments = (ins CIR_BoolType:$condition);
  let results = (outs Variadic<CIR_AnyType>:$results);
  let regions = (region AnyRegion:$thenRegion, AnyRegion:$elseRegion);
  let hasCustomAssemblyFormat = 1;
  let hasVerifier = 1;
  let skipDefaultBuilders = 1;
  let builders = [OpBuilder<(ins "mlir::Value":$cond, "bool":$withElseRegion,
      CArg<"BuilderCallbackRef", "buildTerminatedBody">:$thenBuilder,
      CArg<"BuilderCallbackRef", "nullptr">:$elseBuilder)>,
    OpBuilder<(ins "mlir::TypeRange":$resultTypes, "mlir::Value":$cond,
      "bool":$withElseRegion,
      CArg<"BuilderCallbackRef", "buildTerminatedBody">:$thenBuilder,
      CArg<"BuilderCallbackRef", "nullptr">:$elseBuilder)>];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// ConditionOp
//===----------------------------------------------------------------------===//

def CIR_ConditionOp
    : CIR_Op<"condition", [Terminator, DeclareOpInterfaceMethods<
                                           RegionBranchTerminatorOpInterface,
                                           ["getSuccessorRegions"]>]> {
  let summary = "Loop continuation condition.";
  let description = [{
    The `cir.condition` terminates conditional regions. It takes a single
    `cir.bool` operand and, depending on its value, may branch to different
    regions:

     - When in the `cond` region of a loop, it continues the loop
       if true, or exits it if false.
     - When in the `ready` region of a `cir.await`, it branches to the `resume`
       region when true, and to the `suspend` region when false.

    Example:

    ```mlir
    cir.for cond {
      cir.condition(%val) // Branches to `step` region or exits.
    } body {
      cir.yield
    } step {
      cir.yield
    }

    cir.await(user, ready : {
      cir.condition(%arg0) // Branches to `resume` or `suspend` region.
    }, suspend : {
      [...]
    }, resume : {
      [...]
    },)
    ```
  }];
  let arguments = (ins CIR_BoolType:$condition);
  let assemblyFormat = " `(` $condition `)` attr-dict ";
  let hasVerifier = 1;
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// YieldOp
//===----------------------------------------------------------------------===//

defvar CIR_YieldableScopes = ["ArrayCtor", "ArrayDtor", "AwaitOp", "CallOp",
                              "CaseOp", "DoWhileOp", "DynamicCastOp", "ForOp",
                              "GlobalOp", "IfOp", "ScopeOp", "SwitchOp",
                              "TernaryOp", "WhileOp", "TryOp", "CleanupScopeOp",
                              "LocalStaticInitOp", "ObjDestroyOp",
                              "ObjInitOp"];

def CIR_YieldOp
    : CIR_Op<"yield", [ReturnLike, Terminator, ParentOneOf<CIR_YieldableScopes>,
                       NoMemoryEffect]> {
  let summary = "Represents the default branching behaviour of a region";
  let description = [{
    The `cir.yield` operation terminates regions on different CIR operations,
    and it is used to represent the default branching behaviour of a region.
    Said branching behaviour is determinted by the parent operation. For
    example, a yield in a `switch-case` region implies a fallthrough, while
    a yield in a `cir.if` region implies a branch to the exit block, and so
    on.

    In some cases, it might yield an SSA value and the semantics of how the
    values are yielded is defined by the parent operation. For example, a
    `cir.ternary` operation yields a value from one of its regions.

    As a general rule, `cir.yield` must be explicitly used whenever a region has
    more than one block and no terminator, or within `cir.switch` regions not
    `cir.return` terminated.

    Examples:
    ```mlir
    cir.if %4 {
      ...
      cir.yield
    }

    cir.switch (%5) [
      case (equal, 3) {
        ...
        cir.yield
      }, ...
    ]

    cir.scope {
      ...
      cir.yield
    }

    %x = cir.scope {
      ...
      cir.yield %val
    }

    %y = cir.ternary {
      ...
      cir.yield %val : i32
    } : i32
    ```
  }];

  let arguments = (ins Variadic<CIR_AnyType>:$args);
  let assemblyFormat = "($args^ `:` type($args))? attr-dict";
  let builders = [OpBuilder<(ins), [{ /* nothing to do */ }]>, ];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// BreakOp
//===----------------------------------------------------------------------===//

def CIR_BreakOp : CIR_Op<"break", [Terminator,
    DeclareOpInterfaceMethods<RegionBranchTerminatorOpInterface>]> {
  let summary = "C/C++ `break` statement equivalent";
  let description = [{
    The `cir.break` operation is used to cease the execution of the current loop
    or switch operation and transfer control to the parent operation. It is only
    allowed within a breakable operations (loops and switches).

    As a region-branch terminator, its successor is what it leaves to only
    when the region-branch model can say so exactly or conservatively: in the
    body region of a loop, the loop's exit; directly in a `cir.switch` region,
    the switch's exit; directly in a `cir.case` that is a direct child of a
    switch whose region holds only cases, the case's exit, from which the
    following cases can be skipped to the switch's exit. A `cir.break` nested
    in any other op (a `cir.if`, a `cir.scope`, ...) has no successor: the
    model cannot leave several ops at once, and `cir::hasUnmodeledControlFlow`
    says so for the op that holds it.
  }];
  let assemblyFormat = "attr-dict";
  let hasVerifier = 1;
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// ContinueOp
//===----------------------------------------------------------------------===//

def CIR_ContinueOp : CIR_Op<"continue", [Terminator,
    DeclareOpInterfaceMethods<RegionBranchTerminatorOpInterface>]> {
  let summary = "C/C++ `continue` statement equivalent";
  let description = [{
    The `cir.continue` operation is used to end execution of the current
    iteration of a loop and resume execution beginning at the next iteration.
    It is only allowed within loop regions.

    As a region-branch terminator, a `cir.continue` in the body region of a
    loop goes where the end of the body goes (the step region, or the
    condition). Nested in any other op it has no successor; see `cir.break`.
  }];
  let assemblyFormat = "attr-dict";
  let hasVerifier = 1;
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// Resume
//===----------------------------------------------------------------------===//

def CIR_ResumeOp
    : CIR_Op<"resume", [ReturnLike, Terminator, HasParent<"cir::TryOp">]> {
  let summary = "Resumes execution after not catching exceptions";
  let description = [{
    The `cir.resume` operation handles an uncaught exception scenario.

    Used as the terminator of a `CatchUnwind` region of `cir.try`, where it
    does not receive any arguments (implied from the `cir.try` scope).

    The `rethrow` attribute is used to denote rethrowing behavior for the
    resume operation (versus default termination).

    This operation is used only before the CFG flatterning pass.

    Examples:
    ```mlir
    cir.try {
      cir.yield
    } unwind {
      cir.resume
    }
    ```
  }];

  let arguments = (ins UnitAttr:$rethrow);
  let assemblyFormat = "(`rethrow` $rethrow^)? attr-dict";
  let hasLLVMLowering = false;
}

def CIR_ResumeFlatOp : CIR_Op<"resume.flat", [ReturnLike, Terminator]> {
  let summary = "A flattened version of `cir.resume`";
  let description = [{
    The `cir.resume.flat` operation is a region-less and simplified
    version of the `cir.resume`.

    Its representation is closer to LLVM IR dialect
    than the C/C++ language feature.

    This operation is used only after the CFG flatterning pass.

    Examples:
    ```mlir
    cir.resume.flat %exception_ptr, %type_id
    ```
  }];

  let arguments = (ins CIR_VoidPtrType:$exception_ptr, CIR_UInt32:$type_id);

  let assemblyFormat = [{
    $exception_ptr `,` $type_id
    attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// EhSetjmpOp
//===----------------------------------------------------------------------===//

def CIR_EhSetjmpOp : CIR_Op<"eh.setjmp"> {
  let summary = "CIR setjmp operation";
  let description = [{
    Saves call-site information (e.g., stack pointer, instruction
    pointer, signal mask, and other registers) in memory at `env` for use by
    longjmp(). In this case, setjmp() returns 0. Following a successful
    longjmp(), execution proceeds from cir.eh.setjmp with the operation
    yielding a non-zero value.

    The presence of the `builtin` attribute refers to the setjmp() function;
    the lack of the attribute refers to the _setjmp() function.

    Examples:
    ```mlir
      // Specify setjmp is builtin.
      %0 = cir.eh.setjmp builtin %arg0 : (!cir.ptr<!cir.void>) -> !s32i

      // Specify setjmp is not builtin.
      %0 = cir.eh.setjmp %arg0 : (!cir.ptr<!cir.void>) -> !s32i
    ```
  }];
  let arguments = (ins CIR_PointerType:$env, UnitAttr:$is_builtin);

  let results = (outs CIR_SInt32:$res);

  let assemblyFormat = [{
      (`builtin` $is_builtin^)?
      $env `:` functional-type($env, results) attr-dict
  }];

  let hasLLVMLowering = 0;
}

//===----------------------------------------------------------------------===//
// EhLongjmpOp
//===----------------------------------------------------------------------===//

def CIR_EhLongjmpOp : CIR_Op<"eh.longjmp"> {
  let summary = "CIR longjmp operation";
  let description = [{
    Restore the environment (e.g., stack pointer, instruction pointer,
    signal mask, and other registers) at the time of setjmp() call, by using
    the information saved in `env` by setjmp().

    Examples:
    ```mlir
      cir.eh.longjmp %arg0 : !cir.ptr<!cir.void>
    ```
  }];

  let arguments = (ins CIR_PointerType:$env);

  let assemblyFormat = [{
      $env `:` qualified(type($env)) attr-dict
  }];

  let hasLLVMLowering = 0;
}

//===----------------------------------------------------------------------===//
// ScopeOp
//===----------------------------------------------------------------------===//

def CIR_ScopeOp
    : CIR_Op<"scope", [DeclareOpInterfaceMethods<
                           RegionBranchOpInterface>,
                       RecursivelySpeculatable, AutomaticAllocationScope,
                       NoRegionArguments, RecursiveMemoryEffects]> {
  let summary = "Represents a C/C++ scope";
  let description = [{
    `cir.scope` contains one region and defines a strict "scope" for all new
    values produced within its blocks.

    The region can contain an arbitrary number of blocks but usually defaults
    to one and can optionally return a value (useful for representing values
    coming out of C++ full-expressions) via `cir.yield`:


    ```mlir
    %rvalue = cir.scope {
      ...
      cir.yield %value
    }
    ```

    A scope may yield several values: each `cir.yield` that leaves the scope
    yields one value per result.

    The blocks can be terminated by `cir.yield`, `cir.return` or `cir.throw`.
    If `cir.scope` yields no value, the `cir.yield` can be left out, and
    will be inserted implicitly.

    The scope might also have an associated `cleanup` region, providing code
    that run destruction of automatic variables. Note that in order to lower the
    cleanup region while keeping C++ semantics, all immediate control-flow
    breaking operations not under a children scope should jump to this cleanup
    code.
  }];

  let results = (outs Variadic<CIR_AnyType>:$results);
  let regions = (region AnyRegion:$scopeRegion, AnyRegion:$cleanupRegion);

  let hasFolder = 1;
  let hasVerifier = 1;
  let skipDefaultBuilders = 1;
  let assemblyFormat = [{
    custom<OmittedTerminatorRegion>($scopeRegion, $cleanupRegion) (`:` type($results)^)? attr-dict
  }];

  let extraClassDeclaration = [{
    /// Determine whether the scope is empty, meaning it contains a single block
    /// terminated by a cir.yield.
    bool isEmpty() {
      auto &entry = getScopeRegion().front();
      return getScopeRegion().hasOneBlock() &&
        llvm::isa<YieldOp>(entry.front());
      }
    }];

  let builders = [
      // Scopes for yielding values.
      OpBuilder<(ins "llvm::function_ref<void(mlir::OpBuilder &, mlir::Type &, "
                     "mlir::Location)>":$scopeBuilder)>,
      // Scopes without yielding values.
      OpBuilder<(ins "llvm::function_ref<void(mlir::OpBuilder &, "
                     "mlir::Location)>":$scopeBuilder)>];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// LocalStaticInitOp
//===----------------------------------------------------------------------===//

def CIR_LocalStaticInitOp
    : CIR_Op<"local_static_init", [DeclareOpInterfaceMethods<
                                       RegionBranchOpInterface>,
                                   AutomaticAllocationScope,
                                   NoRegionArguments]> {
  let summary = "Thread-safe dynamic initialization of a function-local static";
  let description = [{
    The first time control passes through the declaration of a function-local
    static with a dynamic initializer, the `$init` region runs once, and other
    threads that reach the declaration meanwhile wait for it (C++
    [stmt.dcl]p3). `$global_name` names the static and `$guard_name` its
    Itanium guard variable.

    The region is part of the enclosing function: the initializer can use the
    function's values, and its exceptions unwind through the function's own
    cleanups. The region ends with `cir.yield`. If it throws, the static stays
    uninitialized and the next pass through the declaration runs it again.

    CIRGen emits this op only under `-fclangir-local-static-init-op`. Without
    the option it emits the guard protocol directly. LoweringPrepare lowers the
    op to the same protocol: the guard-byte fast path, `__cxa_guard_acquire`,
    the region, and `__cxa_guard_release`. The region already holds the
    `__cxa_guard_abort` cleanup. `guard_bit0` says that only bit 0 of the guard
    byte is tested, as the ARM guard-variable ABI requires.

    Example:

    ```mlir
    cir.local_static_init @_ZZ1fvE1x guard @_ZGVZ1fvE1x guard_bit0 {
      %0 = cir.get_global @_ZZ1fvE1x : !cir.ptr<!s32i>
      %1 = cir.call @g() : () -> !s32i
      cir.store %1, %0 : !s32i, !cir.ptr<!s32i>
      cir.yield
    }
    ```
  }];

  let arguments = (ins FlatSymbolRefAttr:$global_name,
                       FlatSymbolRefAttr:$guard_name,
                       UnitAttr:$guard_bit0,
                       UnitAttr:$nosanitize);
  let regions = (region AnyRegion:$init);

  let assemblyFormat = [{
    $global_name `guard` $guard_name (`guard_bit0` $guard_bit0^)?
    (`nosanitize` $nosanitize^)? $init attr-dict
  }];

  let skipDefaultBuilders = 1;
  let builders = [OpBuilder<
      (ins "llvm::StringRef":$globalName, "llvm::StringRef":$guardName,
          "bool":$guardBit0, "bool":$nosanitize,
          "llvm::function_ref<void(mlir::OpBuilder &, mlir::Location)>":$initBuilder),
      [{
      $_state.addAttribute(getGlobalNameAttrName($_state.name),
          mlir::FlatSymbolRefAttr::get($_builder.getContext(), globalName));
      $_state.addAttribute(getGuardNameAttrName($_state.name),
          mlir::FlatSymbolRefAttr::get($_builder.getContext(), guardName));
      if (guardBit0)
        $_state.addAttribute(getGuardBit0AttrName($_state.name),
                             $_builder.getUnitAttr());
      if (nosanitize)
        $_state.addAttribute(getNosanitizeAttrName($_state.name),
                             $_builder.getUnitAttr());
      mlir::OpBuilder::InsertionGuard guard($_builder);
      mlir::Region *initRegion = $_state.addRegion();
      $_builder.createBlock(initRegion);
      initBuilder($_builder, $_state.location);
    }]>];

  let hasVerifier = 1;
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// ObjDestroyOp
//===----------------------------------------------------------------------===//

def CIR_OwnershipClass
    : CIR_I32EnumAttr<"OwnershipClass", "ownership class of a C++ object type",
                      [I32EnumAttrCase<"Custom", 0, "custom">,
                       I32EnumAttrCase<"Value", 1, "value">,
                       I32EnumAttrCase<"Refcounted", 2, "refcounted">,
                       I32EnumAttrCase<"MoveOnly", 3, "move_only">]> {
  let description = [{
    How copies and destruction of objects of a type behave, as CIRGen decides
    it from the AST:

    - `value`: a copy is an equal and independent value, and the destructor
      only releases resources the object owns. libc++ `basic_string` and
      `vector` over `std::allocator`, `optional`, `pair`, `tuple` and `array`
      of value or trivially copyable parts, and classes whose copy, move,
      assignment and destructor are all implicit or defaulted and whose bases
      and fields are value or trivially copyable.
    - `refcounted`: a copy adds an owner of a shared object (`shared_ptr`,
      `weak_ptr`); the owner count is observable.
    - `move_only`: copies are not allowed (`unique_ptr`, or a deleted copy
      constructor).
    - `custom`: anything else. Copies and destruction are calls to code that
      may do anything.
  }];
}

def CIR_ObjDestroyOp
    : CIR_Op<"obj.destroy", [DeclareOpInterfaceMethods<RegionBranchOpInterface>,
                             NoRegionArguments]> {
  let summary = "Compiler-managed destruction of a C++ object";
  let description = [{
    The end of the lifetime of the object at `$addr` that C++ scoping rules
    destroy: an automatic variable, a temporary, a lifetime-extended
    temporary, a partly constructed object on an exception path, or a named
    return value whose return did not happen. The `$body` region holds
    exactly the code that destroys it (a destructor call, or the loop over the
    elements of an array) and ends with `cir.yield`. Analyses treat the
    operation as one destruction of the object; they do not need to look
    inside the body.

    `$ownership` is the ownership class of the object's type. `$dtor` names
    the complete-object destructor when the body is a single direct call to
    it. `eh` marks a destruction on an exception path. `array` marks an array
    object.

    CIRGen emits this operation only under `-mllvm -cir-object-ops`. The
    `cir-expand-object-ops` pass replaces each operation with its body, which
    is the code CIRGen emits without the option. An analysis may empty the
    body of a copy of the operation it works on; an operation with an empty
    body must not be expanded.

    Example:

    ```mlir
    cir.obj.destroy %0 : !cir.ptr<!rec_S> class(custom) dtor(@_ZN1SD1Ev) {
      cir.call @_ZN1SD1Ev(%0) nothrow : (!cir.ptr<!rec_S>) -> ()
      cir.yield
    }
    ```
  }];

  let arguments = (ins CIR_AnyPtrType:$addr,
                       CIR_OwnershipClass:$ownership,
                       OptionalAttr<FlatSymbolRefAttr>:$dtor,
                       UnitAttr:$eh,
                       UnitAttr:$array);
  let regions = (region AnyRegion:$body);

  let assemblyFormat = [{
    $addr `:` qualified(type($addr)) `class` `(` $ownership `)`
    (`dtor` `(` $dtor^ `)`)? (`eh` $eh^)? (`array` $array^)?
    $body attr-dict
  }];

  let hasVerifier = 1;
  let hasLLVMLowering = false;
}

def CIR_ObjInitKind
    : CIR_I32EnumAttr<"ObjInitKind", "kind of a C++ object construction",
                      [I32EnumAttrCase<"Other", 0, "other">,
                       I32EnumAttrCase<"Default", 1, "default">,
                       I32EnumAttrCase<"Copy", 2, "copy">,
                       I32EnumAttrCase<"Move", 3, "move">,
                       I32EnumAttrCase<"Aggregate", 4, "aggregate">]>;

def CIR_ObjInitOp
    : CIR_Op<"obj.init", [DeclareOpInterfaceMethods<RegionBranchOpInterface>,
                          NoRegionArguments]> {
  let summary = "Construction of a complete C++ object";
  let description = [{
    The start of the lifetime of the complete object at `$addr`: the object
    exists once the body completes normally. The `$body` region holds exactly
    the code that calls the constructor, its arguments already evaluated, and
    ends with `cir.yield`. If the body unwinds, no object was built.

    `$kind` says which constructor runs: `default`, `copy` or `move` (then
    `$source` is the address of the object copied or moved from), or `other`.
    `$ownership` is the ownership class of the object's type. `$ctor` names
    the complete-object constructor the body calls.

    Kind `aggregate` is an object that no constructor builds but that is
    built member by member: an aggregate initialization or the captures of a
    lambda. The body holds the code that initializes its members and bases,
    with their own constructions and the cleanups that destroy the ones
    already built if a later one throws; it names no constructor.

    CIRGen emits this operation only under `-mllvm -cir-object-ops`, for
    complete-object constructions it emits as a constructor call; trivial and
    memcpy-equivalent constructions stay as they are. The
    `cir-expand-object-ops` pass replaces each operation with its body. A pass
    may inline the constructor call inside the body; the operation stays the
    start of the object's lifetime. An analysis may empty the body of a copy
    of the operation it works on; an operation with an empty body must not be
    expanded.

    Example:

    ```mlir
    cir.obj.init %1 : !cir.ptr<!rec_S> class(custom) kind(copy)
        from(%0 : !cir.ptr<!rec_S>) ctor(@_ZN1SC1ERKS_) {
      cir.call @_ZN1SC1ERKS_(%1, %0) : (!cir.ptr<!rec_S>, !cir.ptr<!rec_S>) -> ()
      cir.yield
    }
    ```
  }];

  let arguments = (ins CIR_AnyPtrType:$addr,
                       CIR_OwnershipClass:$ownership,
                       CIR_ObjInitKind:$kind,
                       Optional<CIR_AnyPtrType>:$source,
                       OptionalAttr<FlatSymbolRefAttr>:$ctor);
  let regions = (region AnyRegion:$body);

  let assemblyFormat = [{
    $addr `:` qualified(type($addr)) `class` `(` $ownership `)`
    `kind` `(` $kind `)`
    (`from` `(` $source^ `:` qualified(type($source)) `)`)?
    (`ctor` `(` $ctor^ `)`)?
    $body attr-dict
  }];

  let hasVerifier = 1;
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// SwitchOp
//===----------------------------------------------------------------------===//

def CIR_CaseOpKind : CIR_I32EnumAttr<"CaseOpKind", "case kind",
                                     [I32EnumAttrCase<"Default", 0, "default">,
                                      I32EnumAttrCase<"Equal", 1, "equal">,
                                      I32EnumAttrCase<"Anyof", 2, "anyof">,
                                      I32EnumAttrCase<"Range", 3, "range">]>;

def CIR_CaseOp
    : CIR_Op<"case", [DeclareOpInterfaceMethods<
                          RegionBranchOpInterface>,
                      RecursivelySpeculatable, AutomaticAllocationScope]> {
  let summary = "Case operation";
  let description = [{
    The `cir.case` operation represents a case within a C/C++ switch.
    The `cir.case` operation must be in a `cir.switch` operation directly
    or indirectly.

    The `cir.case` have 4 kinds:
    - `equal, <constant>`: equality of the second case operand against the
    condition.
    - `anyof, [constant-list]`: equals to any of the values in a subsequent
    following list.
    - `range, [lower-bound, upper-bound]`: the condition is within the closed
                                           interval.
    - `default`: any other value.

    Each case region must be explicitly terminated.
  }];

  let arguments = (ins ArrayAttr:$value, CIR_CaseOpKind:$kind);
  let regions = (region AnyRegion:$caseRegion);

  let assemblyFormat = "`(` $kind `,` $value `)` $caseRegion attr-dict";

  let skipDefaultBuilders = 1;
  let builders = [OpBuilder<(ins "mlir::ArrayAttr":$value, "CaseOpKind":$kind,
      "mlir::OpBuilder::InsertPoint &":$insertPoint)>];

  let hasLLVMLowering = false;
}

def CIR_SwitchOp
    : CIR_Op<"switch", [SameVariadicOperandSize,
                        DeclareOpInterfaceMethods<
                            RegionBranchOpInterface>,
                        RecursivelySpeculatable, AutomaticAllocationScope,
                        NoRegionArguments, RecursiveMemoryEffects]> {
  let summary = "Switch operation";
  let description = [{
    The `cir.switch` operation represents C/C++ switch functionality for
    conditionally executing multiple regions of code. The operand to an switch
    is an integral condition value.

    Besides taking an integer condition and CIR regions, it also accepts an
    `all_enum_cases_covered` attribute indicating whether all enum cases are 
    handled by the operation. Note that the presence of a default CaseOp does 
    not imply `all_enum_cases_covered`. The original AST switch must explicitly list 
    every enum case.

    The set of `cir.case` operations and their enclosing `cir.switch`
    represent the semantics of a C/C++ switch statement. Users can use
    `collectCases(llvm::SmallVector<CaseOp> &cases)` to collect the `cir.case`
    operation in the `cir.switch` operation easily.

    The `cir.case` operations don't have to be in the region of `cir.switch`
    directly. However, when all the `cir.case` operations live in the region
    of `cir.switch` directly and there are no other operations except the ending
    `cir.yield` operation in the region of `cir.switch` directly, we say the
    `cir.switch` operation is in a simple form. Users can use
    `bool isSimpleForm(llvm::SmallVector<CaseOp> &cases)` member function to
    detect if the `cir.switch` operation is in a simple form. The simple form
    makes it easier for analyses to handle the `cir.switch` operation
    and makes the boundary to give up clear.

    To make the simple form as common as possible, CIR code generation attaches
    operations corresponding to the statements that lives between top level
    cases into the closest `cir.case` operation.

    For example,

    ```
    switch(int cond) {
      case 4:
        a++;
        b++;
      case 5:
        c++;

      ...
    }
    ```

    The statement `b++` is not a sub-statement of the case statement `case 4`.
    But to make the generated `cir.switch` a simple form, we will attach the
    statement `b++` into the closest `cir.case` operation. So that the generated
    code will be like:

    ```
    cir.switch(int cond) {
      cir.case(equal, 4) {
        a++;
        b++;
        cir.yield
      }
      cir.case(equal, 5) {
        c++;
        cir.yield
      }
      ...
    }
    ```

    For the same reason, we will hoist the case statement as the substatement
    of another case statement so that they will be in the same level. For
    example,

    ```
    switch(int cond) {
      case 4:
      default;
      case 5:
        a++;
      ...
    }
    ```

    will be generated as

    ```
    cir.switch(int cond) {
      cir.case(equal, 4) {
        cir.yield
      }
      cir.case(default) {
        cir.yield
      }
      cir.case(equal, 5) {
        a++;
        cir.yield
      }
      ...
    }
    ```

    The cir.switch is not be considered "simple" if any of the following is
    true:
    - There are case statements of the switch statement that are scope
      other than the top level compound statement scope. Note that a case
      statement itself doesn't form a scope.
    - The sub-statement of the switch statement is not a compound statement.
    - There is any code before the first case statement. For example,

    ```
    switch(int cond) {
      l:
        b++;

      case 4:
        a++;
        break;

      case 5:
        goto l;
      ...
    }
    ```

    the generated CIR for this non-simple switch would be:

    ```
    cir.switch(int cond) {
      cir.label "l"
      b++;
      cir.case(4) {
        a++;
        cir.break
      }
      cir.case(5) {
        goto "l"
      }
      cir.yield
    }
    ```
  }];

  let arguments = (ins CIR_IntType:$condition,
      UnitAttr:$all_enum_cases_covered);

  let regions = (region AnyRegion:$body);

  let skipDefaultBuilders = 1;
  let builders = [OpBuilder<(ins "mlir::Value":$condition,
      "BuilderOpStateCallbackRef":$switchBuilder)>];

  let assemblyFormat = [{
    `(` $condition `:` qualified(type($condition)) `)` 
     (`all_enum_cases_covered` $all_enum_cases_covered^)?
    $body
    attr-dict
  }];

  let extraClassDeclaration = [{
    // Collect cases in the switch.
    void collectCases(llvm::SmallVectorImpl<CaseOp> &cases);

    // Check if the switch is in a simple form.
    // If yes, collect the cases to \param cases.
    // This is an expensive and need to be used with caution.
    bool isSimpleForm(llvm::SmallVectorImpl<CaseOp> &cases);
  }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// IsConstantOp
//===----------------------------------------------------------------------===//

def CIR_IsConstantOp : CIR_Op<"is_constant", [Pure]> {
  let summary = "Test for manifest compile-time constant";
  let description = [{
    Returns `true` if the argument is known to be a manifest compile-time
    constant otherwise returns `false`. If the argument is a constant expression
    which refers to a global (the address of which _is_ a constant, but not
    manifest during the compile), then the intrinsic evaluates to `false`.

    This is used to represent `__builtin_constant_p` in cases where the argument
    isn't known to be constant during initial translation of the source code but
    might be proven to be constant after later optimizations.

    Example:
    ```
    %1 = cir.is_constant %2 : !s32i -> !cir.bool
    ```
  }];
  let arguments = (ins CIR_AnyType:$val);
  let results = (outs CIR_BoolType:$result);

  let assemblyFormat = [{
    $val `:` qualified(type($val)) `->` qualified(type($result)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// SwitchFlatOp
//===----------------------------------------------------------------------===//

def CIR_SwitchFlatOp
    : CIR_Op<"switch.flat", [AttrSizedOperandSegments,
                             DeclareOpInterfaceMethods<BranchOpInterface>,
                             Terminator]> {
  let summary = "A flattened version of cir.switch";

  let description = [{
    The `cir.switch.flat` operation is a region-less and simplified
    version of the `cir.switch`.
    Its representation is closer to LLVM IR dialect
    than the C/C++ language feature.
  }];

  let arguments = (ins CIR_IntType:$condition,
      Variadic<AnyType>:$defaultOperands,
      VariadicOfVariadic<AnyType, "case_operand_segments">:$caseOperands,
      ArrayAttr:$caseValues, DenseI32ArrayAttr:$case_operand_segments);

  let successors = (successor AnySuccessor:$defaultDestination,
      VariadicSuccessor<AnySuccessor>:$caseDestinations);

  let assemblyFormat = [{
    $condition `:` type($condition) `,`
    $defaultDestination (`(` $defaultOperands^ `:` type($defaultOperands) `)`)?
    custom<SwitchFlatOpCases>(ref(type($condition)), $caseValues,
                              $caseDestinations, $caseOperands,
                              type($caseOperands))
    attr-dict
  }];

  let builders = [OpBuilder<(ins "mlir::Value":$condition,
      "mlir::Block *":$defaultDestination, "mlir::ValueRange":$defaultOperands,
      CArg<"llvm::ArrayRef<llvm::APInt>", "{}">:$caseValues,
      CArg<"mlir::BlockRange", "{}">:$caseDestinations,
      CArg<"llvm::ArrayRef<mlir::ValueRange>", "{}">:$caseOperands)>];
}

//===----------------------------------------------------------------------===//
// BrOp
//===----------------------------------------------------------------------===//

def CIR_BrOp
    : CIR_Op<"br", [DeclareOpInterfaceMethods<
                        BranchOpInterface, ["getSuccessorForOperands"]>,
                    Pure, Terminator]> {
  let summary = "Unconditional branch";
  let description = [{
    The `cir.br` branches unconditionally to a block. Used to represent C/C++
    goto's and general block branching.

    Note that for source level `goto`'s crossing scope boundaries, those are
    usually represented with the "symbolic" `cir.goto` operation.

    Example:

    ```mlir
      ...
        cir.br ^bb3
      ^bb3:
        cir.return
    ```
  }];

  let builders = [OpBuilder<(ins "mlir::Block *":$dest,
                                CArg<"mlir::ValueRange", "{}">:$destOperands),
                            [{
      $_state.addSuccessors(dest);
      $_state.addOperands(destOperands);
    }]>];

  let arguments = (ins Variadic<CIR_AnyType>:$destOperands);
  let successors = (successor AnySuccessor:$dest);
  let assemblyFormat = [{
    $dest (`(` $destOperands^ `:` type($destOperands) `)`)? attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// GotoOp
//===----------------------------------------------------------------------===//

def CIR_GotoOp : CIR_Op<"goto", [Terminator]> {
  let description = [{

  Transfers control to the specified `label`. This requires a corresponding
  `cir.label` to exist and is used by to represent source level `goto`s
  that jump across region boundaries. Alternatively, `cir.br` is used to
  construct goto's that don't violate such boundaries.

  `cir.goto` is completely symbolic (i.e. it "jumps" on a label that isn't
  yet materialized) and should be taken into account by passes and analysis
  when deciding if it's safe to make some assumptions about a given region
  or basic block.

  Example:
  ```C++
    int test(int x) {
      if (x)
        goto label;
      {
        x = 10;
    label:
        return x;
      }
    }
  ```

  ```mlir
    cir.scope {  // REGION #1
      %2 = cir.load %0 : !cir.ptr<!s32i>, !s32i
      %3 = cir.cast int_to_bool %2 : !s32i -> !cir.bool
      cir.if %3 {
        cir.goto "label"
      }
      }
      cir.scope {  // REGION #2
        %2 = cir.const #cir.int<10> : !s32i
        cir.store %2, %0 : !s32i, !cir.ptr<!s32i>
        cir.br ^bb1
      ^bb1:  // pred: ^bb0
        cir.label "label"
        %3 = cir.load %0 : !cir.ptr<!s32i>, !s32i
        cir.store %3, %1 : !s32i, !cir.ptr<!s32i>
        %4 = cir.load %1 : !cir.ptr<!s32i>, !s32i
        cir.return %4 : !s32i
      }
      cir.unreachable
  ```
  }];
  let arguments = (ins StrAttr:$label);
  let assemblyFormat = [{ $label attr-dict }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// IndirectGotoOp
//===----------------------------------------------------------------------===//

def CIR_IndirectGotoOp : CIR_Op<"indirect_goto", [Terminator]> {
  let description = [{
    Transfers control to a label whose address is computed at runtime.
    This is the CIR representation of C's computed goto (`goto *ptr`).

    Like `cir.goto`, this is a symbolic terminator with no block successors,
    allowing it to be used inside structured regions (if, loop, scope, etc.)
    without creating cross-region block references. The GotoSolver pass
    resolves it after FlattenCFG by replacing it with a `cir.br` to the
    indirect branch dispatch block.

    Example:
    ```mlir
      %addr = cir.load %ptr : !cir.ptr<!cir.ptr<!void>>, !cir.ptr<!void>
      cir.indirect_goto %addr : !cir.ptr<!void>
    ```
  }];
  let arguments = (ins CIR_VoidPtrType:$addr);
  let assemblyFormat = [{ $addr `:` qualified(type($addr)) attr-dict }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// LabelOp
//===----------------------------------------------------------------------===//

// A `cir.label` marks a branch target for a paired `cir.goto`. It has no
// results and is not a terminator/symbol, so MLIR's generic dead-code
// elimination (which keys purely on memory effects) would treat it as
// trivially dead and erase it under `--canonicalize`, orphaning the surviving
// `cir.goto` and breaking `cir.func`'s goto/label consistency check. Declaring
// a write memory effect makes `wouldOpBeTriviallyDead` return false so the
// label survives DCE; the effect also pins its position, preventing spurious
// hoisting/reordering across the branch it anchors.
def CIR_LabelOp : CIR_Op<"label", [MemoryEffects<[MemWrite]>]> {
  let description = [{
    An identifier which may be referred by cir.goto operation
  }];
  let arguments = (ins StrAttr:$label);
  let assemblyFormat = [{ $label attr-dict }];
  let hasVerifier = 1;

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// UnaryOp
//===----------------------------------------------------------------------===//

def CIR_UnaryOpKind : CIR_I32EnumAttr<"UnaryOpKind", "unary operation kind",
                                      [I32EnumAttrCase<"Inc", 0, "inc">,
                                       I32EnumAttrCase<"Dec", 1, "dec">,
                                       I32EnumAttrCase<"Plus", 2, "plus">,
                                       I32EnumAttrCase<"Minus", 3, "minus">,
                                       I32EnumAttrCase<"Not", 4, "not">]>;

def CIR_UnaryOp : CIR_Op<"unary", [Pure, SameOperandsAndResultType]> {
  let summary = "Unary operations";
  let description = [{
    `cir.unary` performs the unary operation according to
    the specified opcode kind: [inc, dec, plus, minus, not].

    It requires one input operand and has one result, both types
    should be the same.

    If the `nsw` (no signed wrap) attribute is present, the result is poison if
    signed overflow occurs.

    ```mlir
    %7 = cir.unary(inc, %1) : i32 -> i32
    %8 = cir.unary(dec, %2) nsw : i32 -> i32
    ```
  }];

  let arguments = (ins Arg<CIR_UnaryOpKind, "unary op kind">:$kind,
      Arg<CIR_AnyType>:$input, UnitAttr:$no_signed_wrap,
      CIR_FastMathFlagsProp:$fastMathFlags);

  let results = (outs CIR_AnyType:$result);

  let assemblyFormat = [{
      `(` $kind `,` $input `)`
      (`nsw` $no_signed_wrap^)?
      ($fastMathFlags^)?
      `:` type($input) `,` type($result) attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// BrCondOp
//===----------------------------------------------------------------------===//

def CIR_BrCondOp
    : CIR_Op<"brcond", [DeclareOpInterfaceMethods<
                            BranchOpInterface, ["getSuccessorForOperands"]>,
                        Pure, Terminator, AttrSizedOperandSegments]> {
  let summary = "Conditional branch";
  let description = [{
    The `cir.brcond %cond, ^bb0, ^bb1` branches to 'bb0' block in case
    %cond (which must be a !cir.bool type) evaluates to true, otherwise
    it branches to 'bb1'.

    Example:

    ```mlir
      ...
        cir.brcond %a, ^bb3, ^bb4
      ^bb3:
        cir.return
      ^bb4:
        cir.yield
    ```
  }];

  let builders = [OpBuilder<
      (ins "mlir::Value":$cond, "mlir::Block *":$destTrue,
          "mlir::Block *":$destFalse,
          CArg<"mlir::ValueRange", "{}">:$destOperandsTrue,
          CArg<"mlir::ValueRange", "{}">:$destOperandsFalse),
      [{
      build($_builder, $_state, cond, destOperandsTrue,
            destOperandsFalse, destTrue, destFalse);
    }]>];

  let arguments = (ins CIR_BoolType:$cond,
      Variadic<CIR_AnyType>:$destOperandsTrue,
      Variadic<CIR_AnyType>:$destOperandsFalse);
  let successors = (successor AnySuccessor:$destTrue, AnySuccessor:$destFalse);
  let assemblyFormat = [{
    $cond
    $destTrue (`(` $destOperandsTrue^ `:` type($destOperandsTrue) `)`)?
    `,`
    $destFalse (`(` $destOperandsFalse^ `:` type($destOperandsFalse) `)`)?
    attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// IndirectBrOp
//===----------------------------------------------------------------------===//

def CIR_IndirectBrOp
    : CIR_Op<"indirect_br", [DeclareOpInterfaceMethods<BranchOpInterface>,
                             SameVariadicOperandSize, Terminator, Pure]> {
  let summary = "Indirect branch";
  let description = [{
    The `cir.indirectbr` operation represents an indirect branch to one of
    several possible successor blocks. The target block is computed from
    the value of the given address operand.

    This operation is typically generated when handling constructs like
    the GCC extension `&&label` combined with an indirect `goto *ptr;`.

    The `poison` attribute is used to mark an `indirectbr` that was created
    but is known to be invalid, for instance when a label address was
    taken but no indirect branch was ever emitted.

    Example:

    ```mlir
      %0 = cir.block_address <@A, "A"> : !cir.ptr<!void>
      cir.indirectbr %0 poison : <!void>, [
      ^bb1
      ]
    ```
  }];

  let arguments = (ins CIR_VoidPtrType:$addr, UnitAttr:$poison,
      VariadicOfVariadic<AnyType, "operand_segments">:$succ_operands,
      DenseI32ArrayAttr:$operand_segments);

  let successors = (successor VariadicSuccessor<AnySuccessor>:$successors);
  let assemblyFormat = [{
    $addr ( `poison` $poison^ )? `:` qualified(type($addr)) `,`
    custom<IndirectBrOpSucessors>(ref(type($addr)),
                                  $successors,
                                  $succ_operands,
                                  type($succ_operands))
    attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// Common loop op definitions
//===----------------------------------------------------------------------===//

class CIR_LoopOpBase<string mnemonic>
    : CIR_Op<mnemonic, [LoopOpInterface, NoRegionArguments]> {
  let arguments = (ins OptionalAttr<DictionaryAttr>:$loopHint);
  let extraClassDefinition = [{
    void $cppClass::getSuccessorRegions(
        mlir::RegionBranchPoint point,
        llvm::SmallVectorImpl<mlir::RegionSuccessor> &regions) {
      LoopOpInterface::getLoopOpSuccessorRegions(*this, point, regions);
    }
    llvm::SmallVector<Region *> $cppClass::getLoopRegions() {
      return {&getBody()};
    }
  }];
}

//===----------------------------------------------------------------------===//
// While & DoWhileOp
//===----------------------------------------------------------------------===//

class CIR_WhileOpBase<string mnemonic> : CIR_LoopOpBase<mnemonic> {
  defvar isWhile = !eq(mnemonic, "while");
  let summary = "C/C++ "#!if(isWhile, "while", "do-while")#" loop";
  let builders = [OpBuilder<(ins "BuilderCallbackRef":$condBuilder,
                                "BuilderCallbackRef":$bodyBuilder),
                            [{
        mlir::OpBuilder::InsertionGuard guard($_builder);
        $_builder.createBlock($_state.addRegion());
      }]#!if(isWhile, [{
        condBuilder($_builder, $_state.location);
        $_builder.createBlock($_state.addRegion());
        bodyBuilder($_builder, $_state.location);
      }],
             [{
        bodyBuilder($_builder, $_state.location);
        $_builder.createBlock($_state.addRegion());
        condBuilder($_builder, $_state.location);
      }])>];
}

def CIR_WhileOp : CIR_WhileOpBase<"while"> {
  let regions = (region SizedRegion<1>:$cond, MinSizedRegion<1>:$body);
  let assemblyFormat = "$cond `do` $body attr-dict";

  let description = [{
    Represents a C/C++ while loop. It consists of two regions:

     - `cond`: single block region with the loop's condition. Should be
     terminated with a `cir.condition` operation.
     - `body`: contains the loop body and an arbitrary number of blocks.

    Example:

    ```mlir
    cir.while {
      cir.break
    ^bb2:
      cir.yield
    } do {
      cir.condition %cond : cir.bool
    }
    ```
  }];

  let hasLLVMLowering = false;
}

def CIR_DoWhileOp : CIR_WhileOpBase<"do"> {
  let regions = (region MinSizedRegion<1>:$body, SizedRegion<1>:$cond);
  let assemblyFormat = " $body `while` $cond attr-dict";

  let extraClassDeclaration = [{
    mlir::Region &getEntry() { return getBody(); }
  }];

  let description = [{
    Represents a C/C++ do-while loop. Identical to `cir.while` but the
    condition is evaluated after the body.

    Example:

    ```mlir
    cir.do {
      cir.break
    ^bb2:
      cir.yield
    } while {
      cir.condition %cond : cir.bool
    }
    ```
  }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// ForOp
//===----------------------------------------------------------------------===//

def CIR_ForOp : CIR_LoopOpBase<"for"> {
  let summary = "C/C++ for loop counterpart";
  let description = [{
    Represents a C/C++ for loop. It consists of three regions:

     - `cond`: single block region with the loop's condition. Should be
     terminated with a `cir.condition` operation.
     - `body`: contains the loop body and an arbitrary number of blocks.
     - `step`: single block region with the loop's step.

    Example:

    ```mlir
    cir.for cond {
      cir.condition(%val)
    } body {
      cir.break
    ^bb2:
      cir.yield
    } step {
      cir.yield
    }
    ```
  }];

  let regions = (region SizedRegion<1>:$cond, MinSizedRegion<1>:$body,
      SizedRegion<1>:$step);
  let assemblyFormat = [{
    `:` `cond` $cond
    `body` $body
    `step` $step
    attr-dict
  }];

  let builders = [OpBuilder<(ins "llvm::function_ref<void(mlir::OpBuilder &, "
                                 "mlir::Location)>":$condBuilder,
                                "llvm::function_ref<void(mlir::OpBuilder &, "
                                "mlir::Location)>":$bodyBuilder,
                                "llvm::function_ref<void(mlir::OpBuilder &, "
                                "mlir::Location)>":$stepBuilder),
                            [{
        mlir::OpBuilder::InsertionGuard guard($_builder);

        // Build condition region.
        $_builder.createBlock($_state.addRegion());
        condBuilder($_builder, $_state.location);

        // Build body region.
        $_builder.createBlock($_state.addRegion());
        bodyBuilder($_builder, $_state.location);

        // Build step region.
        $_builder.createBlock($_state.addRegion());
        stepBuilder($_builder, $_state.location);
      }]>];

  let extraClassDeclaration = [{
    mlir::Region *maybeGetStep() { return &getStep(); }
    llvm::SmallVector<mlir::Region *> getRegionsInExecutionOrder() {
      return llvm::SmallVector<mlir::Region *, 3>{&getCond(), &getBody(), &getStep()};
    }
  }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// CmpOp
//===----------------------------------------------------------------------===//

def CIR_CmpOpKind
    : CIR_I32EnumAttr<"CmpOpKind", "compare operation kind",
                      [I32EnumAttrCase<"lt", 0>, I32EnumAttrCase<"le", 1>,
                       I32EnumAttrCase<"gt", 2>, I32EnumAttrCase<"ge", 3>,
                       I32EnumAttrCase<"eq", 4>, I32EnumAttrCase<"ne", 5>,
                       I32EnumAttrCase<"fone", 6>, I32EnumAttrCase<"funo", 7>,
                       I32EnumAttrCase<"fugt", 8>,
                       I32EnumAttrCase<"fuge", 9>,
                       I32EnumAttrCase<"fult", 10>,
                       I32EnumAttrCase<"fule", 11>,
                       I32EnumAttrCase<"ford", 12>,
                       I32EnumAttrCase<"fueq", 13>]>;

def CIR_CmpOp : CIR_Op<"cmp", [Pure, SameTypeOperands]> {
  let summary = "Compare values two values and produce a boolean result";
  let description = [{
    `cir.cmp` compares two input operands of the same type and produces a
    `cir.bool` result. The kinds of comparison available are:
    [lt,gt,ge,eq,ne]

    ```mlir
    %7 = cir.cmp(gt, %1, %2) : i32, !cir.bool
    ```
  }];

  let arguments = (ins CIR_CmpOpKind:$kind, CIR_AnyType:$lhs, CIR_AnyType:$rhs,
      CIR_FastMathFlagsProp:$fastMathFlags);

  let results = (outs CIR_BoolType:$result);

  let assemblyFormat = [{
    `(` $kind `,` $lhs `,` $rhs  `)` ($fastMathFlags^)?
    `:` type($lhs) `,` type($result) attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
  let hasCXXABILowering = true;
}

//===----------------------------------------------------------------------===//
// CmpThreeWayOp
//===----------------------------------------------------------------------===//

def CIR_CmpThreeWayOp : CIR_Op<"cmp3way", [Pure, SameTypeOperands]> {
  let summary = "Compare two values with C++ three-way comparison semantics";
  let description = [{
    The `cir.cmp3way` operation models the `<=>` operator in C++20. It takes two
    operands with the same type and produces a result indicating the ordering
    between the two input operands.

    The result of the operation is a signed integer that indicates the ordering
    between the two input operands.

    There are two kinds of ordering: strong ordering and partial ordering.
    Comparing different types of values yields different kinds of orderings.
    The `info` parameter gives the ordering kind and other necessary information
    about the comparison.

    Example:

    ```mlir
    !s32i = !cir.int<s, 32>

    #cmp3way_strong = #cmp3way_info<strong, lt = -1, eq = 0, gt = 1>
    #cmp3way_partial = #cmp3way_info<strong, lt = -1, eq = 0, gt = 1, unordered = 2>

    %0 = cir.const #cir.int<0> : !s32i
    %1 = cir.const #cir.int<1> : !s32i
    %2 = cir.cmp3way(%0 : !s32i, %1, #cmp3way_strong) : !s8i

    %3 = cir.const #cir.fp<0.0> : !cir.float
    %4 = cir.const #cir.fp<1.0> : !cir.float
    %5 = cir.cmp3way(%3 : !cir.float, %4, #cmp3way_partial) : !s8i
    ```
  }];

  let arguments = (ins CIR_AnyType:$lhs, CIR_AnyType:$rhs,
      CIR_CmpThreeWayInfoAttr:$info);

  let results = (outs CIR_AnySIntType:$result);

  let assemblyFormat = [{
    `(` $lhs `:` type($lhs) `,` $rhs `,` qualified($info) `)`
    `:` type($result) attr-dict
  }];

  let extraClassDeclaration = [{
    /// Determine whether this three-way comparison produces a strong ordering.
    bool isStrongOrdering() {
      return getInfo().getOrdering() == cir::CmpOrdering::Strong;
    }

    /// Determine whether this three-way comparison compares integral operands.
    bool isIntegralComparison() {
      return mlir::isa<cir::IntType>(getLhs().getType());
    }
  }];
}

//===----------------------------------------------------------------------===//
// BinOpOverflowOp
//===----------------------------------------------------------------------===//

def CIR_BinOpOverflowKind
    : CIR_I32EnumAttr<
          "BinOpOverflowKind", "checked binary arithmetic operation kind",
          [I32EnumAttrCase<"Add", 0, "add">, I32EnumAttrCase<"Sub", 1, "sub">,
           I32EnumAttrCase<"Mul", 2, "mul">]>;

def CIR_BinOpOverflowOp : CIR_Op<"binop.overflow", [Pure, SameTypeOperands]> {
  let summary = "Perform binary integral arithmetic with overflow checking";
  let description = [{
    `cir.binop.overflow` performs binary arithmetic operations with overflow
    checking on integral operands.

    The `kind` argument specifies the kind of arithmetic operation to perform.
    It can be either `add`, `sub`, or `mul`. The `lhs` and `rhs` arguments
    specify the input operands of the arithmetic operation. The types of `lhs`
    and `rhs` must be the same.

    `cir.binop.overflow` produces two SSA values. `result` is the result of the
    arithmetic operation truncated to its specified type. `overflow` is a
    boolean value indicating whether overflow happens during the operation.

    The exact semantic of this operation is as follows:

      - `lhs` and `rhs` are promoted to an imaginary integral type that has
        infinite precision.
      - The arithmetic operation is performed on the promoted operands.
      - The infinite-precision result is truncated to the type of `result`. The
        truncated result is assigned to `result`.
      - If the truncated result is equal to the un-truncated result, `overflow`
        is assigned to false. Otherwise, `overflow` is assigned to true.
  }];

  let arguments = (ins CIR_BinOpOverflowKind:$kind, CIR_IntType:$lhs,
      CIR_IntType:$rhs);

  let results = (outs CIR_IntType:$result, CIR_BoolType:$overflow);

  let assemblyFormat = [{
    `(` $kind `,` $lhs `,` $rhs `)` `:` qualified(type($lhs)) `,`
    `(` qualified(type($result)) `,` qualified(type($overflow)) `)`
    attr-dict
  }];

  let builders = [OpBuilder<(ins "cir::IntType":$resultTy,
                                "cir::BinOpOverflowKind":$kind,
                                "mlir::Value":$lhs, "mlir::Value":$rhs),
                            [{
      auto overflowTy = cir::BoolType::get($_builder.getContext());
      build($_builder, $_state, resultTy, overflowTy, kind, lhs, rhs);
    }]>];

  let extraLLVMLoweringPatternDecl = [{
    static std::string getLLVMIntrinName(cir::BinOpOverflowKind opKind,
                                         bool isSigned, unsigned width);

    struct EncompassedTypeInfo {
      bool sign;
      unsigned width;
    };

    static EncompassedTypeInfo computeEncompassedTypeWidth(cir::IntType operandTy,
                                                           cir::IntType resultTy);
  }];
}

//===----------------------------------------------------------------------===//
// Floating-point constraint enums for constrained FP operations
//===----------------------------------------------------------------------===//

// Matches llvm::fp::ExceptionBehavior and LLVM's fpexcept metadata.
def CIR_FPExceptionBehavior
    : CIR_I32EnumAttr<
          "FPExceptionBehavior",
          "floating-point exception behavior",
          [I32EnumAttrCase<"Ignore", 0, "fpexcept.ignore">,
           I32EnumAttrCase<"MayTrap", 1, "fpexcept.maytrap">,
           I32EnumAttrCase<"Strict", 2, "fpexcept.strict">]>;

// Matches llvm::RoundingMode values used by constrained FP intrinsics.
def CIR_RoundingMode
    : CIR_I32EnumAttr<
          "RoundingMode", "floating-point rounding mode",
          [I32EnumAttrCase<"TowardZero", 0, "round.towardzero">,
           I32EnumAttrCase<"NearestTiesToEven", 1, "round.tonearest">,
           I32EnumAttrCase<"TowardPositive", 2, "round.upward">,
           I32EnumAttrCase<"TowardNegative", 3, "round.downward">,
           I32EnumAttrCase<"NearestTiesToAway", 4, "round.tonearestaway">,
           I32EnumAttrCase<"Dynamic", 7, "round.dynamic">]>;

//===----------------------------------------------------------------------===//
// BinOp
//===----------------------------------------------------------------------===//

// FIXME: represent Commutative, Idempotent traits for appropriate binops
def CIR_BinOpKind
    : CIR_I32EnumAttr<
          "BinOpKind", "binary operation (arith and logic) kind",
          [I32EnumAttrCase<"Mul", 0, "mul">, I32EnumAttrCase<"Div", 1, "div">,
           I32EnumAttrCase<"Rem", 2, "rem">, I32EnumAttrCase<"Add", 3, "add">,
           I32EnumAttrCase<"Sub", 4, "sub">, I32EnumAttrCase<"And", 5, "and">,
           I32EnumAttrCase<"Xor", 6, "xor">, I32EnumAttrCase<"Or", 7, "or">,
           I32EnumAttrCase<"Max", 8, "max">]>;

def CIR_BinOp
    : CIR_Op<"binop", [Pure, SameTypeOperands, SameOperandsAndResultType]> {
  let summary = "Binary operations (arith and logic)";
  let description = [{
    cir.binop performs the binary operation according to
    the specified opcode kind: [mul, div, rem, add, sub,
    and, xor, or, max].

    It requires two input operands and has one result, all types
    should be the same.

    If the `nsw` (no signed wrap) or `nuw` (no unsigned wrap) attributes are
    present, the result is poison if signed or unsigned overflow occurs
    (respectively).

    If the `sat` (saturated) attribute is present, the result is clamped to
    the maximum value representatable by the type if it would otherwise
    exceed that value and is clamped to the minimum representable value if
    it would otherwise be below that value.

    ```mlir
    %5 = cir.binop(add, %1, %2) : !s32i
    %6 = cir.binop(mul, %1, %2) : !u8i
    %7 = cir.binop(add, %1, %2) nsw : !s32i
    %8 = cir.binop(add, %3, %4) nuw : !u32i
    %9 = cir.binop(add, %1, %2) sat : !s32i
    ```
  }];

  let arguments = (ins CIR_BinOpKind:$kind, CIR_AnyType:$lhs, CIR_AnyType:$rhs,
      UnitAttr:$no_unsigned_wrap, UnitAttr:$no_signed_wrap,
      UnitAttr:$saturated, CIR_FastMathFlagsProp:$fastMathFlags,
      OptionalAttr<CIR_FPExceptionBehavior>:$fpExceptionBehavior,
      OptionalAttr<CIR_RoundingMode>:$roundingMode);

  // TODO: get more accurate than CIR_AnyType
  let results = (outs CIR_AnyType:$result);

  let assemblyFormat = [{
    `(` $kind `,` $lhs `,` $rhs  `)`
    (`nsw` $no_signed_wrap^)?
    (`nuw` $no_unsigned_wrap^)?
    (`sat` $saturated^)?
    ($fastMathFlags^)?
    `:` type($lhs) attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;

  let extraLLVMLoweringPatternDecl = [{
    mlir::LLVM::IntegerOverflowFlags getIntOverflowFlag(cir::BinOp op) const;
  }];
}

//===----------------------------------------------------------------------===//
// ShiftOp
//===----------------------------------------------------------------------===//

def CIR_ShiftOp : CIR_Op<"shift", [Pure]> {
  let summary = "Shift";
  let description = [{
    The `cir.shift` operation performs a bitwise shift, either to the left or to
    the right, based on the first operand. The second operand specifies the
    value to be shifted, and the third operand determines the number of
    positions by which the shift is applied, They must be either all vector of
    integer type, or all integer type. If they are vectors, each vector element of
    the shift target is shifted by the corresponding shift amount in
    the shift amount vector.

    ```mlir
    %res = cir.shift(left, %lhs : !u64i, %amount : !s32i) -> !u64i
    %new_vec = cir.shift(left, %lhs : !cir.vector<2 x !s32i>, %rhs :
        !cir.vector<2 x !s32i>) -> !cir.vector<2 x !s32i>
    ```
  }];

  let arguments = (ins CIR_AnyIntOrVecOfIntType:$value,
      CIR_AnyIntOrVecOfIntType:$amount, UnitAttr:$isShiftleft);

  let results = (outs CIR_AnyIntOrVecOfIntType:$result);

  let assemblyFormat = [{
    `(`
      (`left` $isShiftleft^) : (```right`)?
      `,` $value `:` type($value)
      `,` $amount `:` type($amount)
    `)` `->` type($result) attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// SelectOp
//===----------------------------------------------------------------------===//

def CIR_SelectOp
    : CIR_Op<"select", [Pure, AllTypesMatch<["true_value", "false_value",
                                             "result"]>]> {
  let summary = "Yield one of two values based on a boolean value";
  let description = [{
    The `cir.select` operation takes three operands. The first operand
    `condition` is either a boolean value of type `!cir.bool` or a boolean
    vector of type `!cir.bool`.  The second and the third operand can be of
    any CIR types, but their types must be the same. If the first operand 
    is `true`, the operation yields its second operand. Otherwise, the
    operation yields its third operand.

    In the case where the first operand is a boolean vector, then the second 
    and third operand needs to also be of some vectors of the same type to
    each other and that the number of elements of all three operands needs to 
    be the same as well.

    Example:

    ```mlir
    %0 = cir.const #cir.bool<true> : !cir.bool
    %1 = cir.const #cir.int<42> : !s32i
    %2 = cir.const #cir.int<72> : !s32i
    %3 = cir.select if %0 then %1 else %2 : (!cir.bool, !s32i, !s32i) -> !s32i
    ```
  }];

  let arguments = (ins CIR_ScalarOrVectorOf<CIR_BoolType>:$condition,
      CIR_AnyType:$true_value, CIR_AnyType:$false_value,
      CIR_FastMathFlagsProp:$fastMathFlags);

  let results = (outs CIR_AnyType:$result);

  let assemblyFormat = [{
    `if` $condition `then` $true_value `else` $false_value
    ($fastMathFlags^)?
    `:` `(`
      qualified(type($condition)) `,`
      qualified(type($true_value)) `,`
      qualified(type($false_value))
    `)` `->` qualified(type($result)) attr-dict
  }];

  let hasFolder = 1;
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// TernaryOp
//===----------------------------------------------------------------------===//

def CIR_TernaryOp
    : CIR_Op<"ternary", [DeclareOpInterfaceMethods<
                             RegionBranchOpInterface>,
                         RecursivelySpeculatable, AutomaticAllocationScope,
                         NoRegionArguments]> {
  let summary = "The `cond ? a : b` C/C++ ternary operation";
  let description = [{
    The `cir.ternary` operation represents C/C++ ternary, much like a `select`
    operation. The first argument is a `cir.bool` condition to evaluate, followed
    by two regions to execute (true or false). This is different from `cir.if`
    since each region is one block sized and the `cir.yield` closing the block
    scope should have one argument.

    `cir.ternary` also represents the GNU binary conditional operator ?: which
    reuses the parent operation for both the condition and the true branch to
    evaluate it only once.

    A ternary may yield more values than the expression's: each region's
    `cir.yield` yields one value per result, and the expression's value, if
    it has one, is the first.

    Example:

    ```mlir
    // cond = a && b;

    %x = cir.ternary (%cond, true_region {
      ...
      cir.yield %a : i32
    }, false_region {
      ...
      cir.yield %b : i32
    }) -> i32
    ```
  }];
  let arguments = (ins CIR_BoolType:$cond,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let regions = (region AnyRegion:$trueRegion, AnyRegion:$falseRegion);
  let results = (outs Variadic<CIR_AnyType>:$results);

  let extraClassDeclaration = [{
    /// The value of the conditional expression, the first result: null for
    /// a ternary that yields none.
    mlir::Value getResult() {
      return getNumResults() ? getOperation()->getResult(0) : mlir::Value();
    }
  }];

  let skipDefaultBuilders = 1;
  let builders = [OpBuilder<(ins "mlir::Value":$cond,
      "llvm::function_ref<void(mlir::OpBuilder &, "
      "mlir::Location)>":$trueBuilder,
      "llvm::function_ref<void(mlir::OpBuilder &, "
      "mlir::Location)>":$falseBuilder)>];

  let assemblyFormat = [{
    `(` $cond `,`
      `true` $trueRegion `,`
      `false` $falseRegion
    `)` ($fastMathFlags^)? `:` functional-type(operands, results) attr-dict
  }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// GlobalOp
//===----------------------------------------------------------------------===//

// Linkage types. This is currently a replay of llvm/IR/GlobalValue.h, this is
// currently handy as part of forwarding appropriate linkage types for LLVM
// lowering, specially useful for C++ support.

/// An enumeration for the kinds of linkage for global values.
def CIR_GlobalLinkageKind
    : CIR_I32EnumAttr<
          "GlobalLinkageKind", "linkage kind",
          [
              // Externally visible function
              I32EnumAttrCase<"ExternalLinkage", 0, "external">,
              // Available for inspection, not emission.
              I32EnumAttrCase<"AvailableExternallyLinkage", 1,
                              "available_externally">,
              // Keep one copy of function when linking (inline)
              I32EnumAttrCase<"LinkOnceAnyLinkage", 2, "linkonce">,
              // Same, but only replaced by something equivalent.
              I32EnumAttrCase<"LinkOnceODRLinkage", 3, "linkonce_odr">,
              // Keep one copy of named function when linking (weak)
              I32EnumAttrCase<"WeakAnyLinkage", 4, "weak">,
              // Same, but only replaced by something equivalent.
              I32EnumAttrCase<"WeakODRLinkage", 5, "weak_odr">,
              // TODO: should we add something like appending linkage too?
              // Special purpose, only applies to global arrays
              // I32EnumAttrCase<"AppendingLinkage", 6, "appending">,
              // Rename collisions when linking (static functions).
              I32EnumAttrCase<"InternalLinkage", 7, "internal">,
              // Like Internal, but omit from symbol table, prefix it with
              // "cir_" to prevent clash with MLIR's symbol "private".
              I32EnumAttrCase<"PrivateLinkage", 8, "cir_private">,
              // ExternalWeak linkage description.
              I32EnumAttrCase<"ExternalWeakLinkage", 9, "extern_weak">,
              // Tentative definitions.
              I32EnumAttrCase<"CommonLinkage", 10, "common">]>;

// TODO(CIR): For starters, cir.global has only name and type.  The other
// properties of a global variable will be added over time as more of ClangIR
// is upstreamed.

def CIR_TLSModel
    : CIR_I32EnumAttr<"TLS_Model", "TLS model",
                      [I32EnumAttrCase<"GeneralDynamic", 0, "tls_dyn">,
                       I32EnumAttrCase<"LocalDynamic", 1, "tls_local_dyn">,
                       I32EnumAttrCase<"InitialExec", 2, "tls_init_exec">,
                       I32EnumAttrCase<"LocalExec", 3, "tls_local_exec">]>;

def CIR_GlobalOp
    : CIR_Op<"global", [DeclareOpInterfaceMethods<
                            RegionBranchOpInterface>,
                        DeclareOpInterfaceMethods<CIRGlobalValueInterface>,
                        NoRegionArguments]> {
  let summary = "Declare or define a global variable";
  let description = [{
    The `cir.global` operation declares or defines a named global variable.

    The backing memory for the variable is allocated statically and is
    described by the type of the variable.

    The `linkage` tracks C/C++ linkage types, currently very similar to LLVM's.
    Symbol visibility in `sym_visibility` is defined in terms of MLIR's visibility
    and verified to be in accordance to `linkage`.
  }];

  // Note that both sym_name and sym_visibility are tied to Symbol trait.
  // TODO: sym_visibility can possibly be represented by implementing the
  // necessary Symbol's interface in terms of linkage instead.
  let arguments = (ins SymbolNameAttr:$sym_name,
      DefaultValuedAttr<CIR_VisibilityAttr,
                        "VisibilityKind::Default">:$global_visibility,
      OptionalAttr<StrAttr>:$sym_visibility, TypeAttr:$sym_type,
      CIR_GlobalLinkageKind:$linkage, OptionalAttr<CIR_TLSModel>:$tls_model,
      OptionalAttr<AnyAttr>:$initial_value, UnitAttr:$comdat,
      UnitAttr:$constant, UnitAttr:$dso_local, OptionalAttr<I64Attr>:$alignment,
      OptionalAttr<StrAttr>:$section, OptionalAttr<ArrayAttr>:$annotations,
      OptionalAttr<I32Attr>:$init_priority,
      OptionalAttr<MemorySpaceAttrInterface>:$addr_space);

  let regions = (region MaxSizedRegion<1>:$ctorRegion,
      MaxSizedRegion<1>:$dtorRegion);

  let assemblyFormat = [{
    ($sym_visibility^)?
    custom<CIRVisibilityAttr>($global_visibility)
    (`constant` $constant^)?
    $linkage
    (`comdat` $comdat^)?
    ($tls_model^)?
    (`dso_local` $dso_local^)?
    custom<GlobalAddressSpaceValue>($addr_space)
    $sym_name
    custom<GlobalOpTypeAndInitialValue>($sym_type, $initial_value,
                                        $ctorRegion, $dtorRegion)
    ($annotations^)?
    (`init_priority` `(` $init_priority^ `)`)?
    attr-dict
  }];

  let extraClassDeclaration = [{
    bool isDeclaration() {
      return !getInitialValue() && getCtorRegion().empty() && getDtorRegion().empty();
    }
    bool hasInitializer() { return !isDeclaration(); }
  }];

  let skipDefaultBuilders = 1;

  let builders = [OpBuilder<(ins "llvm::StringRef":$sym_name,
      "mlir::Type":$sym_type, CArg<"bool", "false">:$isConstant,
      // CIR defaults to external linkage.
      CArg<"cir::GlobalLinkageKind",
           "cir::GlobalLinkageKind::ExternalLinkage">:$linkage,
      CArg<"llvm::function_ref<void(mlir::OpBuilder &, mlir::Location)>",
           "nullptr">:$ctorBuilder,
      CArg<"llvm::function_ref<void(mlir::OpBuilder &, mlir::Location)>",
           "nullptr">:$dtorBuilder)>];

  let hasVerifier = 1;

  let hasCXXABILowering = true;

  let isLLVMLoweringRecursive = true;
  let extraLLVMLoweringPatternDecl = [{
    mlir::LogicalResult matchAndRewriteRegionInitializedGlobal(
      cir::GlobalOp op, mlir::Attribute init,
      mlir::ConversionPatternRewriter &rewriter,
      mlir::Type initType = {}) const;

    void setupRegionInitializedLLVMGlobalOp(
        cir::GlobalOp op, mlir::ConversionPatternRewriter &rewriter,
        mlir::Type llvmTypeOverride = {}) const;

    mutable mlir::LLVM::ComdatOp comdatOp = nullptr;
    mlir::SymbolRefAttr getComdatAttr(cir::GlobalOp &op,
                                      mlir::OpBuilder &builder) const;
  }];
}

//===----------------------------------------------------------------------===//
// AliasOp
//===----------------------------------------------------------------------===//

def CIR_AliasOp : CIR_Op<"alias", [Symbol]> {
  let summary = "Define a global alias";
  let description = [{
    The `cir.alias` operation defines a global alias for a function or variable.
    The alias refers to another symbol (the aliasee) and can have its own
    linkage and visibility.

    Example:
    ```mlir
    cir.alias external @alias_name = @target_name : !cir.func<i32 (i32)>
    ```
  }];

  let arguments = (ins SymbolNameAttr:$sym_name,
      FlatSymbolRefAttr:$aliasee,
      TypeAttr:$sym_type,
      CIR_GlobalLinkageKind:$linkage,
      DefaultValuedAttr<CIR_VisibilityAttr,
                        "VisibilityKind::Default">:$global_visibility,
      UnitAttr:$dso_local,
      UnitAttr:$weak,
      UnitAttr:$is_ifunc,
      OptionalAttr<CIR_TLSModel>:$tls_model);

  let assemblyFormat = [{
    $linkage
    (`dso_local` $dso_local^)?
    (`weak` $weak^)?
    (`ifunc` $is_ifunc^)?
    ($tls_model^)?
    $sym_name `=` $aliasee `:` $sym_type attr-dict
  }];

  let hasVerifier = 0;
}

//===----------------------------------------------------------------------===//
// GetGlobalOp
//===----------------------------------------------------------------------===//

def CIR_GetGlobalOp
    : CIR_Op<"get_global", [
          DeclareOpInterfaceMethods<MemoryEffectsOpInterface>,
          DeclareOpInterfaceMethods<ConditionallySpeculatable>,
          DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Get the address of a global variable";
  let description = [{
    The `cir.get_global` operation retrieves the address pointing to a
    named global variable. If the global variable is marked constant, writing
    to the resulting address (such as through a `cir.store` operation) is
    undefined. The resulting type must always be a `!cir.ptr<...>` type with the
    same address space as the global variable.

    Addresses of thread local globals can only be retrieved if this operation
    is marked `thread_local`, which indicates the address isn't constant.

    `tls_init` marks the access in a thread-local variable's wrapper function
    (`_ZTW`) before LoweringPrepare, when the variable has a dynamic
    initializer or a destructor: LoweringPrepare puts the call to the
    initializer (`_ZTH`) in front of it, so until then the access stands for
    code that runs. Such an access reads and writes memory and is not
    speculatable. LoweringPrepare clears the mark; every other `get_global`
    has no memory effects and is speculatable.

    Example:
    ```mlir
    %x = cir.get_global @gv : !cir.ptr<i32>
    ...
    %y = cir.get_global thread_local @tls_gv : !cir.ptr<i32>
    %z = cir.get_global thread_local tls_init @tls_dyn : !cir.ptr<i32>
    ```
  }];

  let arguments = (ins FlatSymbolRefAttr:$name, UnitAttr:$tls,
      UnitAttr:$tls_init);
  let results = (outs Res<CIR_PointerType, "", []>:$addr);

  let assemblyFormat = [{
    (`thread_local` $tls^)?
    (`tls_init` $tls_init^)?
    $name `:` qualified(type($addr)) attr-dict
  }];

  // Bytecode written before `tls_init` existed stays readable: `tls_init`
  // shares the `tls` slot (see readProperties).
  let useCustomPropertiesEncoding = 1;

  let extraClassDeclaration = [{
    /// Whether the access may run the variable's initializer: LoweringPrepare
    /// has still to put the `_ZTH` call in front of it.
    bool mayRunInitializer() { return getTlsInit(); }
  }];
}

//===----------------------------------------------------------------------===//
// VTableAddrPointOp
//===----------------------------------------------------------------------===//

def CIR_VTableAddrPointOp
    : CIR_Op<"vtable.address_point", [Pure, DeclareOpInterfaceMethods<
                                                SymbolUserOpInterface>]> {
  let summary = "Get the vtable (global variable) address point";
  let description = [{
    The `vtable.address_point` operation retrieves the "effective" address
    (address point) of a C++ virtual table. An object internal `__vptr`
    gets initializated on top of the value returned by this operation.

    `address_point.index` (vtable index) provides the appropriate vtable within
    the vtable group (as specified by Itanium ABI), and `address_point.offset`
    (address point index) the actual address point within that vtable.

    The return type is always `!cir.vptr`.

    Example:
    ```mlir
    cir.global linkonce_odr @_ZTV1B = ...
    ...
    %3 = cir.vtable.address_point(@_ZTV1B,
              address_point = <index = 0, offset = 2>) : !cir.vptr
    ```
  }];

  let arguments = (ins FlatSymbolRefAttr:$name,
      CIR_AddressPointAttr:$address_point,
      OptionalAttr<I32Attr>:$vtable_size,
      OptionalAttr<I32Attr>:$address_point_offset);

  let results = (outs Res<CIR_VPtrType, "", []>:$addr);

  let assemblyFormat = [{
    `(`
      $name `,` `address_point` `=` $address_point
    `)`
    `:` qualified(type($addr)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// VTableGetVPtr
//===----------------------------------------------------------------------===//

def CIR_VTableGetVPtrOp : CIR_Op<"vtable.get_vptr", [Pure]> {
  let summary = "Get a the address of the vtable pointer for an object";
  let description = [{
    The `vtable.get_vptr` operation retrieves the address of the vptr for a
    C++ object. This operation requires that the object pointer points to
    the start of a complete object. (TODO: Describe how we get that).
    The vptr will always be at offset zero in the object, but this operation
    is more explicit about what is being retrieved than a direct bitcast.

    The return type is always `!cir.ptr<!cir.vptr>`.

    Example:
    ```mlir
    %2 = cir.load %0 : !cir.ptr<!cir.ptr<!rec_C>>, !cir.ptr<!rec_C>
    %3 = cir.vtable.get_vptr %2 : !cir.ptr<!rec_C> -> !cir.ptr<!cir.vptr>
    ```
  }];

  let arguments =
      (ins Arg<CIR_PointerType, "the vptr address">:$src);

  let results = (outs CIR_PtrToVPtr:$result);

  let assemblyFormat = [{
      $src `:` qualified(type($src)) `->` qualified(type($result)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// VTableGetVirtualFnAddrOp
//===----------------------------------------------------------------------===//

def CIR_VTableGetVirtualFnAddrOp
    : CIR_Op<"vtable.get_virtual_fn_addr", [Pure]> {
  let summary = "Get a the address of a virtual function pointer";
  let description = [{
    The `vtable.get_virtual_fn_addr` operation retrieves the address of a
    virtual function pointer from an object's vtable (__vptr).
    This is an abstraction to perform the basic pointer arithmetic to get
    the address of the virtual function pointer, which can then be loaded and
    called.

    The `vptr` operand must be a `!cir.ptr<!cir.vptr>` value, which would
    have been returned by a previous call to `cir.vatble.get_vptr`. The
    `index` operand is an index of the virtual function in the vtable.

    The return type is a pointer-to-pointer to the function type.

    Example:
    ```mlir
    %2 = cir.load %0 : !cir.ptr<!cir.ptr<!rec_C>>, !cir.ptr<!rec_C>
    %3 = cir.vtable.get_vptr %2 : !cir.ptr<!rec_C> -> !cir.ptr<!cir.vptr>
    %4 = cir.load %3 : !cir.ptr<!cir.vptr>, !cir.vptr
    %5 = cir.vtable.get_virtual_fn_addr %4[2] : !cir.vptr
                  -> !cir.ptr<!cir.ptr<!cir.func<(!cir.ptr<!rec_C>) -> !s32i>>>
    %6 = cir.load align(8) %5 : !cir.ptr<!cir.ptr<!cir.func<(!cir.ptr<!rec_C>)
                                                                 -> !s32i>>>,
                                !cir.ptr<!cir.func<(!cir.ptr<!rec_C>) -> !s32i>>
    %7 = cir.call %6(%2) : (!cir.ptr<!cir.func<(!cir.ptr<!rec_C>) -> !s32i>>,
                            !cir.ptr<!rec_C>) -> !s32i
    ```
  }];

  let arguments = (ins Arg<CIR_VPtrType, "vptr">:$vptr,
      I64Attr:$index);

  let results = (outs CIR_PointerType:$result);

  let assemblyFormat = [{
    $vptr `[` $index `]` attr-dict
    `:` qualified(type($vptr)) `->` qualified(type($result))
  }];
}

//===----------------------------------------------------------------------===//
// VTableTypeidLoadOp
//===----------------------------------------------------------------------===//

def CIR_VTableTypeidLoadOp
    : CIR_Op<"vtable.typeid_load", [MemoryEffects<[MemRead]>]> {
  let summary = "Read the std::type_info address of a polymorphic typeid";
  let description = [{
    The `vtable.typeid_load` operation reads the address of the
    `std::type_info` of the most derived object whose vtable pointer is
    `vptr`: the RTTI slot below the address point, or, for the relative
    layout (`relative_layout`), the RTTI proxy at the 32-bit offset below it.
    CIRGen emits it for `typeid` of a polymorphic glvalue under
    `-fmark-polymorphic-typeid`, instead of the plain read of the slot, so that
    a whole-program pass can tell it from every other load of a vtable word.
    `type_name` is the mangled type name (`_ZTS...`) of the operand's static
    type. It lowers to `llvm.intr.typeid.load`.

    Example:
    ```mlir
    %ti = cir.vtable.typeid_load %vptr, "_ZTS1A" : !cir.vptr -> !cir.ptr<!u8i>
    ```
  }];

  let arguments = (ins AnyTypeOf<[CIR_AnyVPtrType, CIR_AnyPtrType]>:$vptr,
                       StrAttr:$type_name, UnitAttr:$relative_layout);

  let results = (outs CIR_PointerType:$result);

  let assemblyFormat = [{
    $vptr `,` $type_name (`relative_layout` $relative_layout^)? attr-dict
    `:` qualified(type($vptr)) `->` qualified(type($result))
  }];
}

//===----------------------------------------------------------------------===//
// VTableLoadVirtualFnOp
//===----------------------------------------------------------------------===//

def CIR_VTableLoadVirtualFnOp
    : CIR_Op<"vtable.load_virtual_fn", [NoMemoryEffect]> {
  let summary = "Load the function a virtual call dispatches to";
  let description = [{
    A virtual call site: loads slot `slot` of the vtable `vptr` points at,
    where `vptr` is the vtable pointer of an object whose static type is the
    class `class_info` names (a `cir.class_info` symbol). `slot` indexes the
    function slots of that class's address point, as a virtual call through
    a pointer to the class does. `method` names the method the source called,
    when it is not the slot's own function. `relative_layout` selects the
    relative vtable ABI, where the slot holds a 32-bit offset; otherwise the
    slot is loaded with `alignment`, and `invariant_load` marks that load.

    The vtable a pointer refers to never changes, so the op has no memory
    effect; it is not speculatable, because `vptr` may not point at a vtable
    on a path that does not reach the call. The lowering expands it into
    `cir.vtable.get_virtual_fn_addr` and a load, or the `load.relative`
    intrinsic, which is what CIRGen emits without the class hierarchy.

    ```mlir
    %fn = cir.vtable.load_virtual_fn %vptr, @"class:1B"[2] relative
            : !cir.vptr -> !cir.ptr<!cir.func<(!cir.ptr<!rec_B>)>>
    ```
  }];

  let arguments = (ins Arg<CIR_AnyType, "vptr">:$vptr,
      FlatSymbolRefAttr:$class_info, I64Attr:$slot,
      OptionalAttr<FlatSymbolRefAttr>:$method, UnitAttr:$relative_layout,
      UnitAttr:$invariant_load, OptionalAttr<I64Attr>:$alignment);

  let results = (outs CIR_PointerType:$result);

  let assemblyFormat = [{
    $vptr `,` $class_info `[` $slot `]` (`relative` $relative_layout^)?
    attr-dict `:` qualified(type($vptr)) `->` qualified(type($result))
  }];
  // Expanded before the conversion to LLVM; see expandClassHierarchy.
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// ClassInfoOp
//===----------------------------------------------------------------------===//

def CIR_ClassInfoOp : CIR_Op<"class_info", [Symbol]> {
  let summary = "A polymorphic class in the class hierarchy table";
  let description = [{
    One polymorphic C++ class, as data passes can query and cir-link can
    merge across translation units. The symbol is `class:` followed by the
    class's Itanium type mangling, which keeps it out of the namespace of
    linker symbols. CIRGen emits one for each polymorphic class it converted,
    and for each of their bases, under `-clangir-class-hierarchy`.

    - `linkage` is `internal` for a class that is not externally visible
      (cir-link renames those apart) and `linkonce_odr` otherwise (cir-link
      keeps one copy). It is the symbol's linkage only: `local` is the C++
      fact that the class has no linkage outside its translation unit, so
      every class derived from it and every object of it is created there.
      Internalizing a merged module changes `linkage` but not `local`.
    - `record` is the class's record type and `type_id` the identifier its
      vtables' type metadata and its type tests use.
    - `bases` lists the direct bases (`#cir.class_base`) and
      `address_points` the address points of the class's vtable group
      (`#cir.vtable_address_point`), one per base subobject with a vtable
      pointer, the class itself included.
    - `vtable`, `typeinfo` and `key_function` name the class's vtable,
      typeinfo and key function when it has them; the unit need not define
      or declare them.
    - `final`, `abstract`, `virtual_bases` and `hidden_lto_visibility` are
      the class's own facts. `virtual_member_pointer` says the unit formed a
      pointer to a virtual member function of the class, through which any
      of its slots can be loaded; the ABI lowering turns those constants into
      integers, so the mark is what tells a later pass.

    Which unit defines the vtable, which code installs it and which call
    sites dispatch through the class are not stored: the module says them.
    The lowering erases the op.
  }];

  let arguments = (ins SymbolNameAttr:$sym_name,
      CIR_GlobalLinkageKind:$linkage, TypeAttr:$record, StrAttr:$type_id,
      ArrayAttr:$bases, ArrayAttr:$address_points,
      OptionalAttr<FlatSymbolRefAttr>:$vtable,
      OptionalAttr<FlatSymbolRefAttr>:$typeinfo,
      OptionalAttr<FlatSymbolRefAttr>:$key_function, UnitAttr:$local,
      UnitAttr:$final, UnitAttr:$abstract, UnitAttr:$virtual_bases,
      UnitAttr:$hidden_lto_visibility, UnitAttr:$virtual_member_pointer);

  let assemblyFormat = [{
    $linkage $sym_name attr-dict
  }];
  // Erased before the conversion to LLVM; see expandClassHierarchy.
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// VTTAddrPointOp
//===----------------------------------------------------------------------===//

def CIR_VTTAddrPointOp
    : CIR_Op<"vtt.address_point", [Pure, DeclareOpInterfaceMethods<
                                             SymbolUserOpInterface>]> {
  let summary = "Get the VTT address point";
  let description = [{
    The `vtt.address_point` operation retrieves an element from the virtual
    table table (VTT), which is the address point of a C++ vtable. In virtual
    inheritance, a set of internal `__vptr` members for an object are
    initialized by this operation, which assigns an element from the VTT. The
    initialization order is as follows:

    The complete object constructors and destructors find the VTT,
    via the mangled name of the VTT global variable. They pass the address of
    the subobject's sub-VTT entry in the VTT as a second parameter
    when calling the base object constructors and destructors.
    The base object constructors and destructors use the address passed to
    initialize the primary virtual pointer and virtual pointers that point to
    the classes which either have virtual bases or override virtual functions
    with a virtual step.

    The first parameter is either the mangled name of VTT global variable
    or the address of the subobject's sub-VTT entry in the VTT.
    The second parameter `offset` provides a virtual step to adjust to
    the actual address point of the vtable.

    The return type is a pointer to a VTT entry, `!cir.ptr<!cir.ptr<!void,
    ...>>`. On targets with non-default globals address spaces, the pointee
    pointer carries that address space.

    Example:
    ```mlir
    cir.global linkonce_odr @_ZTV1B = ...
    ...
    %3 = cir.base_class_addr(%1 : !cir.ptr<!rec_D> nonnull) [0]
             -> !cir.ptr<!rec_B>
    %4 = cir.vtt.address_point @_ZTT1D, offset = 1
             -> !cir.ptr<!cir.ptr<!void>>
    cir.call @_ZN1BC2Ev(%3, %4)
    ```
    Or:
    ```mlir
    %7 = cir.vtt.address_point %3 : !cir.ptr<!cir.ptr<!void>>, offset = 1
             -> !cir.ptr<!cir.ptr<!void>>
    ```
  }];

  let arguments = (ins OptionalAttr<FlatSymbolRefAttr>:$name,
      Optional<CIR_AnyType>:$sym_addr, I32Attr:$offset);
  let results = (outs CIR_PointerType:$addr);

  let assemblyFormat = [{
      ($name^)?
      ($sym_addr^ `:` type($sym_addr))?
      `,`
      `offset` `=` $offset
    `->` qualified(type($addr)) attr-dict
  }];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// SetBitfieldOp
//===----------------------------------------------------------------------===//

def CIR_SetBitfieldOp
    : CIR_Op<"set_bitfield",
             [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Set the value of a bitfield member";
  let description = [{
    The `cir.set_bitfield` operation provides a store-like access to
    a bit field of a record.

    A bitfield info attribute must be provided to describe the location of
    the bitfield within the memory referenced by the $addr argument.
    The $src argument is inserted at the appropriate place in the memory and
    the value that was stored. Returns the value being stored.

    A unit attribute `volatile` can be used to indicate a volatile store of the
    bitfield.
      ```mlir
        cir.set_bitfield(#bfi, %0 : !cir.ptr<!u32i>, %1 : !s32i) {is_volatile}
                                                                       -> !s32i
      ```

    Example.
    Suppose we have a struct with multiple bitfields stored in
    different storages. The `cir.set_bitfield` operation sets the value
    of the bitfield.
    ```C++
    typedef struct {
      int a : 4;
      int b : 27;
      int c : 17;
      int d : 2;
      int e : 15;
    } S;

    void store_bitfield(S& s) {
      s.e = 3;
    }
    ```

    ```mlir
    // 'e' is in the storage with the index 1
    !record_type = !cir.record<struct "S" packed padded {!u64i, !u16i,
                               !cir.array<!u8i x 2>} #cir.record.decl.ast>
    #bfi_e = #cir.bitfield_info<name = "e", storage_type = !u16i, size = 15,
                                offset = 0, is_signed = true>

    %1 = cir.const #cir.int<3> : !s32i
    %2 = cir.load %0 : !cir.ptr<!cir.ptr<!record_type>>, !cir.ptr<!record_type>
    %3 = cir.get_member %2[1] {name = "e"} : !cir.ptr<!record_type>
                                                             -> !cir.ptr<!u16i>
    %4 = cir.set_bitfield align(4) (#bfi_e, %3 : !cir.ptr<!u16i>, %1 : !s32i)
                                                                       -> !s32i
    ```
   }];

  let arguments = (ins Arg<CIR_PointerType,
                           "the address to store the value">:$addr,
      CIR_AnyType:$src, CIR_BitfieldInfoAttr:$bitfield_info,
      DefaultValuedOptionalAttr<I64Attr, "0">:$alignment,
      UnitAttr:$is_volatile);

  let results = (outs CIR_IntType:$result);

  let assemblyFormat = [{
    (`align` `(` $alignment^ `)`)?
    `(`$bitfield_info`,` $addr`:`qualified(type($addr))`,`
    $src`:`type($src) `)`  attr-dict `->` type($result) }];

  let builders = [OpBuilder<
      (ins "mlir::Type":$type, "mlir::Value":$addr, "mlir::Type":$storage_type,
          "mlir::Value":$src, "llvm::StringRef":$name, "unsigned":$size,
          "unsigned":$offset, "bool":$is_signed, "bool":$is_volatile,
          CArg<"unsigned", "0">:$alignment),
      [{
      BitfieldInfoAttr info =
        BitfieldInfoAttr::get($_builder.getContext(),
                              name, storage_type,
                              size, offset, is_signed);
      build($_builder, $_state, type, addr, src, info, alignment, is_volatile);
    }]>];
}

//===----------------------------------------------------------------------===//
// GetBitfieldOp
//===----------------------------------------------------------------------===//

def CIR_GetBitfieldOp
    : CIR_Op<"get_bitfield",
             [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Get the information for a bitfield member";
  let description = [{
    The `cir.get_bitfield` operation provides a load-like access to
    a bit field of a record.

    It expects a name if a bit field, a pointer to a storage in the
    base record, a type of the storage, a name of the bitfield,
    a size the bit field, an offset of the bit field and a sign.

    A unit attribute `volatile` can be used to indicate a volatile load of the
    bitfield.
    ```mlir
      cir.get_bitfield(#bfi, %0 {is_volatile} : !cir.ptr<!u64i>) -> !s32i
    ```

    Example:
    Suppose we have a struct with multiple bitfields stored in
    different members. The `cir.get_bitfield` operation gets the value
    of the bitfield.
    ```C++
    typedef struct {
      int a : 4;
      int b : 27;
      int c : 17;
      int d : 2;
      int e : 15;
    } S;

    int load_bitfield(S& s) {
      return s.e;
    }
    ```

    ```mlir
    // 'e' is in the storage with the index 1
    !cir.record<struct "S" packed padded {!u64i, !u16i, !cir.array<!u8i x 2>}>
    #bfi_e = #cir.bitfield_info<name = "e", storage_type = !u16i, size = 15,
                                offset = 0, is_signed = true>

    %2 = cir.load %0 : !cir.ptr<!cir.ptr<!record_type>>, !cir.ptr<!record_type>
    %3 = cir.get_member %2[1] {name = "e"} : !cir.ptr<!record_type>
                                                             -> !cir.ptr<!u16i>
    %4 = cir.get_bitfield align(4) (#bfi_e, %3 : !cir.ptr<!u16i>) -> !s32i
    ```
    }];

  let arguments =
      (ins Arg<CIR_PointerType, "the address to load from">:$addr,
          CIR_BitfieldInfoAttr:$bitfield_info,
          DefaultValuedOptionalAttr<I64Attr, "0">:$alignment,
          UnitAttr:$is_volatile);

  let results = (outs CIR_IntType:$result);

  let assemblyFormat = [{
    (`align` `(` $alignment^ `)`)?
    `(`$bitfield_info `,` $addr attr-dict `:`
    qualified(type($addr)) `)` `->` type($result) }];

  let builders = [OpBuilder<
      (ins "mlir::Type":$type, "mlir::Value":$addr, "mlir::Type":$storage_type,
          "llvm::StringRef":$name, "unsigned":$size, "unsigned":$offset,
          "bool":$is_signed, "bool":$is_volatile,
          CArg<"unsigned", "0">:$alignment),
      [{
      BitfieldInfoAttr info =
        BitfieldInfoAttr::get($_builder.getContext(),
                              name, storage_type,
                              size, offset, is_signed);
      build($_builder, $_state, type, addr, info, alignment, is_volatile);
    }]>];
}

//===----------------------------------------------------------------------===//
// GetMemberOp
//===----------------------------------------------------------------------===//

def CIR_GetMemberOp : CIR_Op<"get_member", [Pure,
    DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>,
    DeclareOpInterfaceMethods<SafeMemorySlotAccessOpInterface>]> {
  let summary = "Get the address of a member of a record";
  let description = [{
    The `cir.get_member` operation gets the address of a particular named
    member from the input record.

    It expects a pointer to the base record as well as the name of the member
    and its field index.

    Example:
    ```mlir
    // Suppose we have a record with multiple members.
    !s32i = !cir.int<s, 32>
    !s8i = !cir.int<s, 8>
    !ty_B = !cir.record<"struct.B" {!s32i, !s8i}>

    // Get the address of the member at index 1.
    %1 = cir.get_member %0[1] {name = "i"} : (!cir.ptr<!ty_B>) -> !cir.ptr<!s8i>
    ```
  }];

  let arguments =
      (ins Arg<CIR_PointerType, "the address of the record">:$addr,
          StrAttr:$name, IndexAttr:$index_attr);

  let results = (outs Res<CIR_PointerType, "">:$result);

  let assemblyFormat = [{
    $addr `[` $index_attr `]` attr-dict
    `:` qualified(type($addr)) `->` qualified(type($result))
  }];

  let builders = [OpBuilder<(ins "mlir::Type":$type, "mlir::Value":$value,
                                "llvm::StringRef":$name, "unsigned":$index),
                            [{
      mlir::APInt fieldIdx(64, index);
      build($_builder, $_state, type, value, name, fieldIdx);
    }]>];

  let extraClassDeclaration = [{
    /// Return the index of the record member being accessed.
    uint64_t getIndex() { return getIndexAttr().getZExtValue(); }

    /// Return the record type pointed by the base pointer.
    cir::PointerType getAddrTy() { return getAddr().getType(); }
  }];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// ExtractMemberOp
//===----------------------------------------------------------------------===//

def CIR_ExtractMemberOp : CIR_Op<"extract_member", [Pure]> {
  let summary = "Extract the value of a member of a record value";
  let description = [{
    The `cir.extract_member` operation extracts the value of a particular member
    from the input record. Unlike `cir.get_member` which derives pointers, this
    operation operates on values. It takes a value of record type and extracts
    the value of the specified record member from the input record value.

    Currently `cir.extract_member` does not work on unions.

    Example:

    ```mlir
    // Suppose we have a record with multiple members.
    !s32i = !cir.int<s, 32>
    !s8i = !cir.int<s, 32>
    !record_ty = !cir.record<"struct.Bar" {!s32i, !s8i}>

    // And suppose we have a value of the record type.
    %0 = cir.const #cir.const_record<{#cir.int<1> : !s32i,
	                                 #cir.int<2> : !s8i}> : !record_ty

    // Extract the value of the second member of the record.
    %1 = cir.extract_member %0[1] : !record_ty -> !s8i
    ```
  }];

  let arguments = (ins CIRRecordOrArrayType:$record, I64Attr:$index);
  let results = (outs CIR_AnyType:$result);

  let assemblyFormat = [{
    $record `[` $index `]` attr-dict
    `:` qualified(type($record)) `->` qualified(type($result))
  }];

  let builders = [OpBuilder<(ins "mlir::Value":$record, "uint64_t":$index), [{
      auto recordTy = mlir::cast<cir::RecordType>(record.getType());
      mlir::Type memberTy = recordTy.getMembers()[index];
      build($_builder, $_state, memberTy, record, index);
    }]>];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// InsertMemberOp
//===----------------------------------------------------------------------===//

def CIR_InsertMemberOp : CIR_Op<"insert_member", [
  Pure, AllTypesMatch<["record", "result"]>
]> {
  let summary = "Overwrite the value of a member of a record value";
  let description = [{
    The `cir.insert_member` operation overwrites the value of a particular
    member in the input record value, and returns the modified record value. The
    result of this operation is equal to the input record value, except for the
    member specified by `index` whose value is equal to the given value.

    This operation is named after the LLVM instruction `insertvalue`.

    Currently `cir.insert_member` does not work on unions. On an array value
    it overwrites the element at `index`, as CallConvLowering's member-wise
    coercion builds `[2 x i64]` and the like.

    Example:

    ```mlir
    // Suppose we have a record with multiple members.
    !s32i = !cir.int<s, 32>
    !s8i = !cir.int<s, 32>
    !record_ty = !cir.record<"struct.Bar" {!s32i, !s8i}>

    // And suppose we have a value of the record type.
    %0 = cir.const #cir.const_record<{#cir.int<1> : !s32i,
                                       #cir.int<2> : !s8i}> : !record_ty
    // %0 is {1, 2}

    // Overwrite the second member of the record value.
    %1 = cir.const #cir.int<3> : !s8i
    %2 = cir.insert_member %0[1], %1 : !record_ty, !s8i
    // %2 is {1, 3}
    ```
  }];

  let arguments = (ins CIRRecordOrArrayType:$record, I64Attr:$index,
                       CIR_AnyType:$value);
  let results = (outs CIRRecordOrArrayType:$result);

  let assemblyFormat = [{
    $record `[` $index `]` `,` $value attr-dict
    `:` qualified(type($record)) `,` qualified(type($value))
  }];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// GetElementOp
//===----------------------------------------------------------------------===//

def CIR_GetElementOp
    : CIR_Op<"get_element",
             [TypesMatchWith<
                 "type of 'result' matches element type of 'base'", "base",
                 "result",
                 "cir::PointerType::get("
                 "mlir::cast<cir::ArrayType>(mlir::cast<cir::PointerType>"
                 "($_self).getPointee()).getElementType(),"
                 "mlir::cast<cir::PointerType>($_self).getAddrSpace())">,
              DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>,
              DeclareOpInterfaceMethods<SafeMemorySlotAccessOpInterface>]> {
  let summary = "Get the address of an array element";

  let description = [{
    The `cir.get_element` operation gets the address of a particular element
    from the `base` array.

    It expects a pointer to the `base` array and the `index` of the element.

    Example:
    ```mlir
    // Suppose we have a array.
    !s32i = !cir.int<s, 32>
    !arr_ty = !cir.array<!s32i x 4>

    // Get the address of the element at index 1.
    %elem_1 = cir.get_element %0[1 : !s32i] : !cir.ptr<!array_ty> -> !cir.ptr<!s32i>

    // Get the address of the element at index %i.
    %i = ...
    %elem_i = cir.get_element %0[%i : !s32i] : !cir.ptr<!array_ty> -> !cir.ptr<!s32i>

    ```
  }];

  let arguments =
      (ins Arg<CIR_PtrToArray, "the base address of the array ">:$base,
          Arg<CIR_AnyFundamentalIntType, "the index of the element">:$index);
  let results = (outs CIR_PointerType:$result);

  let assemblyFormat = [{
    $base`[` $index `:` type($index) `]` attr-dict
      `:` qualified(type($base)) `->` qualified(type($result))
  }];

  let extraClassDeclaration = [{
    // Get the type of the element of the array.
    mlir::Type getElementType() {
      return getType().getPointee();
}

    cir::PointerType getBaseType() {
      return mlir::cast<cir::PointerType>(getBase().getType());
    }
  }];
}

//===----------------------------------------------------------------------===//
// FuncOp
//===----------------------------------------------------------------------===//

// TODO(CIR): FuncOp is still a tiny shell of what it will become.  Many more
// properties and attributes will be added as upstreaming continues.

def CIR_OptionalPriorityAttr
    : OptionalAttr<DefaultValuedAttr<
          ConfinedAttr<I32Attr, [IntMinValue<0>, IntMaxValue<65535>]>,
          "65535">>;

// TODO(CIR): CallingConv has been populated with values for GPU support.
// Additional calling conventions should be added as needed.
def CIR_CallingConv
    : CIR_I32EnumAttr<"CallingConv", "calling convention",
                      [I32EnumAttrCase<"C", 1, "c">,
                       I32EnumAttrCase<"SpirKernel", 2, "spir_kernel">,
                       I32EnumAttrCase<"SpirFunction", 3, "spir_function">,
                       I32EnumAttrCase<"OpenCLKernel", 4, "opencl_kernel">,
                       I32EnumAttrCase<"PTXKernel", 5, "ptx_kernel">,
                       I32EnumAttrCase<"AMDGPUKernel", 6, "amdgpu_kernel">,
                       I32EnumAttrCase<"X86StdCall", 7, "x86_stdcall">,
                       I32EnumAttrCase<"X86FastCall", 8, "x86_fastcall">,
                       I32EnumAttrCase<"X86RegCall", 9, "x86_regcall">,
                       I32EnumAttrCase<"X86ThisCall", 10, "x86_thiscall">,
                       I32EnumAttrCase<"X86VectorCall", 11, "x86_vectorcall">,
                       I32EnumAttrCase<"X86_64SysV", 12, "x86_64_sysv">,
                       I32EnumAttrCase<"Win64", 13, "win64">,
                       I32EnumAttrCase<"AAPCS", 14, "aapcs">,
                       I32EnumAttrCase<"AAPCS_VFP", 15, "aapcs_vfp">,
                       I32EnumAttrCase<"IntelOclBicc", 16, "intel_ocl_bicc">,
                       I32EnumAttrCase<"AArch64VectorCall", 17,
                                       "aarch64_vectorcall">,
                       I32EnumAttrCase<"AArch64SVEPCS", 18,
                                       "aarch64_svepcs">,
                       I32EnumAttrCase<"PreserveMost", 19, "preserve_most">,
                       I32EnumAttrCase<"PreserveAll", 20, "preserve_all">,
                       I32EnumAttrCase<"Swift", 21, "swift">,
                       I32EnumAttrCase<"SwiftAsync", 22, "swift_async">,
                       I32EnumAttrCase<"PreserveNone", 23,
                                       "preserve_none">,
                       I32EnumAttrCase<"CXXFastTLS", 24,
                                       "cxx_fast_tls">,
                       I32EnumAttrCase<"X86Intr", 25,
                                       "x86_intrcc">,
                       I32EnumAttrCase<"Fast", 26, "fastcc">]>;

def CIR_FuncOp
    : CIR_Op<"func", [AutomaticAllocationScope, CallableOpInterface,
                      FunctionOpInterface,
                      DeclareOpInterfaceMethods<CIRGlobalValueInterface>,
                      HasAtMostOneOfAttrs<["global_ctor_priority",
                                           "global_dtor_priority"]>,
                      IsolatedFromAbove]> {
  let summary = "Declare or define a function";
  let description = [{
    The `cir.func` operation defines a function, similar to the `mlir::FuncOp`
    built-in.

    The function linkage information is specified by `linkage`, as defined by
    `GlobalLinkageKind` attribute.

    A compiler builtin function must be marked as `builtin` for further
    processing when lowering from CIR.

    The `coroutine` keyword is used to mark a coroutine function, which requires
    at least one `cir.await` instruction to be used in its body.

    The `lambda` translates to a C++ `operator()` that implements a lambda, this
    allow callsites to make certain assumptions about the real function nature
    when writing analysis.

    The `no_proto` keyword is used to identify functions that were declared
    without a prototype and, consequently, may contain calls with invalid
    arguments and undefined behavior.

    The `global_ctor` keyword indicates whether a function should execute before
    `main()` function, as specified by `__attribute__((constructor))`. An
    execution priority can also be specified `global_ctor(<priority>)`.
    Similarly, for global destructors both `global_dtor` and
    `global_dtor(<priority>)` are available.

    The `no_inline` attribute marks a function that should not be inlined.
    The `always_inline` attribute marks a function that should always be inlined.
    The `inline_hint` attribute suggests that the function should be inlined.

    The `personality` attribute specifies the personality function to use for
    exception handling. This is a symbol reference to the personality function
    (e.g., `@__gxx_personality_v0` for C++ exceptions).

    Example:

    ```mlir
    // External function definitions.
    cir.func @abort()

    // A function with internal linkage.
    cir.func internal @count(%x: i64) -> (i64)
      return %x : i64

    // Linkage information
    cir.func linkonce_odr @some_method(...)

    // Inline information
    cir.func no_inline @some_method(...)
    
    // Builtin function
    cir.func builtin @__builtin_coro_end(!cir.ptr<i8>, !cir.bool) -> !cir.bool
    // Coroutine
    cir.func coroutine @_Z10silly_taskv() -> !CoroTask {
      ...
      cir.await(...)
      ...
    }
    ```
  }];

  let arguments = (ins SymbolNameAttr:$sym_name,
      CIR_VisibilityAttr:$global_visibility,
      TypeAttrOf<CIR_FuncType>:$function_type, UnitAttr:$builtin,
      UnitAttr:$coroutine, OptionalAttr<CIR_InlineKind>:$inline_kind,
      UnitAttr:$lambda, UnitAttr:$no_proto, UnitAttr:$opt_none, UnitAttr:$cold,
      UnitAttr:$dso_local,
      DefaultValuedAttr<CIR_GlobalLinkageKind,
                        "cir::GlobalLinkageKind::ExternalLinkage">:$linkage,
      OptionalAttr<StrAttr>:$sym_visibility, UnitAttr:$comdat,
      OptionalAttr<DictArrayAttr>:$arg_attrs,
      OptionalAttr<DictArrayAttr>:$res_attrs,
      OptionalAttr<FlatSymbolRefAttr>:$aliasee,
      OptionalAttr<FlatSymbolRefAttr>:$personality,
      CIR_OptionalPriorityAttr:$global_ctor_priority,
      CIR_OptionalPriorityAttr:$global_dtor_priority,
      OptionalAttr<ArrayAttr>:$annotations,
      OptionalAttr<CIR_CXXSpecialMemberAttr>:$cxx_special_member,
      DefaultValuedAttr<CIR_CallingConv, "cir::CallingConv::C">:$calling_conv,
      OptionalAttr<CIR_ExtraFuncAttr>:$extra_attrs,
      OptionalAttr<AnyASTFunctionDeclAttr>:$ast,
      OptionalAttr<StrAttr>:$section,
      OptionalAttr<I64Attr>:$alignment);

  let regions = (region AnyRegion:$body);

  let skipDefaultBuilders = 1;

  let builders = [OpBuilder<(ins "llvm::StringRef":$sym_name, "FuncType":$type,
      CArg<"cir::GlobalLinkageKind",
           "cir::GlobalLinkageKind::ExternalLinkage">:$linkage)>];

  let extraClassDeclaration = [{
    /// Returns the region on the current operation that is callable. This may
    /// return null in the case of an external callable object, e.g. an external
    /// function.
    ::mlir::Region *getCallableRegion();

    /// Returns the results types that the callable region produces when
    /// executed.
    llvm::ArrayRef<mlir::Type> getCallableResults() {
      return getFunctionType().getReturnTypes();
    }

    /// Returns the argument types of this function.
    llvm::ArrayRef<mlir::Type> getArgumentTypes() {
       return getFunctionType().getInputs();
    }

    /// Returns 0 or 1 result type of this function (0 in the case of a function
    /// returing void)
    llvm::ArrayRef<mlir::Type> getResultTypes() {
       return getFunctionType().getReturnTypes();
    }

    //===------------------------------------------------------------------===//
    // SymbolOpInterface Methods
    //===------------------------------------------------------------------===//

    bool isDeclaration();

    //===------------------------------------------------------------------===//
    // C++ Special Member Functions
    //===------------------------------------------------------------------===//

    /// Returns true if this function is a C++ special member function.
    bool isCXXSpecialMemberFunction();

    bool isCxxConstructor();
    bool isCxxDestructor();

    /// Returns true if this function is a copy or move assignment operator.
    bool isCxxSpecialAssignment();

    /// Returns the kind of constructor this function represents, if any.
    std::optional<CtorKind> getCxxConstructorKind();

    /// Returns the kind of assignment operator (move, copy) this function
    /// represents, if any.
    std::optional<AssignKind> getCxxSpecialAssignKind();

    /// Returns true if the function is a trivial C++ member functions such as
    /// trivial default constructor, copy/move constructor, copy/move assignment,
    /// or destructor.
    bool isCxxTrivialMemberFunction();
}];

  let hasCustomAssemblyFormat = 1;
  let hasVerifier = 1;

  let hasCXXABILowering = true;

  let extraLLVMLoweringPatternDecl = [{
    static mlir::StringRef getLinkageAttrNameString() { return "linkage"; }

    void lowerFuncAttributes(
        cir::FuncOp func, bool filterArgAndResAttrs,
        mlir::SmallVectorImpl<mlir::NamedAttribute> &result) const;

    mlir::LogicalResult
    matchAndRewriteAlias(cir::FuncOp op, llvm::StringRef aliasee, mlir::Type ty,
                         OpAdaptor adaptor,
                         mlir::ConversionPatternRewriter &rewriter) const;

    mlir::LogicalResult
    matchAndRewriteIfunc(cir::FuncOp op, llvm::StringRef resolver,
                         mlir::Type ty, OpAdaptor adaptor,
                         mlir::ConversionPatternRewriter &rewriter) const;

    mutable mlir::LLVM::ComdatOp comdatOp = nullptr;
    mlir::SymbolRefAttr getComdatAttr(cir::FuncOp &op,
                                      mlir::OpBuilder &builder) const;
  }];
}

//===----------------------------------------------------------------------===//
// ReadRegisterOp / WriteRegisterOp
//===----------------------------------------------------------------------===//

def CIR_ReadRegisterOp : CIR_Op<"read_register"> {
  let summary = "Read a global named register variable";
  let description = [{
    Read a hardware register by name. Models the GCC extension
    `register ... asm("reg")` for global register variables.
    Lowered to `llvm.read_register` or `llvm.read_volatile_register`
    intrinsic depending on the `isVolatile` attribute.
  }];

  let arguments = (ins StrAttr:$register_name,
                       UnitAttr:$isVolatile);
  let results = (outs CIR_IntType:$result);
  let hasLLVMLowering = false;

  let assemblyFormat = [{
    $register_name (`volatile` $isVolatile^)? attr-dict `:` type($result)
  }];
}

def CIR_WriteRegisterOp : CIR_Op<"write_register"> {
  let summary = "Write a global named register variable";
  let description = [{
    Write to a hardware register by name. Models the GCC extension
    `register ... asm("reg")` for global register variables.
    Lowered to `llvm.write_register` intrinsic.
  }];

  let arguments = (ins StrAttr:$register_name, CIR_IntType:$value);
  let hasLLVMLowering = false;

  let assemblyFormat = [{
    $register_name `=` $value attr-dict `:` type($value)
  }];
}

//===----------------------------------------------------------------------===//
// LLVMIntrinsicCallOp
//===----------------------------------------------------------------------===//

def CIR_LLVMIntrinsicCallOp : CIR_Op<"call_llvm_intrinsic"> {
  let summary = "Call to llvm intrinsic functions that is not defined in CIR";
  let description = [{
    `cir.call_llvm_intrinsic` operation represents a call-like expression which has
    return type and arguments that maps directly to a llvm intrinsic.
    It only records intrinsic `intrinsic_name`.
  }];

  let results = (outs Optional<CIR_AnyType>:$result);
  let arguments = (ins StrAttr:$intrinsic_name, Variadic<CIR_AnyType>:$arg_ops,
      CIR_FastMathFlagsProp:$fastMathFlags,
      OptionalAttr<DictArrayAttr>:$res_attrs);

  let skipDefaultBuilders = 1;

  let assemblyFormat = [{
    $intrinsic_name $arg_ops ($fastMathFlags^)?
    `:` functional-type($arg_ops, $result) attr-dict
  }];

  let builders = [OpBuilder<(ins "mlir::StringAttr":$intrinsic_name,
                                "mlir::Type":$resType,
                                CArg<"mlir::ValueRange", "{}">:$operands,
                                CArg<"cir::FastMathFlags",
                                     "cir::FastMathFlags::none">:$fmf,
                                CArg<"mlir::ArrayAttr", "{}">:$resAttrs),
                            [{
      $_state.addAttribute("intrinsic_name", intrinsic_name);
      $_state.addOperands(operands);
      $_state.getOrAddProperties<Properties>().fastMathFlags = fmf;
      if (resAttrs)
        $_state.getOrAddProperties<Properties>().res_attrs = resAttrs;
      if (resType)
        $_state.addTypes(resType);
    }]>,
  ];
}

//===----------------------------------------------------------------------===//
// CallOp and TryCallOp
//===----------------------------------------------------------------------===//

def CIR_SideEffect
    : CIR_I32EnumAttr<"SideEffect", "allowed side effects of a function",
                      [I32EnumAttrCase<"All", 0, "all">,
                       I32EnumAttrCase<"Pure", 1, "pure">,
                       I32EnumAttrCase<"Const", 2, "const">]> {
  let description = [{
    The side effect attribute specifies the possible side effects of the callee
    of a call operation. This is an enumeration attribute and all possible
    enumerators are:

    - all: The callee can have any side effects. This is the default if no side
      effects are explicitly listed.
    - pure: The callee may read data from memory, but it cannot write data to
      memory. This has the same effect as the GNU C/C++ attribute
      `__attribute__((pure))`.
    - const: The callee may not read or write data from memory. This has the
      same effect as the GNU C/C++ attribute `__attribute__((const))`.

    Examples:

    ```mlir
    %2 = cir.call @add(%0, %1) : (!s32i, !s32i) -> !s32i
    %2 = cir.call @add(%0, %1) : (!s32i, !s32i) -> !s32i side_effect(pure)
    %2 = cir.call @add(%0, %1) : (!s32i, !s32i) -> !s32i side_effect(const)
    ```
  }];
}

class CIR_CallOpBase<string mnemonic, list<Trait> extra_traits = []>
    : CIR_Op<mnemonic,
             !listconcat(extra_traits,
                         [DeclareOpInterfaceMethods<CIRCallOpInterface>,
                          DeclareOpInterfaceMethods<SymbolUserOpInterface>])> {
  code callExtraClassDeclaration = [{
    /// Get the argument operands to the called function.
    mlir::OperandRange getArgOperands();
    mlir::MutableOperandRange getArgOperandsMutable();

    /// Return the callee of this operation: the symbol of a direct call, the
    /// callee value of an indirect one. An empty callable would be neither,
    /// and MLIR's call graph asserts on it.
    mlir::CallInterfaceCallable getCallableForCallee() {
      if (auto callee = (*this)->getAttrOfType<mlir::SymbolRefAttr>("callee"))
        return callee;
      return getIndirectCall();
    }

    /// Set the callee for this operation.
    void setCalleeFromCallable(::mlir::CallInterfaceCallable callee) {
      (*this)->setAttr(getCalleeAttrName(),
                       mlir::cast<mlir::SymbolRefAttr>(callee));
    }

    mlir::ArrayAttr getArgAttrsAttr() { return {}; }
    ::mlir::ArrayAttr getResAttrsAttr() { return {}; }

    void setResAttrsAttr(::mlir::ArrayAttr attrs) {}
    void setArgAttrsAttr(::mlir::ArrayAttr attrs) {}

    ::mlir::Attribute removeArgAttrsAttr() { return {}; }
    ::mlir::Attribute removeResAttrsAttr() { return {}; }

    bool isIndirect() { return !getCallee(); }
    mlir::Value getIndirectCall();

    void setArg(unsigned index, mlir::Value value) {
      if (!isIndirect()) {
        setOperand(index, value);
        return;
      }

      // For indirect call, the operand list is shifted by one.
      setOperand(index + 1, value);
    }

    /// If this is a direct call, returns the callee as a `cir::FuncOp` in
    /// `symbolTable`. Otherwise, returns `null`.
    cir::FuncOp getDirectCallee(mlir::SymbolTable &symbolTable);

    /// If this is a direct call, returns the callee as a `cir::FuncOp` in
    /// parent `module`. Otherwise, returns `null`.
    /// NOTE: This method walks the symbol table. If you are calling this method
    /// a lot, consider using
    /// `cir::FuncOp::getDirectCallee(mlir::SymbolTable &)` instead.
    cir::FuncOp getDirectCallee(mlir::ModuleOp module);
  }];
  let extraClassDeclaration = callExtraClassDeclaration;

  let hasCustomAssemblyFormat = 1;
  let skipDefaultBuilders = 1;

  // TODO(cir): for now cir.call is just a tiny shell of what it will become.
  // More attributes, arguments, and properties will be added in the future as
  // the upstreaming process moves on. The verifiers is also missing for now,
  // will add in the future.

  dag commonArgs = (ins OptionalAttr<FlatSymbolRefAttr>:$callee,
      Variadic<CIR_AnyType>:$args, UnitAttr:$nothrow,
      DefaultValuedAttr<CIR_SideEffect, "SideEffect::All">:$side_effect,
      DefaultValuedAttr<CIR_CallingConv, "cir::CallingConv::C">:$calling_conv,
      OptionalAttr<CIR_ExtraFuncAttr>:$extra_attrs,
      OptionalAttr<ASTCallExprInterface>:$ast);
}

def CIR_CallOp : CIR_CallOpBase<"call", [NoRegionArguments]> {
  let summary = "call a function";
  let description = [{
    The `cir.call` operation represents a function call. It could represent
    either a direct call or an indirect call.

    If the operation represents a direct call, the callee should be defined
    within the same symbol scope as the call. The `callee` attribute contains a
    symbol reference to the callee function. All operands of this operation are
    arguments to the callee function.

    If the operation represents an indirect call, the `callee` attribute is
    empty. The first operand of this operation must be a pointer to the callee
    function. The rest operands are arguments to the callee function.

    If the `cir.call` has the `exception` keyword, the call can throw.

    Example:

    ```mlir
    %0 = cir.call @foo()

    // Call that might throw
    cir.call exception @my_div() -> ()
    ```
  }];

  let results = (outs Optional<CIR_AnyType>:$result);
  let arguments = !con((ins UnitAttr:$exception, UnitAttr:$tail, UnitAttr:$must_tail, UnitAttr:$no_tail), commonArgs);
  let regions = (region AnyRegion:$cleanup);

  let skipDefaultBuilders = 1;

  let builders =
      [OpBuilder<(ins "mlir::SymbolRefAttr":$callee, "mlir::Type":$resType,
                     "mlir::ValueRange":$operands),
                 [{
      $_state.addOperands(operands);
      if (callee)
        $_state.addAttribute("callee", callee);
      if (resType && !isa<VoidType>(resType))
        $_state.addTypes(resType);
      // Create region placeholder for potential cleanups.
      $_state.addRegion();
    }]>,
       OpBuilder<
           (ins "mlir::SymbolRefAttr":$callee, "mlir::Type":$resType,
               "mlir::ValueRange":$operands, "cir::CallingConv":$callingConv,
               "cir::SideEffect":$sideEffect, "mlir::UnitAttr":$exception),
           [{
      $_state.addOperands(operands);
      if (callee)
        $_state.addAttribute("callee", callee);
      // Set properties directly instead of using addAttribute
      $_state.getOrAddProperties<Properties>().calling_conv =
        CallingConvAttr::get($_builder.getContext(), callingConv);
      $_state.getOrAddProperties<Properties>().side_effect =
        SideEffectAttr::get($_builder.getContext(), sideEffect);
      if (exception)
        $_state.addAttribute("exception", exception);
      if (resType && !isa<VoidType>(resType))
        $_state.addTypes(resType);
      // Create region placeholder for potential cleanups.
      $_state.addRegion();
    }]>];
}

def CIR_TryCallOp : CIR_CallOpBase<"try_call", [
    Terminator, DeclareOpInterfaceMethods<BranchOpInterface>]> {
  let summary = "try_call operation";
  let description = [{
    Similar to `cir.call` but requires two destination blocks,
    one which is used if the call returns without throwing an
    exception (the "normal" destination) and another which is used
    if an exception is thrown (the "unwind" destination). 

    This operation is used only after the CFG flatterning pass.

    Example:

    ```mlir
    // Before CFG flattening
    cir.try {
      %call = cir.call @division(%a, %b) : () -> !s32i
      cir.yield
    } catch all {
      cir.yield
    }

    // After CFG flattening
    %call = cir.try_call @division(%a, %b) ^normalDest, ^unwindDest
      : (f32, f32) -> f32
    ^normalDest:
      cir.br ^afterTryBlock
    ^unwindDest:
      %exception_ptr, %type_id = cir.eh.inflight_exception
      cir.br ^catchHandlerBlock(%exception_ptr : !cir.ptr<!void>)
    ^catchHandlerBlock:
      ...
    ```

    The destinations can take block arguments, as with `llvm.invoke`. The
    values passed to them follow the callee's operands:

    ```mlir
    cir.try_call @f(%a) ^normal(%x : !s32i), ^unwind(%y : !s32i)
      : (!s32i) -> ()
    ```

    They are stored at the end of the operand list, after the call operands
    and the hidden operands (`cir.static_chain`, `cir.runtime_ptrauth`), and
    `dest_operand_segments` holds how many each destination takes. Without
    it, neither destination takes values.
  }];

  let arguments = !con(commonArgs, (ins
      OptionalAttr<DenseI32ArrayAttr>:$dest_operand_segments));
  let useCustomPropertiesEncoding = 1;
  let hasVerifier = 1;
  let extraClassDeclaration = callExtraClassDeclaration # [{
    /// The values passed to the normal and to the unwind destination.
    mlir::OperandRange getNormalDestOperands();
    mlir::OperandRange getUnwindDestOperands();
    mlir::MutableOperandRange getNormalDestOperandsMutable();
    mlir::MutableOperandRange getUnwindDestOperandsMutable();
  }];
  let results = (outs Optional<CIR_AnyType>:$result);
  let successors = (successor AnySuccessor:$normalDest,
      AnySuccessor:$unwindDest);

  let skipDefaultBuilders = 1;
  let hasLLVMLowering = false;

  let builders =
      [OpBuilder<(ins "mlir::SymbolRefAttr":$callee, "mlir::Type":$resType,
                     "mlir::Block *":$normalDest, "mlir::Block *":$unwindDest,
                     CArg<"mlir::ValueRange", "{}">:$callOperands,
                     CArg<"SideEffect", "SideEffect::All">:$sideEffect,
                     CArg<"CallingConv", "CallingConv::C">:$callingConv,
                     CArg<"mlir::ValueRange", "{}">:$normalDestOperands,
                     CArg<"mlir::ValueRange", "{}">:$unwindDestOperands),
                 [{
      $_state.addOperands(callOperands);
      addTryCallDestOperands($_builder, $_state, normalDestOperands,
                             unwindDestOperands);

      if (callee)
        $_state.addAttribute("callee", callee);
      if (resType && !isa<VoidType>(resType))
        $_state.addTypes(resType);

      $_state.addAttribute("side_effect",
        SideEffectAttr::get($_builder.getContext(), sideEffect));
      $_state.addAttribute("calling_conv",
        CallingConvAttr::get($_builder.getContext(), callingConv));

      // Handle branches
      $_state.addSuccessors(normalDest);
      $_state.addSuccessors(unwindDest);
    }]>,
       OpBuilder<(ins "mlir::Value":$ind_target, "FuncType":$fn_type,
                     "mlir::Block *":$normalDest, "mlir::Block *":$unwindDest,
                     CArg<"mlir::ValueRange", "{}">:$callOperands,
                     CArg<"SideEffect", "SideEffect::All">:$sideEffect,
                     CArg<"CallingConv", "CallingConv::C">:$callingConv,
                     CArg<"mlir::ValueRange", "{}">:$normalDestOperands,
                     CArg<"mlir::ValueRange", "{}">:$unwindDestOperands),
                 [{
      ::llvm::SmallVector<mlir::Value, 4> finalCallOperands({ind_target});
      finalCallOperands.append(callOperands.begin(), callOperands.end());
      $_state.addOperands(finalCallOperands);
      addTryCallDestOperands($_builder, $_state, normalDestOperands,
                             unwindDestOperands);

      if (!fn_type.hasVoidReturn())
        $_state.addTypes(fn_type.getReturnType());

      $_state.addAttribute("side_effect",
        SideEffectAttr::get($_builder.getContext(), sideEffect));
      $_state.addAttribute("calling_conv",
        CallingConvAttr::get($_builder.getContext(), callingConv));

      // Handle branches
      $_state.addSuccessors(normalDest);
      $_state.addSuccessors(unwindDest);
    }]>];
}

//===----------------------------------------------------------------------===//
// AwaitOp
//===----------------------------------------------------------------------===//

def CIR_AwaitKind : CIR_I32EnumAttr<"AwaitKind", "await kind",
                                    [I32EnumAttrCase<"Init", 0, "init">,
                                     I32EnumAttrCase<"User", 1, "user">,
                                     I32EnumAttrCase<"Yield", 2, "yield">,
                                     I32EnumAttrCase<"Final", 3, "final">]>;

def CIR_AwaitOp
    : CIR_Op<"await", [DeclareOpInterfaceMethods<
                           RegionBranchOpInterface>,
                       RecursivelySpeculatable, NoRegionArguments]> {
  let summary = "Wraps C++ co_await implicit logic";
  let description = [{
    The under the hood effect of using C++ `co_await expr` roughly
    translates to:

    ```c++
    // co_await expr;

    auto &&x = CommonExpr();
    if (!x.await_ready()) {
       ...
       x.await_suspend(...);
       ...
    }
    x.await_resume();
    ```

    `cir.await` represents this logic by using 3 regions:
      - ready: covers veto power from x.await_ready()
      - suspend: wraps actual x.await_suspend() logic
      - resume: handles x.await_resume()

    There is also an optional 4th `cleanup` region. When present, it holds the
    destructors of the in-scope local variables that are live at this suspend
    point (those alive between this suspend and coroutine frame deallocation).
    On the coroutine destroy edge (handle.destroy() while suspended here),
    FlattenCFG routes the `i8==1` suspend-switch case through this region so
    the live locals are destroyed before the frame is freed. The region is
    omitted (empty) when no such cleanups are live (e.g. the initial/final
    suspend with no live body locals), matching the prior behaviour.

    Breaking this up in regions allows individual scrutiny of conditions
    which might lead to folding some of them out. Lowerings coming out
    of CIR, e.g. LLVM, should use the `suspend` region to track more
    lower level codegen (e.g. intrinsic emission for coro.save/coro.suspend).

    There are also 4 flavors of `cir.await` available:
    - `init`: compiler generated initial suspend via implicit `co_await`.
    - `user`: also known as normal, representing a user written `co_await`.
    - `yield`: user written `co_yield` expressions.
    - `final`: compiler generated final suspend via implicit `co_await`.

    ```mlir
      cir.scope {
        ... // auto &&x = CommonExpr();
        cir.await(user, ready : {
          ... // x.await_ready()
        }, suspend : {
          ... // x.await_suspend()
        }, resume : {
          ... // x.await_resume()
        })
      }
    ```

    Note that resulution of the common expression is assumed to happen
    as part of the enclosing await scope.
  }];

  let arguments = (ins CIR_AwaitKind:$kind);
  let regions = (region MinSizedRegion<1>:$ready, MinSizedRegion<1>:$suspend,
      MinSizedRegion<1>:$resume, AnyRegion:$cleanup);
  let assemblyFormat = [{
    `(` $kind `,`
    `ready` `:` $ready `,`
    `suspend` `:` $suspend `,`
    `resume` `:` $resume `,`
    (`cleanup` `:` $cleanup^ `,`)?
    `)`
    attr-dict
  }];

  let skipDefaultBuilders = 1;
  let builders = [OpBuilder<(ins "cir::AwaitKind":$kind,
      CArg<"BuilderCallbackRef", "nullptr">:$readyBuilder,
      CArg<"BuilderCallbackRef", "nullptr">:$suspendBuilder,
      CArg<"BuilderCallbackRef", "nullptr">:$resumeBuilder,
      CArg<"BuilderCallbackRef", "nullptr">:$cleanupBuilder)>];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// CopyOp
//===----------------------------------------------------------------------===//

def CIR_CopyOp
    : CIR_Op<"copy", [DeclareOpInterfaceMethods<PromotableMemOpInterface>,
                      DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>,
                      DeclareOpInterfaceMethods<SafeMemorySlotAccessOpInterface>,
                      DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Copies contents from a CIR pointer to another";
  let description = [{
    Given two CIR pointers, `src` and `dst`, `cir.copy` will copy the memory
    pointed by `src` to the memory pointed by `dst`.

    The number of bytes copied is inferred from the pointee type. The pointee
    type of `src` and `dst` must match (ignoring address space) and both must
    implement the `DataLayoutTypeInterface`.

    The source and destination pointers may be in different address spaces.

    The `volatile` keyword indicates that the operation is volatile.

    `dst_alignment` and `src_alignment` can be used to specify the alignment
    of the destination and source pointers. When present, these are forwarded
    to the underlying memcpy during lowering. When absent, the alignment is
    inferred from the pointee type's ABI alignment.

    Examples:

    ```mlir
      // Copying contents from one record to another:
      cir.copy %0 to %1 : !cir.ptr<!record_ty>

      // Copying with explicit alignment:
      cir.copy %0 to %1 {dst_alignment = 4 : i64, src_alignment = 4 : i64}
          : !cir.ptr<!record_ty>

      // Copying between different address spaces:
      cir.copy %0 to %1 : !cir.ptr<!record_ty, addrspace(2)>, !cir.ptr<!record_ty>
    ```
  }];

  let arguments = (ins CIR_PointerType:$dst,
      CIR_PointerType:$src, UnitAttr:$is_volatile,
      OptionalAttr<I64Attr>:$dst_alignment,
      OptionalAttr<I64Attr>:$src_alignment);

  let hasCustomAssemblyFormat = 1;
  let hasVerifier = 1;

  let extraClassDeclaration = [{
    /// Returns the pointer type being copied.
    cir::PointerType getType() { return getSrc().getType(); }

    /// Returns the number of bytes to be copied.
    unsigned getLength(const mlir::DataLayout &dt) {
      return dt.getTypeSize(getType().getPointee());
    }
  }];
}

//===----------------------------------------------------------------------===//
// MemCpyInlineOp
//===----------------------------------------------------------------------===//

def CIR_MemCpyInlineOp
    : CIR_Op<"memcpy_inline",
             [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Copies a constant number of bytes from source to destination";
  let description = [{
    The `cir.memcpy_inline` operation copies a compile-time constant number of
    bytes from a source pointer to a destination pointer. This maps to the
    `__builtin_memcpy_inline` builtin and lowers to `llvm.memcpy.inline`.

    Unlike `cir.copy`, this operation takes an explicit byte count and the
    pointers can be of any type (including void*).

    Examples:

    ```mlir
      // Copy 16 bytes from src to dst:
      cir.memcpy_inline 16 bytes from %src to %dst : !cir.ptr<!void> -> !cir.ptr<!void>
    ```
  }];

  let arguments = (ins CIR_PointerType:$dst,
      CIR_PointerType:$src, I64Attr:$length,
      UnitAttr:$is_volatile);

  let assemblyFormat = [{
    $length `bytes` `from` $src `to` $dst (`volatile` $is_volatile^)?
    attr-dict `:` qualified(type($src)) `->` qualified(type($dst))
  }];
}

//===----------------------------------------------------------------------===//
// MemSetInlineOp
//===----------------------------------------------------------------------===//

def CIR_MemSetInlineOp
    : CIR_Op<"memset_inline",
             [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Sets a constant number of bytes to a value";
  let description = [{
    The `cir.memset_inline` operation sets a compile-time constant number of
    bytes at a destination pointer to a specified value. This maps to the
    `__builtin_memset_inline` builtin and lowers to `llvm.memset.inline`.

    Examples:

    ```mlir
      // Set 16 bytes at dst to val:
      cir.memset_inline 16 bytes from %dst set to %val : !cir.ptr<!void>, !s32i
    ```
  }];

  let arguments = (ins CIR_PointerType:$dst,
      CIR_IntType:$val, I64Attr:$length, UnitAttr:$is_volatile);

  let assemblyFormat = [{
    $length `bytes` `from` $dst `set` `to` $val (`volatile` $is_volatile^)?
    attr-dict `:` qualified(type($dst)) `,` qualified(type($val))
  }];
}

//===----------------------------------------------------------------------===//
// MemSetOp
//===----------------------------------------------------------------------===//

def CIR_MemSetOp : CIR_Op<"libc.memset"> {
  let summary = "Equivalent to libc's `memset`";
  let description = [{
    Given a CIR pointer, `dst`, `cir.libc.memset` will set the first `len`
    bytes of the memory pointed by `dst` to the specified `val`.

    Examples:

    ```mlir
      // Set 64 bytes from dst to 0:
      %zero = cir.const #cir.int<0> : !s32i
      cir.libc.memset %len bytes from %dst set to %zero
        : !cir.ptr<!void>, !s32i, !u64i
    ```
  }];

  let arguments = (ins Arg<CIR_VoidPtrType, "", [MemWrite]>:$dst,
      CIR_IntType:$val, CIR_AnyFundamentalUIntType:$len);

  let assemblyFormat = [{
    $len `bytes` `from` $dst `set` `to` $val attr-dict
    `:` qualified(type($dst)) `,` qualified(type($val)) `,` qualified(type($len))
  }];
}

//===----------------------------------------------------------------------===//
// MemCpyOp && MemMoveOp
//===----------------------------------------------------------------------===//

class CIR_MemOp<string mnemonic>
    : CIR_Op<mnemonic, []> {
  dag commonArgs = (ins Arg<CIR_VoidPtrType, "", [MemWrite]>:$dst,
      Arg<CIR_VoidPtrType, "", [MemRead]>:$src);
}

def CIR_MemCpyOp : CIR_MemOp<"libc.memcpy"> {
  let summary = "Equivalent to libc's `memcpy`";
  let description = [{
    Given two CIR pointers, `src` and `dst`, `cir.libc.memcpy` will copy `len`
    bytes from the memory pointed by `src` to the memory pointed by `dst`.

    While `cir.copy` is meant to be used for implicit copies in the code where
    the length of the copy is known, `cir.libc.memcpy` copies only from and to
    void pointers, requiring the copy length to be passed as an argument.

    Examples:

    ```mlir
      // Copying 2 bytes from one array to a record:
      %2 = cir.const #cir.int<2> : !u32i
      cir.libc.memcpy %2 bytes from %arr to %record
        : !u32i, !cir.ptr<!cir.void> -> !cir.ptr<!cir.void>
    ```
  }];

  let arguments = !con(commonArgs, (ins CIR_AnyFundamentalUIntType:$len));

  let assemblyFormat = [{
    $len `bytes` `from` $src `to` $dst attr-dict
    `:` type($len) `,` qualified(type($src)) `->` qualified(type($dst))
  }];

  let extraClassDeclaration = [{
    /// Returns the byte length type.
    cir::IntType getLenTy() { return getLen().getType(); }
  }];
}

def CIR_MemMoveOp : CIR_MemOp<"libc.memmove"> {
  let summary = "Equivalent to libc's `memmove`";
  let description = [{
    Given two CIR pointers, `src` and `dst`, `cir.libc.memmove` will copy `len`
    bytes from the memory pointed by `src` to the memory pointed by `dst`.

    Similar to `cir.libc.memcpy` but accounts for overlapping memory.

    Examples:

    ```mlir
      // Copying 2 bytes from one array to a record:
      %2 = cir.const #cir.int<2> : !u32i
      cir.libc.memmove %2 bytes from %arr to %record
        : !u32i, !cir.ptr<!cir.void> -> !cir.ptr<!cir.void>
    ```
  }];

  let arguments = !con(commonArgs, (ins CIR_AnyFundamentalUIntType:$len));

  let assemblyFormat = [{
    $len `bytes` `from` $src `to` $dst attr-dict
    `:` type($len) `,` qualified(type($src)) `->` qualified(type($dst))
  }];

  let extraClassDeclaration = [{
    /// Returns the byte length type.
    cir::IntType getLenTy() { return getLen().getType(); }
  }];
}

//===----------------------------------------------------------------------===//
// MemChrOp
//===----------------------------------------------------------------------===//

def CIR_MemChrOp : CIR_Op<"libc.memchr"> {
  let summary = "libc's `memchr`";
  let description = [{
    Search for `pattern` in data range from `src` to `src` + `len`.
    Provides a bound to the search in `src`. `result` is a pointer to found
    `pattern` or a null pointer.

    Examples:

    ```mlir
    %p = cir.libc.memchr(%src, %pattern, %len)
    ```
  }];

  // TODO: instead of using UInt64 for len, we could make it constrained on
  // size_t (64 or 32) and have a builder that does the right job.
  let arguments = (ins Arg<CIR_VoidPtrType, "", [MemRead]>:$src,
      CIR_SInt32:$pattern, CIR_UInt64:$len);

  let results = (outs CIR_VoidPtrType:$result);

  let assemblyFormat = [{
    `(`
      $src `,` $pattern `,` $len `)` attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// ReturnAddrOp and FrameAddrOp
//===----------------------------------------------------------------------===//

def CIR_ReturnAddrOp : CIR_Op<"return_address"> {
  let summary =
      "The return address of the current function, or of one of its callers";

  let description = [{
    Represents a call to builtin function ` __builtin_return_address` in CIR.
    This builtin function returns the return address of the current function,
    or of one of its callers.

    The `level` argument is number of frames to scan up the call stack.
    For instance, value of 0 yields the return address of the current function,
    value of 1 yields the return address of the caller of the current function,
    and so forth.

    Examples:

    ```mlir
    %p = return_address(%level) : !cir.ptr<!void>
    ```
  }];

  let arguments = (ins CIR_UInt32:$level);
  let results = (outs CIR_VoidPtrType:$result);
  let assemblyFormat = "`(` $level `)` attr-dict";
}

def CIR_FrameAddrOp : CIR_Op<"frame_address"> {
  let summary =
      "The frame address of the current function, or of one of its callers";

  let description = [{
    Represents a call to builtin function ` __builtin_frame_address` in CIR.
    This builtin function returns the frame address of the current function,
    or of one of its callers. The frame is the area on the stack that holds
    local variables and saved registers. The frame address is normally the
    address of the first word pushed on to the stack by the function.
    However, the exact definition depends upon the processor and the calling
    convention. If the processor has a dedicated frame pointer register, and
    the function has a frame, then __builtin_frame_address returns the value of
    the frame pointer register.

    The `level` argument is number of frames to scan up the call stack.
    For instance, value of 0 yields the frame address of the current function,
    value of 1 yields the frame address of the caller of the current function,
    and so forth.

    Examples:

    ```mlir
    %p = frame_address(%level) : !cir.ptr<!u8i>
    ```
  }];

  let arguments = (ins CIR_UInt32:$level);
  let results = (outs CIR_PointerType:$result);
  let assemblyFormat = "`(` $level `)` attr-dict `:` qualified(type($result))";
}

//===----------------------------------------------------------------------===//
// AddrOfReturnAddrOp
//===----------------------------------------------------------------------===//

def CIR_AddrOfReturnAddrOp : CIR_Op<"address_of_return_address"> {
  let summary = "The place stores the return address of the current function";

  let description = [{
    Represents a call to builtin function `_AddressOfReturnAddress` in CIR.
    This builtin function returns a pointer to the place in the stack frame
    where the return address of the current function is stored.

    Examples:

    ```mlir
    %addr = address_of_return_address() : !cir.ptr<!u8i>
    ```
  }];

  let results = (outs CIR_PointerType:$result);
  let assemblyFormat = "attr-dict `:` qualified(type($result))";
}

//===----------------------------------------------------------------------===//
// StackSaveOp & StackRestoreOp
//===----------------------------------------------------------------------===//

def CIR_StackSaveOp : CIR_Op<"stacksave"> {
  let summary = "remembers the current state of the function stack";
  let description = [{
    Saves current state of the function stack. Returns a pointer to an opaque object
    that later can be passed into cir.stackrestore.
    This is used during the lowering of variable length array allocas.

    This operation corresponds to LLVM intrinsic `stacksave`.

    ```mlir
    %0 = cir.stacksave : <!u8i>
    ```
  }];

  let results = (outs CIR_PointerType:$result);
  let assemblyFormat = "attr-dict `:` qualified(type($result))";
}

def CIR_StackRestoreOp : CIR_Op<"stackrestore"> {
  let summary = "restores the state of the function stack";
  let description = [{
    Restore the state of the function stack to the state it was
    in when the corresponding cir.stacksave executed.
    This is used during the lowering of variable length array allocas.

    This operation corresponds to LLVM intrinsic `stackrestore`.

    ```mlir
    %0 = cir.alloca !cir.ptr<!u8i>, !cir.ptr<!cir.ptr<!u8i>>, ["saved_stack"] {alignment = 8 : i64}
    %1 = cir.stacksave : <!u8i>
    cir.store %1, %0 : !cir.ptr<!u8i>, !cir.ptr<!cir.ptr<!u8i>>
    %2 = cir.load %0 : !cir.ptr<!cir.ptr<!u8i>>, !cir.ptr<!u8i>
    cir.stackrestore %2 : !cir.ptr<!u8i>
    ```
  }];

  let arguments = (ins CIR_PointerType:$ptr);
  let assemblyFormat = "$ptr attr-dict `:` qualified(type($ptr))";
}

//===----------------------------------------------------------------------===//
// LifetimeStartOp & LifetimeEndOp
//===----------------------------------------------------------------------===//

def CIR_LifetimeStartOp : CIR_Op<"lifetime.start", [
  DeclareOpInterfaceMethods<PromotableOpInterface>,
  DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>
]> {
  let summary = "marks the start of a variable's lifetime";
  let description = [{
    Marks the beginning of a stack variable's lifetime, allowing the
    compiler to reuse its stack slot after the corresponding
    `cir.lifetime.end`.

    This operation corresponds to the LLVM intrinsic `@llvm.lifetime.start`.

    ```mlir
    cir.lifetime.start %0 : !cir.ptr<!s32i>
    ```
  }];

  let arguments = (ins CIR_PointerType:$addr);
  let assemblyFormat = "$addr attr-dict `:` qualified(type($addr))";
}

def CIR_LifetimeEndOp : CIR_Op<"lifetime.end", [
  DeclareOpInterfaceMethods<PromotableOpInterface>,
  DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>
]> {
  let summary = "marks the end of a variable's lifetime";
  let description = [{
    Marks the end of a stack variable's lifetime, allowing the
    compiler to reuse its stack slot.

    This operation corresponds to the LLVM intrinsic `@llvm.lifetime.end`.

    ```mlir
    cir.lifetime.end %0 : !cir.ptr<!s32i>
    ```
  }];

  let arguments = (ins CIR_PointerType:$addr);
  let assemblyFormat = "$addr attr-dict `:` qualified(type($addr))";
}

//===----------------------------------------------------------------------===//
// DebugDeclareOp & DebugValueOp
//===----------------------------------------------------------------------===//

def CIR_DebugDeclareOp : CIR_Op<"debug.declare", [
  DeclareOpInterfaceMethods<PromotableOpInterface,
                            ["requiresReplacedValues", "visitReplacedValues"]>,
  DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>
]> {
  let summary = "declares a local variable's debug information on its slot";
  let description = [{
    Gives the local variable `varInfo`, an LLVM dialect `DILocalVariableAttr`,
    the slot `addr`, as `llvm.intr.dbg.declare` does. CIRGen makes it with
    `-fclangir-debug-info-at-cirgen`, and the lowering of ClangIR recorded with
    `-fclangir-fat-objects-debug-info` makes it from an alloca's recorded
    variable. When mem2reg promotes the alloca, it deletes the declaration and
    gives the variable each value stored to the slot, with a
    `cir.debug.value` after the store, and each block argument it makes, as
    for `llvm.intr.dbg.declare`; those values exist with or without the
    declaration, so the slot promotes as it does without it.

    ```mlir
    cir.debug.declare %0 : !cir.ptr<!s32i> {varInfo = #di_local_variable}
    ```
  }];

  let arguments = (ins CIR_PointerType:$addr, AnyAttr:$varInfo,
                       OptionalAttr<AnyAttr>:$locationExpr);
  let assemblyFormat = "$addr attr-dict `:` qualified(type($addr))";
}

def CIR_DebugValueOp : CIR_Op<"debug.value", [
  DeclareOpInterfaceMethods<PromotableOpInterface>,
  DeclareOpInterfaceMethods<DestructurableAccessorOpInterface>
]> {
  let summary = "gives a local variable's debug information a value";
  let description = [{
    Says that the local variable `varInfo`, an LLVM dialect
    `DILocalVariableAttr`, holds `value` from here on, as
    `llvm.intr.dbg.value` does.
  }];

  let arguments = (ins CIR_AnyType:$value, AnyAttr:$varInfo,
                       OptionalAttr<AnyAttr>:$locationExpr);
  let assemblyFormat = "$value attr-dict `:` type($value)";
}

//===----------------------------------------------------------------------===//
// InlineAsmOp
//===----------------------------------------------------------------------===//

def CIR_AsmFlavor : CIR_I32EnumAttr<"AsmFlavor", "ATT or Intel",
                                    [I32EnumAttrCase<"x86_att", 0>,
                                     I32EnumAttrCase<"x86_intel", 1>]>;

def CIR_InlineAsmOp : CIR_Op<"asm"> {
  let description = [{
    The `cir.asm` operation represents C/C++ asm inline.

    CIR constraints strings follow the same rules that are established for
    the C level assembler constraints with several differences caused by
    clang::AsmStmt processing.

    Thus, numbers that appears in the constraint string may also refer to:
    - the output variable index referenced by the input operands.
    - the index of early-clobber operand

    Operand attributes are a storage, where each element corresponds to the
    operand with the same index. The first index relates to the operation
    result (if any).
    The operands themselves are stored as VariadicOfVariadic in the following
    order: output, input and then in/out operands. When several output operands
    are present, the result type may be represented as an anonymous record type.

    Example:
    ```C++
    __asm__("foo" : : : );
    __asm__("bar $42 %[val]" : [val] "=r" (x), "+&r"(x));
    __asm__("baz $42 %[val]" : [val] "=r" (x), "+&r"(x) : "[val]"(y));
    ```

    ```mlir
    !rec_22anon2E022 = !cir.record<struct "anon.0" {!cir.int<s, 32>, !cir.int<s, 32>}>
    !rec_22anon2E122 = !cir.record<struct "anon.1" {!cir.int<s, 32>, !cir.int<s, 32>}>
    ...
    %0 = cir.alloca !s32i, !cir.ptr<!s32i>, ["x", init]
    %1 = cir.alloca !s32i, !cir.ptr<!s32i>, ["y", init]
    ...
    %2 = cir.load %0 : !cir.ptr<!s32i>, !s32i
    %3 = cir.load %1 : !cir.ptr<!s32i>, !s32i

    cir.asm(x86_att,
      out = [],
      in = [],
      in_out = [],
      {"foo" "~{dirflag},~{fpsr},~{flags}"}) side_effects

    cir.asm(x86_att,
      out = [],
      in = [],
      in_out = [%2 : !s32i],
      {"bar $$42 $0" "=r,=&r,1,~{dirflag},~{fpsr},~{flags}"}) -> !rec_22anon2E022

    cir.asm(x86_att,
      out = [],
      in = [%3 : !s32i],
      in_out = [%2 : !s32i],
      {"baz $$42 $0" "=r,=&r,0,1,~{dirflag},~{fpsr},~{flags}"}) -> !rec_22anon2E122
    ```
  }];

  let results = (outs Optional<CIR_AnyType>:$res);

  let arguments =
      (ins VariadicOfVariadic<AnyType, "operands_segments">:$asm_operands,
          StrAttr:$asm_string, StrAttr:$constraints, UnitAttr:$side_effects,
          CIR_AsmFlavor:$asm_flavor, ArrayAttr:$operand_attrs,
          DenseI32ArrayAttr:$operands_segments);

  let builders = [OpBuilder<(ins
      "llvm::ArrayRef<mlir::ValueRange>":$asmOperands,
      "llvm::StringRef":$asmString, "llvm::StringRef":$constraints,
      "bool":$sideEffects, "AsmFlavor":$asmFlavor,
      "llvm::ArrayRef<mlir::Attribute>":$operandAttrs)>];

  let hasCustomAssemblyFormat = 1;
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// InlineAsmGotoOp
//===----------------------------------------------------------------------===//

def CIR_InlineAsmGotoOp : CIR_Op<"asm.goto",
    [DeclareOpInterfaceMethods<BranchOpInterface, ["getSuccessorForOperands"]>,
     AttrSizedOperandSegments, Terminator, RecursiveMemoryEffects]> {
  let summary = "Inline assembly with goto labels (asm goto)";
  let description = [{
    The `cir.asm.goto` operation represents a GCC-style `asm goto` statement.
    Unlike `cir.asm`, this operation is a terminator because the inline
    assembly can branch to one of several goto label targets.

    Before the GotoSolver pass, the operation has no successors and uses
    `label_names` to reference goto labels symbolically. GotoSolver resolves
    the label names and rebuilds the operation with block successors:
    targets[0] is the fallthrough block, targets[1..] are the goto labels.
    Each target takes the values of its block's arguments from its group of
    `dest_operands`, as a `cir.br` does, so passes such as mem2reg treat a
    label like any other branch target. The lowering to the LLVM dialect
    forwards a group that is not empty through a block of its own, since the
    translation's `callbr` passes no values to its destinations.

    When the asm goto has register output operands, the operation produces
    a result (single value or anonymous record for multiple outputs), similar
    to `cir.asm`. The result is used in the fallthrough block for stores to
    the output lvalue destinations. At LLVM lowering, split blocks are created
    for indirect destinations to replicate the output stores (matching OGCG's
    `callbr` split-block pattern).

    Example:
    ```c
    asm goto("testl %0, %0; jne %l1" :: "r"(cond) :: label1, label2);
    asm goto("testl %0, %0; jne %l2" : "=r"(cond) : "r"(cond) :: label1, label2);
    ```
  }];

  // Use AnyType (not CIR_AnyType) because this op passes through CIR-to-LLVM
  // lowering with type-converted operands — after lowering, the result type
  // is an LLVM dialect type (e.g., i32), not a CIR type.
  let results = (outs Optional<AnyType>:$res);

  let arguments =
      (ins VariadicOfVariadic<AnyType, "operands_segments">:$asm_operands,
          StrAttr:$asm_string, StrAttr:$constraints, UnitAttr:$side_effects,
          CIR_AsmFlavor:$asm_flavor, ArrayAttr:$operand_attrs,
          DenseI32ArrayAttr:$operands_segments,
          StrArrayAttr:$label_names,
          VariadicOfVariadic<AnyType, "dest_operands_segments">:$dest_operands,
          DenseI32ArrayAttr:$dest_operands_segments);

  let successors = (successor VariadicSuccessor<AnySuccessor>:$targets);

  let hasCustomAssemblyFormat = 1;
  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// UnreachableOp
//===----------------------------------------------------------------------===//

def CIR_UnreachableOp : CIR_Op<"unreachable", [Terminator]> {
  let summary = "invoke immediate undefined behavior";
  let description = [{
    If the program control flow reaches a `cir.unreachable` operation, the
    program exhibits undefined behavior immediately. This operation is useful
    in cases where the unreachability of a program point needs to be explicitly
    marked.
  }];

  let assemblyFormat = "attr-dict";
}

//===----------------------------------------------------------------------===//
// TrapOp
//===----------------------------------------------------------------------===//

def CIR_TrapOp : CIR_Op<"trap", [Terminator]> {
  let summary = "Exit the program abnormally";
  let description = [{
    The cir.trap operation causes the program to exit abnormally. The
    implementations may implement this operation with different mechanisms. For
    example, an implementation may implement this operation by calling abort,
    while another implementation may implement this operation by executing an
    illegal instruction.
  }];

  let assemblyFormat = "attr-dict";
}

//===----------------------------------------------------------------------===//
// ArrayCtor & ArrayDtor
//===----------------------------------------------------------------------===//

class CIR_ArrayInitDestroy<string mnemonic> : CIR_Op<mnemonic> {
  let arguments =
      (ins Arg<CIR_PtrToArray, "array address", [MemWrite, MemRead]>:$addr);

  let regions = (region SizedRegion<1>:$body);
  let assemblyFormat = [{
    $addr `:` qualified(type($addr)) $body attr-dict
  }];

  let builders = [OpBuilder<(ins "mlir::Value":$addr,
                                "llvm::function_ref<void(mlir::OpBuilder &, "
                                "mlir::Location)>":$regionBuilder),
                            [{
        assert(regionBuilder && "builder callback expected");
        mlir::OpBuilder::InsertionGuard guard($_builder);
        mlir::Region *r = $_state.addRegion();
        $_state.addOperands(ValueRange{addr});
        $_builder.createBlock(r);
        regionBuilder($_builder, $_state.location);
    }]>];

  let hasLLVMLowering = false;
}

def CIR_ArrayCtor : CIR_ArrayInitDestroy<"array.ctor"> {
  let summary = "Initialize array elements with C++ constructors";
  let description = [{
    Initialize each array element using the same C++ constructor. This
    operation has one region, with one single block. The block has an
    incoming argument for the current array element to initialize.

    Example:

    ```mlir
    cir.array.ctor(%0 : !cir.ptr<!cir.array<!rec_S x 42>>) {
      ^bb0(%arg0: !cir.ptr<!rec_S>):
        cir.call @some_ctor(%arg0) : (!cir.ptr<!rec_S>) -> ()
        cir.yield
    }
    ```
  }];
}

def CIR_ArrayDtor : CIR_ArrayInitDestroy<"array.dtor"> {
  let summary = "Destroy array elements with C++ dtors";
  let description = [{
    Destroy each array element using the same C++ destructor. This
    operation has one region, with one single block. The block has an
    incoming argument for the current array element to destruct.

    Example:

    ```mlir
    cir.array.dtor(%0 : !cir.ptr<!cir.array<!rec_S x 42>>) {
      ^bb0(%arg0: !cir.ptr<!rec_S>):
        cir.call @some_dtor(%arg0) : (!cir.ptr<!rec_S>) -> ()
        cir.yield
    }
    ```
  }];
}

//===----------------------------------------------------------------------===//
// DeleteArrayOp
//===----------------------------------------------------------------------===//

def CIR_DeleteArrayOp : CIR_Op<"delete.array"> {
  let summary = "Delete address representing an array";
  let description = [{
    `cir.delete.array` operation deletes an array. For example, `delete[] ptr;`
    will be translated to `cir.delete.array %ptr`.
  }];

  let arguments = (ins CIR_PointerType:$address);

  let assemblyFormat = [{
    $address `:` type($address) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// GetRuntimeMemberOp
//===----------------------------------------------------------------------===//

def CIR_GetRuntimeMemberOp : CIR_Op<"get_runtime_member"> {
  let summary = "Get the address of a member of a record";
  let description = [{
    The `cir.get_runtime_member` operation gets the address of a member from
    the input record. The target member is given by a value of type
    `!cir.data_member` (i.e. a pointer-to-data-member value).

    This operation differs from `cir.get_member` in when the target member can
    be determined. For the `cir.get_member` operation, the target member is
    specified as a constant index so the member it returns access to is known
    when the operation is constructed. For the `cir.get_runtime_member`
    operation, the target member is given through a pointer-to-data-member
    value which is unknown until the program being compiled is executed. In
    other words, `cir.get_member` represents a normal member access through the
    `.` operator in C/C++:

    ```cpp
    struct Foo { int x; };
    Foo f;
    (void)f.x;  // cir.get_member
    ```

    And `cir.get_runtime_member` represents a member access through the `.*` or
    the `->*` operator in C++:

    ```cpp
    struct Foo { int x; }
    Foo f;
    Foo *p;
    int Foo::*member;

    (void)f.*member;   // cir.get_runtime_member
    (void)p->*member;  // cir.get_runtime_member
    ```

    This operation expects a pointer to the base record as well as the pointer
    to the target member.
  }];

  let arguments = (ins Arg<CIR_PtrToRecordType,
                           "address of the record object", [MemRead]>:$addr,
      Arg<CIR_DataMemberType, "pointer to the target member">:$member,
      CIR_GEPNoWrapFlagsProp:$noWrapFlags);

  let results = (outs Res<CIR_PointerType, "">:$result);

  let assemblyFormat = [{
    ($noWrapFlags^)? $addr `[` $member `:` qualified(type($member)) `]`
    attr-dict `:` qualified(type($addr)) `->` qualified(type($result))
  }];

  let hasVerifier = 1;

  let hasCXXABILowering = true;
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// GetMethodOp
//===----------------------------------------------------------------------===//

def CIR_GetMethodOp : CIR_Op<"get_method"> {
  let summary = "Resolve a method to a function pointer as callee";
  let description = [{
    The `cir.get_method` operation takes a pointer to method (!cir.method) and
    a pointer to a class object (!cir.ptr<!cir.record>>) as input, and
    yields a function pointer that points to the actual function corresponding
    to the input method. The operation also applies any necessary adjustments to
    the input object pointer for calling the method and yields the adjusted
    pointer.

    This operation is generated when calling a method through a pointer-to-
    member-function in C++:

    ```cpp
    // Foo *object;
    // int arg;
    // void (Foo::*method)(int);

    (object->*method)(arg);
    ```

    The code above will generate CIR similar to:

    ```mlir
    %callee, %this, %disc = cir.get_method %method, %object
    cir.call %callee(%this, %arg)
    ```

    The method type must match the callee type. That is:
    - The return type of the method must match the return type of the callee.
    - The first parameter of the callee must have type `!cir.ptr<!cir.void>`.
    - Types of other parameters of the callee must match the parameters of the
      method.
  }];

  let arguments = (ins CIR_MethodType:$method, CIR_PtrToRecordType:$object);
  let results = (outs CIR_PtrToFunc:$callee, CIR_VoidPtrType:$adjusted_this,
                      CIR_IntType:$ptrauth_discriminator);

  let assemblyFormat = [{
    $method `,` $object
    `:` `(` qualified(type($method)) `,` qualified(type($object)) `)`
    `->` `(` qualified(type($callee)) `,` qualified(type($adjusted_this)) `,`
               qualified(type($ptrauth_discriminator)) `)`
    attr-dict
  }];

  let hasVerifier = 1;
  let hasLLVMLowering = false;
  let hasCXXABILowering = true;
}

//===----------------------------------------------------------------------===//
// VecCreate
//===----------------------------------------------------------------------===//

def CIR_VecCreateOp : CIR_Op<"vec.create", [Pure]> {
  let summary = "Create a vector value";
  let description = [{
    The `cir.vec.create` operation creates a vector value with the given element
    values. The number of element arguments must match the number of elements
    in the vector type.
  }];

  let arguments = (ins Variadic<CIR_VectorElementType>:$elements);
  let results = (outs CIR_VectorType:$result);

  let assemblyFormat = [{
    `(` ($elements^ `:` type($elements))? `)` `:` qualified(type($result))
    attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// VecInsertOp
//===----------------------------------------------------------------------===//

def CIR_VecInsertOp
    : CIR_Op<"vec.insert",
             [Pure,
              TypesMatchWith<
                  "argument type matches vector element type", "vec", "value",
                  "mlir::cast<cir::VectorType>($_self).getElementType()">,
              AllTypesMatch<["result", "vec"]>]> {
  let summary = "Insert one element into a vector object";
  let description = [{
    The `cir.vec.insert` operation produces a new vector by replacing
    the element of the input vector at `index` with `value`.

    ```mlir
    %value = cir.const #cir.int<5> : !s32i
    %index = cir.const #cir.int<2> : !s32i
    %vec_tmp = cir.load %0 : !cir.ptr<!cir.vector<4 x !s32i>>, !cir.vector<4 x !s32i>
    %new_vec = cir.vec.insert %value, %vec_tmp[%index : !s32i] : !cir.vector<4 x !s32i>
    ```
  }];

  let arguments = (ins CIR_VectorType:$vec, CIR_VectorElementType:$value,
      CIR_AnyFundamentalIntType:$index);

  let results = (outs CIR_VectorType:$result);

  let assemblyFormat = [{
    $value `,` $vec `[` $index `:` type($index) `]` attr-dict `:`
    qualified(type($vec))
  }];
}

//===----------------------------------------------------------------------===//
// VecExtractOp
//===----------------------------------------------------------------------===//

def CIR_VecExtractOp
    : CIR_Op<"vec.extract",
             [Pure,
              TypesMatchWith<
                  "type of 'result' matches element type of 'vec'", "vec",
                  "result",
                  "mlir::cast<cir::VectorType>($_self).getElementType()">]> {
  let summary = "Extract one element from a vector object";
  let description = [{
    The `cir.vec.extract` operation extracts the element at the given index
    from a vector object.

    ```mlir
    %tmp = cir.load %vec : !cir.ptr<!cir.vector<4 x !s32i>>, !cir.vector<4 x !s32i>
    %idx = cir.const #cir.int<1> : !s32i
    %element = cir.vec.extract %tmp[%idx : !s32i] : !cir.vector<4 x !s32i>
    ```
  }];

  let arguments = (ins CIR_VectorType:$vec, CIR_AnyFundamentalIntType:$index);
  let results = (outs CIR_VectorElementType:$result);

  let assemblyFormat = [{
    $vec `[` $index `:` type($index) `]` attr-dict `:` qualified(type($vec))
  }];

  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// VecCmpOp
//===----------------------------------------------------------------------===//

def CIR_VecCmpOp : CIR_Op<"vec.cmp", [Pure, SameTypeOperands]> {
  let summary = "Compare two vectors";
  let description = [{
    The `cir.vec.cmp` operation does an element-wise comparison of two vectors
    of the same type. The result is a vector of the same size as the operands
    whose element type is the signed integral type that is the same size as the
    element type of the operands. The values in the result are 0 or -1.

    ```mlir
    %eq = cir.vec.cmp(eq, %vec_a, %vec_b) : !cir.vector<4 x !s32i>, !cir.vector<4 x !s32i>
    %lt = cir.vec.cmp(lt, %vec_a, %vec_b) : !cir.vector<4 x !s32i>, !cir.vector<4 x !s32i>
    ```
  }];

  let arguments = (ins CIR_CmpOpKind:$kind, CIR_VectorType:$lhs,
      CIR_VectorType:$rhs, CIR_FastMathFlagsProp:$fastMathFlags);

  let results = (outs CIR_VectorType:$result);

  let assemblyFormat = [{
    `(` $kind `,` $lhs `,` $rhs `)` ($fastMathFlags^)?
    `:` qualified(type($lhs)) `,`
    qualified(type($result)) attr-dict
  }];

  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// VecShuffleOp
//===----------------------------------------------------------------------===//

// TODO: Create an interface that both VecShuffleOp and VecShuffleDynamicOp
// implement.  This could be useful for passes that don't care how the vector
// shuffle was specified.

def CIR_VecShuffleOp
    : CIR_Op<"vec.shuffle", [Pure, AllTypesMatch<["vec1", "vec2"]>]> {
  let summary = "Combine two vectors using indices passed as constant integers";
  let description = [{
    The `cir.vec.shuffle` operation implements the documented form of Clang's
    `__builtin_shufflevector`, where the indices of the shuffled result are
    integer constants.

    The two input vectors, which must have the same type, are concatenated.
    Each of the integer constant arguments is interpreted as an index into that
    concatenated vector, with a value of -1 meaning that the result value
    doesn't matter. The result vector, which must have the same element type as
    the input vectors and the same number of elements as the list of integer
    constant indices, is constructed by taking the elements at the given
    indices from the concatenated vector. The size of the result vector does
    not have to match the size of the individual input vectors or of the
    concatenated vector.

    ```mlir
    %new_vec = cir.vec.shuffle(%vec_1, %vec_2 : !cir.vector<2 x !s32i>)
        [#cir.int<3> : !s64i, #cir.int<1> : !s64i] : !cir.vector<2 x !s32i>
    ```
  }];

  let arguments = (ins CIR_VectorType:$vec1, CIR_VectorType:$vec2,
      CIR_IntArrayAttr:$indices);

  let results = (outs CIR_VectorType:$result);
  let assemblyFormat = [{
    `(` $vec1 `,` $vec2 `:` qualified(type($vec1)) `)` $indices `:`
     qualified(type($result)) attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// VecShuffleDynamicOp
//===----------------------------------------------------------------------===//

def CIR_VecShuffleDynamicOp
    : CIR_Op<"vec.shuffle.dynamic", [Pure, AllTypesMatch<["vec", "result"]>]> {
  let summary = "Shuffle a vector using indices in another vector";
  let description = [{
    The `cir.vec.shuffle.dynamic` operation implements the undocumented form of
    Clang's __builtin_shufflevector, where the indices of the shuffled result
    can be runtime values.

    There are two input vectors, which must have the same number of elements.
    The second input vector must have an integral element type. The elements of
    the second vector are interpreted as indices into the first vector. The
    result vector is constructed by taking the elements from the first input
    vector from the indices indicated by the elements of the second vector.

    ```mlir
    %new_vec = cir.vec.shuffle.dynamic %vec : !cir.vector<4 x !s32i>, %indices
        : !cir.vector<4 x !s32i>
    ```
  }];

  let arguments = (ins CIR_VectorType:$vec, CIR_VectorOfIntType:$indices);
  let results = (outs CIR_VectorType:$result);
  let assemblyFormat = [{
    $vec `:` qualified(type($vec)) `,` $indices `:` qualified(type($indices))
    attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// VecTernaryOp
//===----------------------------------------------------------------------===//

def CIR_VecTernaryOp
    : CIR_Op<"vec.ternary", [Pure, AllTypesMatch<["result", "lhs", "rhs"]>]> {
  let summary = "The `cond ? a : b` ternary operator for vector types";
  let description = [{
    The `cir.vec.ternary` operation represents the C/C++ ternary operator,
    `?:`, for vector types, which does a `select` on individual elements of the
    vectors. Unlike a regular `?:` operator, there is no short circuiting. All
    three arguments are always evaluated.  Because there is no short
    circuiting, there are no regions in this operation, unlike cir.ternary.

    The first argument is a vector of integral or boolean type. The second and third
    arguments are vectors of the same type and have the same number of elements
    as the first argument.

    The result is a vector of the same type as the second and third arguments.
    Each element of the result is `(bool)a[n] ? b[n] : c[n]`.
  }];

  let arguments = (ins CIR_VectorOfIntOrBoolType:$cond, CIR_VectorType:$lhs,
      CIR_VectorType:$rhs);

  let results = (outs CIR_VectorType:$result);
  let assemblyFormat = [{
    `(` $cond `,` $lhs`,` $rhs `)` `:` qualified(type($cond)) `,`
    qualified(type($lhs)) attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// VecSplatOp
//===----------------------------------------------------------------------===//

def CIR_VecSplatOp
    : CIR_Op<"vec.splat",
             [Pure,
              TypesMatchWith<
                  "type of 'value' matches element type of 'result'", "result",
                  "value",
                  "mlir::cast<cir::VectorType>($_self).getElementType()">]> {
  let summary = "Convert a scalar into a vector";
  let description = [{
    The `cir.vec.splat` operation creates a vector value from a scalar value.
    All elements of the vector have the same value, that of the given scalar.

    It's a separate operation from `cir.vec.create` because more
    efficient LLVM IR can be generated for it, and because some optimization and
    analysis passes can benefit from knowing that all elements of the vector
    have the same value.

    ```mlir
    %value = cir.const #cir.int<3> : !s32i
    %value_vec = cir.vec.splat %value : !s32i, !cir.vector<4 x !s32i>
    ```
  }];

  let arguments = (ins CIR_VectorElementType:$value);
  let results = (outs CIR_VectorType:$result);

  let assemblyFormat = [{
    $value `:` type($value) `,` qualified(type($result)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// BaseClassAddrOp
//===----------------------------------------------------------------------===//

def CIR_BaseClassAddrOp : CIR_Op<"base_class_addr"> {
  let summary = "Get the base class address for a class/struct";
  let description = [{
    The `cir.base_class_addr` operaration gets the address of a particular
    non-virtual base class given a derived class pointer. The offset in bytes
    of the base class must be passed in, since it is easier for the front end
    to calculate that than the MLIR passes. The operation contains a flag for
    whether or not the operand may be nullptr. That depends on the context and
    cannot be known by the operation, and that information affects how the
    operation is lowered.

    The validity of the relationship of derived and base cannot yet be verified.
    If the target class is not a valid base class for the object, the behavior
    is undefined.

    Example:
    ```c++
    struct Base { };
    struct Derived : Base { };
    Derived d;
    Base& b = d;
    ```
    will generate
    ```mlir
    %3 = cir.base_class_addr %1 : !cir.ptr<!rec_Derived> nonnull [0] -> !cir.ptr<!rec_Base>
    ```
  }];

  let arguments = (ins Arg<CIR_PointerType,
                           "derived class pointer", [MemRead]>:$derived_addr,
      IndexAttr:$offset, UnitAttr:$assume_not_null);

  let results = (outs Res<CIR_PointerType, "">:$base_addr);

  let assemblyFormat = [{
      $derived_addr `:` qualified(type($derived_addr))
      (`nonnull` $assume_not_null^)?
      ` ` `[` $offset `]` `->` qualified(type($base_addr)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// DerivedClassAddrOp
//===----------------------------------------------------------------------===//

def CIR_DerivedClassAddrOp : CIR_Op<"derived_class_addr"> {
  let summary = "Get the derived class address for a class/struct";
  let description = [{
    The `cir.derived_class_addr` operaration gets the address of a particular
    derived class given a non-virtual base class pointer. The offset in bytes
    of the base class must be passed in, similar to `cir.base_class_addr`, but
    going into the other direction. This means lowering to a negative offset.

    The operation contains a flag for whether or not the operand may be nullptr.
    That depends on the context and cannot be known by the operation, and that
    information affects how the operation is lowered.

    The validity of the relationship of derived and base cannot yet be verified.
    If the target class is not a valid derived class for the object, the
    behavior is undefined.

    Example:
    ```c++
    class A {};
    class B : public A {};

    B *getAsB(A *a) {
      return static_cast<B*>(a);
    }
    ```

    leads to
    ```mlir
      %2 = cir.load %0 : !cir.ptr<!cir.ptr<!rec_A>>, !cir.ptr<!rec_A>
      %3 = cir.base_class_addr %2 : !cir.ptr<!rec_B> [0] -> !cir.ptr<!rec_A>
    ```
  }];

  let arguments =
      (ins Arg<CIR_PointerType, "base class pointer", [MemRead]>:$base_addr,
          IndexAttr:$offset, UnitAttr:$assume_not_null);

  let results = (outs Res<CIR_PointerType, "">:$derived_addr);

  let assemblyFormat = [{
      $base_addr `:` qualified(type($base_addr))
      (`nonnull` $assume_not_null^)?
      ` ` `[` $offset `]` `->` qualified(type($derived_addr)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// BaseDataMemberOp & DerivedDataMemberOp
//===----------------------------------------------------------------------===//

def CIR_BaseDataMemberOp : CIR_Op<"base_data_member", [Pure]> {
  let summary =
      "Cast a derived class data member pointer to a base class data member "
      "pointer";
  let description = [{
    The `cir.base_data_member` operation casts a data member pointer of type
    `T Derived::*` to a data member pointer of type `T Base::*`, where `Base`
    is an accessible non-ambiguous non-virtual base class of `Derived`.

    The `offset` parameter gives the offset in bytes of the `Base` base class
    subobject within a `Derived` object.
  }];

  let arguments = (ins CIR_DataMemberType:$src, IndexAttr:$offset);
  let results = (outs CIR_DataMemberType:$result);

  let assemblyFormat = [{
    $src `[` $offset `]` `:` qualified(type($src)) `->` qualified(type($result)) attr-dict
  }];

  let hasVerifier = 1;
  let hasLLVMLowering = false;
  let hasCXXABILowering = true;
}

def CIR_DerivedDataMemberOp : CIR_Op<"derived_data_member", [Pure]> {
  let summary =
      "Cast a base class data member pointer to a derived class data member "
      "pointer";
  let description = [{
    The `cir.derived_data_member` operation casts a data member pointer of type
    `T Base::*` to a data member pointer of type `T Derived::*`, where `Base`
    is an accessible non-ambiguous non-virtual base class of `Derived`.

    The `offset` parameter gives the offset in bytes of the `Base` base class
    subobject within a `Derived` object.
  }];

  let arguments = (ins CIR_DataMemberType:$src, IndexAttr:$offset);
  let results = (outs CIR_DataMemberType:$result);

  let assemblyFormat = [{
    $src `[` $offset `]` `:` qualified(type($src)) `->` qualified(type($result)) attr-dict
  }];

  let hasVerifier = 1;
  let hasLLVMLowering = false;
  let hasCXXABILowering = true;
}

//===----------------------------------------------------------------------===//
// BaseMethodOp & DerivedMethodOp
//===----------------------------------------------------------------------===//

def CIR_BaseMethodOp : CIR_Op<"base_method", [Pure]> {
  let summary =
      "Cast a derived class member function pointer to a base class member "
      "function pointer";
  let description = [{
    The `cir.base_method` operation casts a member function pointer of type
    `R (Derived::*)(Args...)` to a member function pointer of type
    `R (Base::*)(Args...)`, where `Base` is an accessible non-ambiguous
    non-virtual base class of `Derived`.

    The `offset` parameter gives the offset in bytes of the `Base` base class
    subobject within a `Derived` object.
  }];

  let arguments = (ins CIR_MethodType:$src, IndexAttr:$offset);
  let results = (outs CIR_MethodType:$result);

  let assemblyFormat = [{
    `(` $src `:` qualified(type($src)) `)` `[` $offset `]` `->` qualified(type($result)) attr-dict
  }];

  let hasLLVMLowering = false;
  let hasCXXABILowering = true;
}

def CIR_DerivedMethodOp : CIR_Op<"derived_method", [Pure]> {
  let summary =
      "Cast a base class member function pointer to a derived class member "
      "function pointer";
  let description = [{
    The `cir.derived_method` operation casts a member function pointer of type
    `R (Base::*)(Args...)` to a member function pointer of type
    `R (Derived::*)(Args...)`, where `Base` is an accessible non-ambiguous
    non-virtual base class of `Derived`.

    The `offset` parameter gives the offset in bytes of the `Base` base class
    subobject within a `Derived` object.
  }];

  let arguments = (ins CIR_MethodType:$src, IndexAttr:$offset);
  let results = (outs CIR_MethodType:$result);

  let assemblyFormat = [{
    `(` $src `:` qualified(type($src)) `)` `[` $offset `]` `->` qualified(type($result)) attr-dict
  }];

  let hasLLVMLowering = false;
  let hasCXXABILowering = true;
}

//===----------------------------------------------------------------------===//
//===----------------------------------------------------------------------===//

def CIR_ComplexCreateOp : CIR_Op<"complex.create", [Pure, SameTypeOperands]> {
  let summary = "Create a complex value from its real and imaginary parts";
  let description = [{
    The `cir.complex.create` operation takes two operands that represent the
    real and imaginary part of a complex number, and yields the complex number.

    ```mlir
    %0 = cir.const #cir.fp<1.000000e+00> : !cir.double
    %1 = cir.const #cir.fp<2.000000e+00> : !cir.double
    %2 = cir.complex.create %0, %1 : !cir.double -> !cir.complex<!cir.double>
    ```
  }];

  let results = (outs CIR_ComplexType:$result);
  let arguments = (ins CIR_AnyIntOrFloatType:$real,
      CIR_AnyIntOrFloatType:$imag);

  let assemblyFormat = [{
    $real `,` $imag
    `:` qualified(type($real)) `->` qualified(type($result)) attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// ComplexRealOp
//===----------------------------------------------------------------------===//

def CIR_ComplexRealOp : CIR_Op<"complex.real", [Pure]> {
  let summary = "Extract the real part of a complex value";
  let description = [{
    `cir.complex.real` operation takes an operand of `!cir.complex`, `cir.int`, 
    `!cir.bool` or `!cir.float`. If the operand is `!cir.complex`, the real 
    part of it will be returned, otherwise the value returned unmodified. 

    Example:

    ```mlir
    %real = cir.complex.real %complex : !cir.complex<!cir.float> -> !cir.float
    %real = cir.complex.real %scalar : !cir.float -> !cir.float
    ```
  }];

  let results = (outs CIR_AnyIntOrBoolOrFloatType:$result);
  let arguments = (ins CIR_AnyComplexOrIntOrBoolOrFloatType:$operand);

  let assemblyFormat = [{
    $operand `:` qualified(type($operand)) `->` qualified(type($result))
    attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// ComplexImagOp
//===----------------------------------------------------------------------===//

def CIR_ComplexImagOp : CIR_Op<"complex.imag", [Pure]> {
  let summary = "Extract the imaginary part of a complex value";
  let description = [{
    `cir.complex.imag` operation takes an operand of `!cir.complex`, `!cir.int`
    `!cir.bool` or `!cir.float`. If the operand is `!cir.complex`, the imag 
    part of it will be returned, otherwise a zero value will be returned.  

    Example:

    ```mlir
    %imag = cir.complex.imag %complex : !cir.complex<!cir.float> -> !cir.float
    %imag = cir.complex.imag %scalar : !cir.float -> !cir.float
    ```
  }];

  let results = (outs CIR_AnyIntOrBoolOrFloatType:$result);
  let arguments = (ins CIR_AnyComplexOrIntOrBoolOrFloatType:$operand);

  let assemblyFormat = [{
    $operand `:` qualified(type($operand)) `->` qualified(type($result))
    attr-dict
  }];

  let hasVerifier = 1;
  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// ComplexRealPtrOp
//===----------------------------------------------------------------------===//

def CIR_ComplexRealPtrOp : CIR_Op<"complex.real_ptr", [Pure]> {
  let summary = "Derive a pointer to the real part of a complex value";
  let description = [{
    `cir.complex.real_ptr` operation takes a pointer operand that points to a
    complex value of type `!cir.complex` and yields a pointer to the real part
    of the operand.

    Example:

    ```mlir
    %1 = cir.complex.real_ptr %0 : !cir.ptr<!cir.complex<!cir.double>>
      -> !cir.ptr<!cir.double>
    ```
  }];

  let results = (outs CIR_PtrToIntOrFloatType:$result);
  let arguments = (ins CIR_PtrToComplexType:$operand);

  let assemblyFormat = [{
    $operand `:`
    qualified(type($operand)) `->` qualified(type($result)) attr-dict
  }];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// ComplexImagPtrOp
//===----------------------------------------------------------------------===//

def CIR_ComplexImagPtrOp : CIR_Op<"complex.imag_ptr", [Pure]> {
  let summary = "Derive a pointer to the imaginary part of a complex value";
  let description = [{
    `cir.complex.imag_ptr` operation takes a pointer operand that points to a
    complex value of type `!cir.complex` and yields a pointer to the imaginary
    part of the operand.

    Example:

    ```mlir
    %1 = cir.complex.imag_ptr %0 : !cir.ptr<!cir.complex<!cir.double>>
      -> !cir.ptr<!cir.double>
    ```
  }];

  let arguments = (ins CIR_PtrToComplexType:$operand);
  let results = (outs CIR_PtrToIntOrFloatType:$result);

  let assemblyFormat = [{
    $operand `:`
    qualified(type($operand)) `->` qualified(type($result)) attr-dict
  }];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// ComplexAddOp
//===----------------------------------------------------------------------===//

def CIR_ComplexAddOp
    : CIR_Op<"complex.add", [Pure, SameOperandsAndResultType]> {
  let summary = "Complex addition";
  let description = [{
    The `cir.complex.add` operation takes two complex numbers and returns
    their sum.

    Example:

    ```mlir
    %2 = cir.complex.add %0, %1 : !cir.complex<!cir.float>
    ```
  }];

  let arguments = (ins CIR_ComplexType:$lhs, CIR_ComplexType:$rhs,
      CIR_FastMathFlagsProp:$fastMathFlags);

  let results = (outs CIR_ComplexType:$result);

  let assemblyFormat = [{
    $lhs `,` $rhs ($fastMathFlags^)? `:` qualified(type($result)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// ComplexSubOp
//===----------------------------------------------------------------------===//

def CIR_ComplexSubOp
    : CIR_Op<"complex.sub", [Pure, SameOperandsAndResultType]> {
  let summary = "Complex subtraction";
  let description = [{
    The `cir.complex.sub` operation takes two complex numbers and returns
    their difference.

    Example:

    ```mlir
    %2 = cir.complex.sub %0, %1 : !cir.complex<!cir.float>
    ```
  }];

  let arguments = (ins CIR_ComplexType:$lhs, CIR_ComplexType:$rhs,
      CIR_FastMathFlagsProp:$fastMathFlags);

  let results = (outs CIR_ComplexType:$result);

  let assemblyFormat = [{
    $lhs `,` $rhs ($fastMathFlags^)? `:` qualified(type($result)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// ComplexMulOp & ComplexDivOp
//===----------------------------------------------------------------------===//

def CIR_ComplexRangeKind
    : CIR_I32EnumAttr<"ComplexRangeKind",
                      "complex multiplication and division implementation",
                      [I32EnumAttrCase<"Full", 0, "full">,
                       I32EnumAttrCase<"Improved", 1, "improved">,
                       I32EnumAttrCase<"Promoted", 2, "promoted">,
                       I32EnumAttrCase<"Basic", 3, "basic">,
]>;

def CIR_ComplexMulOp
    : CIR_Op<"complex.mul", [Pure, SameOperandsAndResultType]> {
  let summary = "Complex multiplication";
  let description = [{
    The `cir.complex.mul` operation takes two complex numbers and returns
    their product.

    For complex types with floating-point components, the `range` attribute
    specifies the algorithm to be used when the operation is lowered to
    the LLVM dialect. For multiplication, 'improved', 'promoted', and 'basic'
    are all handled equivalently, producing the algebraic formula with no
    special handling for NaN value. If 'full' is used, a runtime-library
    function is called if one of the intermediate calculations produced
    a NaN value.

    Example:

    ```mlir
    %2 = cir.complex.mul %0, %1 range(basic) : !cir.complex<!cir.float>
    %2 = cir.complex.mul %0, %1 range(full) : !cir.complex<!cir.float>
    ```
  }];

  let arguments = (ins CIR_ComplexType:$lhs, CIR_ComplexType:$rhs,
      CIR_ComplexRangeKind:$range,
      CIR_FastMathFlagsProp:$fastMathFlags);

  let results = (outs CIR_ComplexType:$result);

  let assemblyFormat = [{
    $lhs `,` $rhs `range` `(` $range `)` ($fastMathFlags^)?
        `:` qualified(type($result)) attr-dict
  }];

  let hasLLVMLowering = false;
}

def CIR_ComplexDivOp
    : CIR_Op<"complex.div", [Pure, SameOperandsAndResultType]> {
  let summary = "Complex division";
  let description = [{
    The `cir.complex.div` operation takes two complex numbers and returns
    their quotient.

    For complex types with floating-point components, the `range` attribute
    specifies the algorithm to be used when the operation is lowered to
    the LLVM dialect. For division, 'improved' produces Smith's algorithms for
    Complex division with no additional handling for NaN values. If 'promoted'
    is used, the values are promoted to a higher precision type, if possible,
    and the calculation is performed using the algebraic formula, with
    no additional handling for NaN values. We fall back on Smith's algorithm
    when the target doesn't support a higher precision type. If 'full' is used,
    a runtime-library function is called if one of the intermediate
    calculations produced a NaN value. and for 'basic' algebraic formula with
    no additional handling for the NaN value will be used. For integers types
    `range` attribute will be ignored.

    Example:

    ```mlir
    %2 = cir.complex.div %0, %1 range(basic) : !cir.complex<!cir.float>
    %2 = cir.complex.div %0, %1 range(full) : !cir.complex<!cir.float>
    ```
  }];

  let arguments = (ins CIR_ComplexType:$lhs, CIR_ComplexType:$rhs,
      CIR_ComplexRangeKind:$range,
      CIR_FastMathFlagsProp:$fastMathFlags);

  let results = (outs CIR_ComplexType:$result);

  let assemblyFormat = [{
    $lhs `,` $rhs `range` `(` $range `)` ($fastMathFlags^)?
        `:` qualified(type($result)) attr-dict
  }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// Bit Manipulation Operations
//===----------------------------------------------------------------------===//

class CIR_BitOpBase<string mnemonic, TypeConstraint operandTy>
    : CIR_Op<mnemonic, [Pure, SameOperandsAndResultType]> {
  let arguments = (ins operandTy:$input);
  let results = (outs operandTy:$result);

  let assemblyFormat = [{
    $input `:` type($result) attr-dict
  }];

  let hasFolder = 1;
}

class CIR_BitZeroCountOpBase<string mnemonic, TypeConstraint operandTy>
    : CIR_BitOpBase<mnemonic, operandTy> {
  let arguments = (ins operandTy:$input, UnitAttr:$poison_zero);

  let assemblyFormat = [{
    $input (`poison_zero` $poison_zero^)?
    `:` type($result) attr-dict
  }];
}

def CIR_BitClrsbOp : CIR_BitOpBase<"clrsb", CIR_SIntOfWidths<[32, 64]>> {
  let summary = "Get the number of leading redundant sign bits in the input";
  let description = [{
    Compute the number of leading redundant sign bits in the input integer.

    The input integer must be a signed integer. The most significant bit of the
    input integer is the sign bit. The `cir.clrsb` operation returns the number
    of consecutive bits following the sign bit that are identical to the sign
    bit.

    The bit width of the input integer must be either 32 or 64.

    Examples:

    ```mlir
    // %0 = 0b1101_1110_1010_1101_1011_1110_1110_1111
    %0 = cir.const #cir.int<3735928559> : !s32i
    // %1 will be 1 because there is 1 bit following the most significant bit
    // that is identical to it.
    %1 = cir.clrsb %0 : !s32i

    // %2 = 1, 0b0000_0000_0000_0000_0000_0000_0000_0001
    %2 = cir.const #cir.int<1> : !s32i
    // %3 will be 30 because there are 30 consecutive bits following the sign
    // bit that are identical to the sign bit.
    %3 = cir.clrsb %2 : !s32i
    ```
  }];
}

def CIR_BitClzOp
    : CIR_BitZeroCountOpBase<"clz", CIR_AnyUIntType> {
  let summary = "Get the number of leading 0-bits in the input";
  let description = [{
    Compute the number of leading 0-bits in the input.

    The input integer must be an unsigned integer. The `cir.clz` operation
    returns the number of consecutive 0-bits at the most significant bit
    position in the input.

    If the `poison_zero` attribute is present, this operation will have
    undefined behavior if the input value is 0.

    Example:

    ```mlir
    // %0 = 0b0000_0000_0000_0000_0000_0000_0000_1000
    %0 = cir.const #cir.int<8> : !u32i
    // %1 will be 28
    %1 = cir.clz %0 poison_zero : !u32i
    ```
  }];
}

def CIR_BitCtzOp
    : CIR_BitZeroCountOpBase<"ctz", CIR_AnyUIntType> {
  let summary = "Get the number of trailing 0-bits in the input";
  let description = [{
    Compute the number of trailing 0-bits in the input.

    The input integer must be an unsigned integer. The `cir.ctz` operation
    counts the number of consecutive 0-bits starting from the least significant
    bit.

    If the `poison_zero` attribute is present, this operation will have
    undefined behavior if the input value is 0.

    Example:

    ```mlir
    // %0 = 0b1000
    %0 = cir.const #cir.int<8> : !u32i
    // %1 will be 3
    %1 = cir.ctz %0 poison_zero : !u32i
    ```
  }];
}

def CIR_BitFfsOp : CIR_BitOpBase<"ffs", CIR_SIntOfWidths<[32, 64]>> {
  let summary = "Get the position of the least significant 1-bit in input";
  let description = [{
    Compute the 1-based position of the least significant 1-bit of the input.

    The input integer must be a signed integer. The `cir.ffs` operation returns
    one plus the index of the least significant 1-bit of the input signed
    integer. If the input integer is 0, `cir.ffs` yields 0.

    Example:

    ```mlir
    !s32i = !cir.int<s, 32>

    // %0 = 0x0010_1000
    %0 = cir.const #cir.int<40> : !s32i
    // #1 will be 4 since the 4th least significant bit is 1.
    %1 = cir.ffs %0 : !s32i
    ```
  }];
}

def CIR_BitParityOp : CIR_BitOpBase<"parity", CIR_UIntOfWidths<[32, 64]>> {
  let summary = "Get the parity of input";
  let description = [{
    Compute the parity of the input. The parity of an integer is the number of
    1-bits in it modulo 2.

    The input must be an unsigned integer.

    Example:

    ```mlir
    // %0 = 0x0110_1000
    %0 = cir.const #cir.int<104> : !u32i
    // %1 will be 1 since there are three 1-bits in %0
    %1 = cir.parity %0 : !u32i
    ```
  }];
}

def CIR_BitPopcountOp
    : CIR_BitOpBase<"popcount", CIR_AnyUIntOrVecOfUIntType> {
  let summary = "Get the number of 1-bits in input";
  let description = [{
    Compute the number of 1-bits in the input.

    The input must be an unsigned integer or a vector of unsigned integers.

    Example:

    ```mlir
    // %0 = 0x0110_1000
    %0 = cir.const #cir.int<104> : !u32i
    // %1 will be 3 since there are 3 1-bits in %0
    %1 = cir.popcount %0 : !u32i
    ```
  }];
}

def CIR_BitReverseOp
    : CIR_BitOpBase<"bitreverse", CIR_AnyUIntOrVecOfUIntType> {
  let summary = "Reverse the bit pattern of the operand integer";
  let description = [{
    The `cir.bitreverse` operation reverses the bits of the operand integer. Its
    argument must be of unsigned integer type or a vector of unsigned integers.

    Example:

    ```mlir
    %1 = cir.bitreverse %0: !u32i
    ```
  }];
}

def CIR_ByteSwapOp
    : CIR_BitOpBase<"byte_swap", CIR_IntOfWidths<[16, 32, 64, 128]>> {
  let summary = "Reverse the bytes in the object representation of the operand";
  let description = [{
    The `cir.byte_swap` operation takes an integer as operand, reverse the bytes
    in the object representation of the operand integer, and returns the result.

    The operand integer must be an integer type. Its width must be either
    16, 32, 64, or 128. Byte swap is sign-agnostic, so both signed and unsigned
    integer types are accepted.

    Example:

    ```mlir
    // %0 = 0x12345678
    %0 = cir.const #cir.int<305419896> : !u32i

    // %1 should be 0x78563412
    %1 = cir.byte_swap %0 : !u32i
    ```
  }];
}

//===----------------------------------------------------------------------===//
// RotateOp
//===----------------------------------------------------------------------===//

def CIR_RotateOp : CIR_Op<"rotate", [Pure, SameOperandsAndResultType]> {
  let summary = "Rotate the bits in the operand integer";
  let description = [{
    The `cir.rotate` rotates the bits in `input` by the given amount `amount`.
    The rotate direction is specified by the `left` and `right` keyword.

    `input` must be an unsigned integer and its width must be either 8, 16, 32,
    or 64. The types of `input`, `amount`, and the result must all match.

    Example:

    ```mlir
    %r = cir.rotate left %0, %1 : !u32i
    %r = cir.rotate right %0, %1 : !u32i
    ```
  }];

  let results = (outs CIR_IntType:$result);
  let arguments = (ins CIR_UIntOfWidths<[8, 16, 32, 64]>:$input,
      CIR_IntType:$amount, UnitAttr:$rotateLeft);

  let assemblyFormat = [{
    (`left` $rotateLeft^) : (`right`)?
    $input `,` $amount `:` type($result) attr-dict
  }];

  let extraClassDeclaration = [{
    bool isRotateLeft() { return getRotateLeft(); }
    bool isRotateRight() { return !getRotateLeft(); }
  }];

  let hasFolder = 1;
}

//===----------------------------------------------------------------------===//
// FPClass Test Flags
//===----------------------------------------------------------------------===//

// Basic flags (individual bit positions)
def CIR_FPC_None            : I32BitEnumCaseNone<"none">;
def CIR_FPC_SignalingNaN     : I32BitEnumCaseBit<"fcSNan", 0>;
def CIR_FPC_QuietNaN         : I32BitEnumCaseBit<"fcQNan", 1>;
def CIR_FPC_NegativeInfinity : I32BitEnumCaseBit<"fcNegInf", 2>;
def CIR_FPC_NegativeNormal   : I32BitEnumCaseBit<"fcNegNormal", 3>;
def CIR_FPC_NegativeSubnormal: I32BitEnumCaseBit<"fcNegSubnormal", 4>;
def CIR_FPC_NegativeZero     : I32BitEnumCaseBit<"fcNegZero", 5>;
def CIR_FPC_PositiveZero     : I32BitEnumCaseBit<"fcPosZero", 6>;
def CIR_FPC_PositiveSubnormal: I32BitEnumCaseBit<"fcPosSubnormal", 7>;
def CIR_FPC_PositiveNormal   : I32BitEnumCaseBit<"fcPosNormal", 8>;
def CIR_FPC_PositiveInfinity : I32BitEnumCaseBit<"fcPosInf", 9>;

// Composite flags (groups of basic flags)
def CIR_FPC_Nan : BitEnumCaseGroup<"fcNan",
    [CIR_FPC_SignalingNaN, CIR_FPC_QuietNaN]>;
def CIR_FPC_Infinity : BitEnumCaseGroup<"fcInf",
    [CIR_FPC_NegativeInfinity, CIR_FPC_PositiveInfinity]>;
def CIR_FPC_Normal : BitEnumCaseGroup<"fcNormal",
    [CIR_FPC_NegativeNormal, CIR_FPC_PositiveNormal]>;
def CIR_FPC_Subnormal : BitEnumCaseGroup<"fcSubnormal",
    [CIR_FPC_NegativeSubnormal, CIR_FPC_PositiveSubnormal]>;
def CIR_FPC_Zero : BitEnumCaseGroup<"fcZero",
    [CIR_FPC_NegativeZero, CIR_FPC_PositiveZero]>;
def CIR_FPC_PosFinite : BitEnumCaseGroup<"fcPosFinite",
    [CIR_FPC_PositiveZero, CIR_FPC_PositiveSubnormal,
     CIR_FPC_PositiveNormal]>;
def CIR_FPC_NegFinite : BitEnumCaseGroup<"fcNegFinite",
    [CIR_FPC_NegativeNormal, CIR_FPC_NegativeSubnormal,
     CIR_FPC_NegativeZero]>;
def CIR_FPC_Finite : BitEnumCaseGroup<"fcFinite",
    [CIR_FPC_NegativeNormal, CIR_FPC_NegativeSubnormal,
     CIR_FPC_NegativeZero, CIR_FPC_PositiveZero,
     CIR_FPC_PositiveSubnormal, CIR_FPC_PositiveNormal]>;
def CIR_FPC_Positive : BitEnumCaseGroup<"fcPositive",
    [CIR_FPC_PositiveZero, CIR_FPC_PositiveSubnormal,
     CIR_FPC_PositiveNormal, CIR_FPC_PositiveInfinity]>;
def CIR_FPC_Negative : BitEnumCaseGroup<"fcNegative",
    [CIR_FPC_NegativeInfinity, CIR_FPC_NegativeNormal,
     CIR_FPC_NegativeSubnormal, CIR_FPC_NegativeZero]>;
def CIR_FPC_All : BitEnumCaseGroup<"fcAllFlags",
    [CIR_FPC_SignalingNaN, CIR_FPC_QuietNaN,
     CIR_FPC_NegativeInfinity, CIR_FPC_NegativeNormal,
     CIR_FPC_NegativeSubnormal, CIR_FPC_NegativeZero,
     CIR_FPC_PositiveZero, CIR_FPC_PositiveSubnormal,
     CIR_FPC_PositiveNormal, CIR_FPC_PositiveInfinity]>;

def FPClassTestEnum
    : CIR_I32BitEnum<"FPClassTest", "floating-point class test flags",
        [CIR_FPC_None,
         CIR_FPC_SignalingNaN, CIR_FPC_QuietNaN,
         CIR_FPC_NegativeInfinity, CIR_FPC_NegativeNormal,
         CIR_FPC_NegativeSubnormal, CIR_FPC_NegativeZero,
         CIR_FPC_PositiveZero, CIR_FPC_PositiveSubnormal,
         CIR_FPC_PositiveNormal, CIR_FPC_PositiveInfinity,
         CIR_FPC_Nan, CIR_FPC_Infinity,
         CIR_FPC_Normal, CIR_FPC_Subnormal, CIR_FPC_Zero,
         CIR_FPC_PosFinite, CIR_FPC_NegFinite,
         CIR_FPC_Finite, CIR_FPC_Positive, CIR_FPC_Negative,
         CIR_FPC_All]> {
  let printBitEnumPrimaryGroups = 1;
}

def CIR_IsFPClassOp : CIR_Op<"is_fp_class"> {
  let summary =
      "Corresponding to the `__builtin_fpclassify` builtin function in clang";

  let description = [{
    The `cir.is_fp_class` operation takes a floating-point value as its first
    argument and a bitfield of flags as its second argument. The operation
    returns a boolean value indicating whether the floating-point value
    satisfies the given flags.

    The flags must be a compile time constant and the values are:

    | Bit # | floating-point class |
    | ----- | -------------------- |
    |  0    | Signaling NaN        |
    |  1    | Quiet NaN            |
    |  2    | Negative infinity    |
    |  3    | Negative normal      |
    |  4    | Negative subnormal   |
    |  5    | Negative zero        |
    |  6    | Positive zero        |
    |  7    | Positive subnormal   |
    |  8    | Positive normal      |
    |  9    | Positive infinity    |
  }];

  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$src,
                       I32Attr:$flags);
  let results = (outs CIR_ScalarOrVectorOf<CIR_AnyBoolType>:$result);
  let assemblyFormat = [{
    $src `,` $flags `:` functional-type($src, $result) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// SignBitOp
//===----------------------------------------------------------------------===//

def CIR_SignBitOp : CIR_Op<"signbit", [Pure]> {
  let summary = "Checks the sign of a floating-point number";
  let description = [{
    The `cir.signbit` operation returns whether the sign bit (i.e. the highest
    bit) of the floating-point operand is set.

    Example:

    ```mlir
    %is_neg = cir.signbit %x : !cir.float -> !cir.bool
    ```
  }];
  let arguments = (ins CIR_AnyFloatType:$input);
  let results = (outs CIR_BoolType:$result);
  let assemblyFormat = [{
    $input attr-dict `:` type($input) `->` qualified(type($result))
  }];
}

//===----------------------------------------------------------------------===//
// Assume Operations
//===----------------------------------------------------------------------===//

def CIR_AssumeOp : CIR_Op<"assume"> {
  let summary = "Tell the optimizer that a boolean value is true";
  let description = [{
    The `cir.assume` operation takes a single boolean prediate as its only
    argument and does not have any results. The operation tells the optimizer
    that the predicate is always true.

    This operation corresponds to the `__assume` and the `__builtin_assume`
    builtin functions.
  }];

  let arguments = (ins CIR_BoolType:$predicate);

  let assemblyFormat = [{
    $predicate `:` type($predicate) attr-dict
  }];
}

def CIR_AssumeAlignedOp
    : CIR_Op<"assume_aligned", [AllTypesMatch<["pointer", "result"]>,
                                AttrSizedOperandSegments]> {
  let summary = "Tell the optimizer that a pointer is aligned";
  let description = [{
    The `cir.assume_aligned` operation takes a pointer and an alignment value.
    The alignment can be specified as either a constant attribute (`alignment`)
    or a dynamic SSA value (`alignment_value`). Exactly one must be provided.

    The `offset` argument is optional. If given, it represents misalignment
    offset. When it's present, this operation tells the optimizer that the
    pointer is always misaligned to the alignment by `offset` bytes, a.k.a. the
    pointer yielded by `(char *)pointer - offset` is aligned to the specified
    alignment. Note that the `offset` argument is an SSA value rather than an
    attribute, which means that you could pass a dynamically determined value
    as the misalignment offset.

    The result of this operation has the same value as the `pointer` argument,
    but it additionally carries any alignment information indicated by this
    operation.

    This operation corresponds to the `__builtin_assume_aligned` builtin
    function and `__attribute__((alloc_align(N)))`.

    Example:

    ```mlir
    // Constant alignment:
    %1 = cir.assume_aligned %0 alignment 16 : !cir.ptr<!s32i>

    // Dynamic alignment (from alloc_align):
    %2 = cir.assume_aligned %0 [align_value %align : !u64i] : !cir.ptr<!s32i>

    // With a misalignment offset:
    %3 = cir.const #cir.int<4> : !u64i
    %4 = cir.assume_aligned %0 alignment 16 [offset %3 : !u64i] : !cir.ptr<!s32i>
    ```
  }];

  let arguments = (ins CIR_PointerType:$pointer,
      OptionalAttr<I64Attr>:$alignment,
      Optional<CIR_IntType>:$alignment_value,
      Optional<CIR_IntType>:$offset);
  let results = (outs CIR_PointerType:$result);

  let hasCustomAssemblyFormat = 1;
  let hasVerifier = 1;
}

def CIR_AssumeSepStorageOp
    : CIR_Op<"assume_separate_storage", [SameTypeOperands]> {
  let summary =
      "Tell the optimizer that two pointers point to different allocations";
  let description = [{
    The `cir.assume_separate_storage` operation takes two pointers as arguments,
    and the operation tells the optimizer that these two pointers point to
    different allocations.

    This operation corresponds to the `__builtin_assume_separate_storage`
    builtin function.
  }];

  let arguments = (ins CIR_VoidPtrType:$ptr1, CIR_VoidPtrType:$ptr2);

  let assemblyFormat = [{
    $ptr1 `,` $ptr2 `:` qualified(type($ptr1)) attr-dict
  }];
}

def CIR_AssumeDereferenceableOp
    : CIR_Op<"assume_dereferenceable"> {
  let summary = "Tell the optimizer that a pointer is dereferenceable";
  let description = [{
    The `cir.assume_dereferenceable` operation tells the optimizer that the given
    pointer is dereferenceable for at least `size` bytes. This lowers to
    `@llvm.assume` with a `"dereferenceable"` operand bundle.

    This operation corresponds to the `__builtin_assume_dereferenceable`
    builtin function.
  }];

  let arguments = (ins CIR_AnyType:$pointer, CIR_IntType:$size);

  let assemblyFormat = [{
    $pointer `,` $size `:` qualified(type($pointer)) `,` qualified(type($size))
    attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// Annotation Operations
//===----------------------------------------------------------------------===//

def CIR_BuiltinAnnotationOp
    : CIR_Op<"builtin_annotation",
              [Pure, AllTypesMatch<["value", "result"]>]> {
  let summary = "Annotate a value with a string annotation";
  let description = [{
    The `cir.builtin_annotation` operation annotates an integer value with a
    string annotation. It is an identity function at runtime — the result is
    always equal to the input value. The annotation string is preserved as
    metadata for downstream tools.

    This operation corresponds to the `__builtin_annotation()` builtin
    function. It is lowered to `@llvm.annotation.iN()` intrinsic calls.

    Example:
    ```mlir
    %1 = cir.builtin_annotation %0, "annotation_a" : !s32i
    ```
  }];

  let arguments = (ins CIR_AnyFundamentalIntType:$value,
                       StrAttr:$annotation);

  let results = (outs CIR_AnyFundamentalIntType:$result);

  let assemblyFormat = [{
    $value `,` $annotation `:` type($value) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// Branch Probability Operations
//===----------------------------------------------------------------------===//

def CIR_ExpectOp
    : CIR_Op<"expect", [Pure, AllTypesMatch<["result", "val", "expected"]>]> {
  let summary = "Tell the optimizer that two values are likely to be equal.";
  let description = [{
    The `cir.expect` operation may take 2 or 3 arguments.

    When the argument `prob` is missing, this operation effectively models the
    `__builtin_expect` builtin function. It tells the optimizer that `val` and
    `expected` are likely to be equal.

    When the argument `prob` is present, this operation effectively models the
    `__builtin_expect_with_probability` builtin function. It tells the
    optimizer that `val` and `expected` are equal to each other with a certain
    probability.

    `val` and `expected` must be integers and their types must match.

    The result of this operation is always equal to `val`.
  }];

  let arguments = (ins AnyTypeOf<[CIR_AnyFundamentalIntType, CIR_BoolType]>:$val,
      AnyTypeOf<[CIR_AnyFundamentalIntType, CIR_BoolType]>:$expected,
      OptionalAttr<F64Attr>:$prob);

  let results = (outs AnyTypeOf<[CIR_AnyFundamentalIntType, CIR_BoolType]>:$result);

  let assemblyFormat = [{
    `(` $val`,` $expected (`,` $prob^)? `)` `:` type($val) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// PrefetchOp
//===----------------------------------------------------------------------===//

def CIR_PrefetchOp : CIR_Op<"prefetch"> {
  let summary = "Prefetch operation";
  let description = [{
    The `cir.prefetch` operation is a hint to the code generator to insert a
    prefetch instruction if supported; otherwise, it is a noop. Prefetches
    have no effect on the behavior of the program but can change its
    performance characteristics.

    ```mlir
    cir.prefetch(%0 : !cir.ptr<!void>) locality(1) write
    ```

    $locality is a temporal locality specifier ranging from (0) - no locality,
    to (3) - extremely local, keep in cache. If $locality is not present, the
    default value is 3.
    
    $isWrite specifies whether the prefetch is for a 'read' or 'write'. If
    $isWrite is not specified, it means that prefetch is prepared for 'read'.
  }];

  let arguments = (ins CIR_VoidPtrType:$addr,
      DefaultValuedAttr<ConfinedAttr<I32Attr, [IntMinValue<0>, IntMaxValue<3>]>,
                        "3">:$locality,
      UnitAttr:$isWrite);

  let assemblyFormat = [{
        (`write` $isWrite^) : (`read`)?
        `locality` `(` $locality `)`
        $addr `:` qualified(type($addr))
        attr-dict
    }];
}

//===----------------------------------------------------------------------===//
// ObjSizeOp
//===----------------------------------------------------------------------===//

def CIR_ObjSizeOp : CIR_Op<"objsize", [Pure]> {
  let summary = "Implements the llvm.objsize builtin";
  let description = [{
    The `cir.objsize` operation is designed to provide information to the
    optimizer to determine whether a) an operation (like memcpy) will
    overflow a buffer that corresponds to an object, or b) that a runtime
    check for overflow isn’t necessary. An object in this context means an
    allocation of a specific class, structure, array, or other object.

    When the `min` attribute is present, the operation returns the minimum
    guaranteed accessible size. When absent (max mode), it returns the maximum
    possible object size. Corresponds to `llvm.objectsize`'s `min` argument.

    The `dynamic` attribute determines if the value should be evaluated at
    runtime. Corresponds to `llvm.objectsize`'s `dynamic` argument.

    The `nullunknown` attribute controls how null pointers are handled. When
    present, null pointers are treated as having unknown size. When absent,
    null pointers are treated as having 0 size (in min mode) or -1 size
    (in max mode). Corresponds to `llvm.objectsize`'s `nullunknown` argument.

    Example:

    ```mlir
    %size = cir.objsize min %ptr : !cir.ptr<i32> -> i64
    %dsize = cir.objsize max dynamic %ptr : !cir.ptr<i32> -> i64
    %nsize = cir.objsize min nullunknown %ptr : !cir.ptr<i32> -> i64
    ```
  }];

  let arguments = (ins CIR_PointerType:$ptr, UnitAttr:$min,
      UnitAttr:$nullunknown, UnitAttr:$dynamic);

  let results = (outs CIR_AnyFundamentalIntType:$result);

  let assemblyFormat = [{
      (`min` $min^) : (`max`)?
      (`nullunknown` $nullunknown^)?
      (`dynamic` $dynamic^)?
      $ptr `:` qualified(type($ptr)) `->` qualified(type($result)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// PtrAnnotationOp
//===----------------------------------------------------------------------===//

def CIR_PtrAnnotationOp : CIR_Op<"ptr_annotation", [Pure,
    AllTypesMatch<["addr", "result"]>]> {
  let summary = "Annotate a pointer with metadata";
  let description = [{
    The `cir.ptr_annotation` operation annotates a pointer value with a string
    annotation, matching the semantics of `__attribute__((annotate("...")))` on
    struct fields. Unlike variable annotations (which use `llvm.var.annotation`
    and return void), pointer annotations return the annotated pointer and must
    be used in place of the original.

    This operation is emitted for each field access on a struct field that has
    `__attribute__((annotate(...)))`. It lowers to `llvm.ptr.annotation.p0.p0`.

    The source file and line number for the annotation are derived from the
    operation's MLIR location.

    Example:

    ```mlir
    %1 = cir.ptr_annotation(%0, [#cir.annotation<name = "v_ann", args = []>])
        : !cir.ptr<!s32i>
    ```
  }];

  let arguments = (ins CIR_PointerType:$addr, ArrayAttr:$annotations);

  let results = (outs CIR_PointerType:$result);

  let assemblyFormat = [{
    `(` $addr `,` $annotations `)` `:` qualified(type($addr)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// PtrDiffOp
//===----------------------------------------------------------------------===//

def CIR_PtrDiffOp : CIR_Op<"ptr_diff", [Pure, SameTypeOperands]> {
  let summary = "Pointer subtraction arithmetic";
  let description = [{
    The cir.ptr_diff operation computes the difference between two pointers that
    have the same element type.

    The result reflects the ABI-defined size of the pointed-to type. For example,
    subtracting two !cir.ptr<!u64i> values may yield 1, representing an 8-byte
    difference. In contrast, for pointers to void or function types, a result of
    8 corresponds to an 8-byte difference.

    For pointers to types whose size are not aligned with the target data
    layout, the size is generally rounded to the next power of 2 bits. For
    example, subtracting two !cir.ptr<!s24i> values for the _BitInt(24) type may
    yield 1, representing a 4-byte difference (as opposed to a 3-byte
    difference).

    Example:

    ```mlir
    %7 = cir.ptr_diff %0, %1 : !cir.ptr<!u64i> -> !u64i
    ```
  }];

  let arguments = (ins CIR_PointerType:$lhs, CIR_PointerType:$rhs);
  let results = (outs CIR_AnyFundamentalIntType:$result);

  let assemblyFormat = [{
    $lhs `,` $rhs  `:` qualified(type($lhs)) `->` qualified(type($result)) 
    attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// Floating Point Ops
//===----------------------------------------------------------------------===//

class CIR_UnaryFPToFPBuiltinOp<string mnemonic, string llvmOpName>
    : CIR_Op<mnemonic, [Pure, SameOperandsAndResultType]> {
  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$src,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat = "$src ($fastMathFlags^)? `:` type($src) attr-dict";

  let llvmOp = llvmOpName;
}

class CIR_BinaryFPToFPBuiltinOp<string mnemonic, string llvmOpName>
    : CIR_Op<mnemonic, [Pure, SameOperandsAndResultType]> {
  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$lhs,
      CIR_AnyFloatOrVecOfFloatType:$rhs,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat = "$lhs `,` $rhs ($fastMathFlags^)? `:` type($lhs) attr-dict";

  let llvmOp = llvmOpName;
}

def CIR_SqrtOp : CIR_UnaryFPToFPBuiltinOp<"sqrt", "SqrtOp"> {
  let summary = "Floating-point square root operation";

  let description = [{
    Computes the square root of a floating-point value or vector.

    The input must be either:
      • a floating-point scalar type, or
      • a vector whose element type is floating-point.

    The result type must match the input type exactly.

    Examples:
      // scalar
      %r = cir.sqrt %x : !cir.fp64

      // vector
      %v = cir.sqrt %vec : !cir.vector<!cir.fp32 x 4>
  }];
}

def CIR_ACosOp : CIR_UnaryFPToFPBuiltinOp<"acos", "ACosOp"> {
  let summary = "Computes the arcus cosine of the specified value";
  let description = [{
    `cir.acos`computes the arcus cosine of a given value and
    returns a result of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.
  }];
}

def CIR_ASinOp : CIR_UnaryFPToFPBuiltinOp<"asin", "ASinOp"> {
  let summary = "Computes the arcus sine of the specified value";
  let description = [{
    `cir.asin`computes the arcus sine of a given value and
    returns a result of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.
  }];
}

def CIR_ATanOp : CIR_UnaryFPToFPBuiltinOp<"atan", "ATanOp"> {
  let summary = "Computes the floating-point arcus tangent value";
  let description = [{
    `cir.atan` computes the arcus tangent of a floating-point operand
    and returns a result of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.
  }];
}

def CIR_CeilOp : CIR_UnaryFPToFPBuiltinOp<"ceil", "FCeilOp"> {
  let summary = "Computes the ceiling of the specified value";
  let description = [{
    `cir.ceil` computes the ceiling of a given value and returns a result
    of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.
  }];
}

def CIR_CosOp : CIR_UnaryFPToFPBuiltinOp<"cos", "CosOp"> {
  let summary = "Computes the floating-point cosine value";
  let description = [{
    `cir.cos` computes the cosine of a floating-point operand and returns
    a result of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.
  }];
}

def CIR_ExpOp : CIR_UnaryFPToFPBuiltinOp<"exp", "ExpOp"> {
  let summary = "Computes the floating-point base-e exponential value";
  let description = [{
    `cir.exp` computes the exponential of a floating-point operand and returns
    a result of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.
  }];
}

def CIR_Exp2Op : CIR_UnaryFPToFPBuiltinOp<"exp2", "Exp2Op"> {
  let summary = "Computes the floating-point base-2 exponential value";
  let description = [{
    `cir.exp2` computes the base-2 exponential of a floating-point operand and
     returns a result of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.
  }];
}

def CIR_FAbsOp : CIR_UnaryFPToFPBuiltinOp<"fabs", "FAbsOp"> {
  let summary = "Computes the floating-point absolute value";
  let description = [{
    `cir.fabs` computes the absolute value of a floating-point operand
    and returns a result of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.
  }];
}

def CIR_AbsOp : CIR_Op<"abs", [Pure, SameOperandsAndResultType]> {
  let summary = "Computes the integer absolute value (abs, labs, llabs)";
  let description = [{
    `cir.abs` computes the absolute value of a signed integer operand
    and returns a result of the same type.

    The `poison` attribute indicates whether the result is a poison value
    if the input is INT_MIN (since |INT_MIN| cannot be represented).

    Example:

    ```mlir
      %0 = cir.const #cir.int<-42> : !s32i
      %1 = cir.abs %0 poison : !s32i
      %2 = cir.abs %3 : !cir.vector<4 x !s32i>
    ```
  }];

  let arguments = (ins CIR_AnySIntOrVecOfSIntType:$src, UnitAttr:$poison);

  let results = (outs CIR_AnySIntOrVecOfSIntType:$result);

  let assemblyFormat = "$src (`poison` $poison^)? `:` type($src) attr-dict";
}

//===----------------------------------------------------------------------===//
// FreezeOp
//===----------------------------------------------------------------------===//

def CIR_FreezeOp : CIR_Op<"freeze", [Pure, SameOperandsAndResultType]> {
  let summary = "Stabilize a potentially undef or poison value";
  let description = [{
    `cir.freeze` converts a potentially undef or poison value to an arbitrary
    but fixed value of the same type. This prevents undefined behavior from
    propagating through operations that consume the value.

    Used for parameters marked with `__attribute__((maybe_undef))`, where
    the argument may contain undef bits (e.g., from padding in ABI-coerced
    aggregate types).

    Example:

    ```mlir
      %1 = cir.freeze %0 : !s32i
    ```
  }];

  let arguments = (ins CIR_AnyType:$val);
  let results = (outs CIR_AnyType:$result);

  let assemblyFormat = "$val `:` type($val) attr-dict";
}

def CIR_FloorOp : CIR_UnaryFPToFPBuiltinOp<"floor", "FloorOp"> {
  let summary = "Computes the floating-point floor value";
  let description = [{
    `cir.floor` computes the floor of a floating-point operand and returns
    a result of the same type.

    Floating-point exceptions are ignored, and it does not set `errno`.

    Example:

    ```mlir
    // $x : !cir.double
    %y = cir.floor %x : !cir.double
    ```
  }];
}

def CIR_RoundOp : CIR_UnaryFPToFPBuiltinOp<"round", "RoundOp"> {
  let summary = "Computes the nearest integer, rounding away from zero";
  let description = [{
    `cir.round` computes the nearest integer to a floating-point operand,
    rounding halfway cases away from zero.

    Floating-point exceptions are ignored, and it does not set `errno`.

    Example:

    ```mlir
    // $x : !cir.float
    %y = cir.round %x : !cir.float

    // vector
    %v = cir.round %vec : !cir.vector<2 x !cir.float>
    ```
  }];
}

def CIR_RoundEvenOp : CIR_UnaryFPToFPBuiltinOp<"roundeven", "RoundEvenOp"> {
  let summary = "Computes the nearest integer, rounding ties to even";
  let description = [{
    `cir.roundeven` computes the nearest integer to a floating-point operand,
    rounding halfway cases to the nearest even integer (banker's rounding).

    Floating-point exceptions are ignored, and it does not set `errno`.

    Example:

    ```mlir
    // $x : !cir.float
    %y = cir.roundeven %x : !cir.float
    ```
  }];
}

def CIR_TruncOp : CIR_UnaryFPToFPBuiltinOp<"trunc", "FTruncOp"> {
  let summary = "Computes the nearest integer not larger in magnitude";
  let description = [{
    `cir.trunc` truncates a floating-point operand to the nearest integer
    towards zero (the integer part). This corresponds to the C library's
    `trunc()` function and the LLVM `llvm.trunc` intrinsic.

    Floating-point exceptions are ignored, and it does not set `errno`.

    Example:

    ```mlir
    // $x : !cir.float
    %y = cir.trunc %x : !cir.float

    // vector
    %v = cir.trunc %vec : !cir.vector<4 x !cir.float>
    ```
  }];
}

def CIR_FMaximumOp : CIR_BinaryFPToFPBuiltinOp<"fmaximum", "MaximumOp"> {
  let summary =
      "Returns the IEEE 754-2019 maximum of two floating-point values";
  let description = [{
    `cir.fmaximum` computes the maximum of two floating-point operands
    according to IEEE 754-2019 semantics: if either operand is NaN, returns NaN.
    If one operand is +0.0 and the other is -0.0, returns +0.0.

    Corresponds to the LLVM `llvm.maximum` intrinsic.

    Example:

    ```mlir
    %max = cir.fmaximum %x, %y : !cir.float

    // vector
    %v = cir.fmaximum %a, %b : !cir.vector<4 x !cir.float>
    ```
  }];
}

def CIR_FMinimumOp : CIR_BinaryFPToFPBuiltinOp<"fminimum", "MinimumOp"> {
  let summary =
      "Returns the IEEE 754-2019 minimum of two floating-point values";
  let description = [{
    `cir.fminimum` computes the minimum of two floating-point operands
    according to IEEE 754-2019 semantics: if either operand is NaN, returns NaN.
    If one operand is +0.0 and the other is -0.0, returns -0.0.

    Corresponds to the LLVM `llvm.minimum` intrinsic.

    Example:

    ```mlir
    %min = cir.fminimum %x, %y : !cir.float

    // vector
    %v = cir.fminimum %a, %b : !cir.vector<4 x !cir.float>
    ```
  }];
}

def CIR_CoshOp : CIR_UnaryFPToFPBuiltinOp<"cosh", "CoshOp">;
def CIR_Exp10Op : CIR_UnaryFPToFPBuiltinOp<"exp10", "Exp10Op">;
def CIR_LogOp : CIR_UnaryFPToFPBuiltinOp<"log", "LogOp">;
def CIR_Log10Op : CIR_UnaryFPToFPBuiltinOp<"log10", "Log10Op">;
def CIR_Log2Op : CIR_UnaryFPToFPBuiltinOp<"log2", "Log2Op">;
def CIR_NearbyintOp : CIR_UnaryFPToFPBuiltinOp<"nearbyint", "NearbyintOp">;
def CIR_RintOp : CIR_UnaryFPToFPBuiltinOp<"rint", "RintOp">;
def CIR_SinOp : CIR_UnaryFPToFPBuiltinOp<"sin", "SinOp">;
def CIR_SinhOp : CIR_UnaryFPToFPBuiltinOp<"sinh", "SinhOp">;
def CIR_TanOp : CIR_UnaryFPToFPBuiltinOp<"tan", "TanOp">;
def CIR_TanhOp : CIR_UnaryFPToFPBuiltinOp<"tanh", "TanhOp">;

class CIR_UnaryFPToIntBuiltinOp<string mnemonic, string llvmOpName>
    : CIR_Op<mnemonic, [Pure]> {
  let arguments = (ins CIR_AnyFloatType:$src);
  let results = (outs CIR_IntType:$result);
  let assemblyFormat = "$src `:` type($src) `->` type($result) attr-dict";
  let llvmOp = llvmOpName;
}

def CIR_LroundOp : CIR_UnaryFPToIntBuiltinOp<"lround", "LroundOp">;
def CIR_LlroundOp : CIR_UnaryFPToIntBuiltinOp<"llround", "LlroundOp">;
def CIR_LrintOp : CIR_UnaryFPToIntBuiltinOp<"lrint", "LrintOp">;
def CIR_LlrintOp : CIR_UnaryFPToIntBuiltinOp<"llrint", "LlrintOp">;

def CIR_ATan2Op : CIR_BinaryFPToFPBuiltinOp<"atan2", "ATan2Op">;
def CIR_CopysignOp : CIR_BinaryFPToFPBuiltinOp<"copysign", "CopySignOp">;
def CIR_FMaxNumOp : CIR_BinaryFPToFPBuiltinOp<"fmaxnum", "MaxNumOp">;
def CIR_FMinNumOp : CIR_BinaryFPToFPBuiltinOp<"fminnum", "MinNumOp">;
def CIR_FModOp : CIR_BinaryFPToFPBuiltinOp<"fmod", "FRemOp">;
def CIR_PowOp : CIR_BinaryFPToFPBuiltinOp<"pow", "PowOp">;

def CIR_FMAOp : CIR_Op<"fma", [Pure, SameOperandsAndResultType]> {
  let summary = "Fused multiply-add operation";
  let description = [{
    Computes `(a * b) + c` as a single fused operation, avoiding intermediate
    rounding. Supports floating-point scalars and vectors.
  }];

  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$a,
      CIR_AnyFloatOrVecOfFloatType:$b,
      CIR_AnyFloatOrVecOfFloatType:$c,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat =
      "$a `,` $b `,` $c ($fastMathFlags^)? `:` type($a) attr-dict";

  let llvmOp = "FMAOp";
}

def CIR_FMulAddOp : CIR_Op<"fmuladd", [Pure, SameOperandsAndResultType]> {
  let summary = "Fused multiply-add that may or may not fuse";
  let description = [{
    Computes `(a * b) + c`, permitting but not requiring the backend to fuse
    into a single FMA instruction. This corresponds to the `@llvm.fmuladd`
    intrinsic and is emitted for `-ffp-contract=on`.

    Unlike `cir.fma` (which always fuses with single rounding), `cir.fmuladd`
    lets the backend decide whether to fuse based on target capabilities.
  }];

  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$a,
      CIR_AnyFloatOrVecOfFloatType:$b,
      CIR_AnyFloatOrVecOfFloatType:$c,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat =
      "$a `,` $b `,` $c ($fastMathFlags^)? `:` type($a) attr-dict";

  let llvmOp = "FMulAddOp";
}

//===----------------------------------------------------------------------===//
// Integer Min/Max Operations
//===----------------------------------------------------------------------===//

class CIR_BinaryIntBuiltinOp<string mnemonic, string llvmOpName>
    : CIR_Op<mnemonic, [Pure, SameOperandsAndResultType]> {
  let arguments = (ins CIR_AnyIntOrVecOfIntType:$lhs,
      CIR_AnyIntOrVecOfIntType:$rhs);
  let results = (outs CIR_AnyIntOrVecOfIntType:$result);

  let assemblyFormat = "$lhs `,` $rhs `:` type($lhs) attr-dict";

  let llvmOp = llvmOpName;
}

def CIR_SMaxOp : CIR_BinaryIntBuiltinOp<"smax", "SMaxOp">;
def CIR_SMinOp : CIR_BinaryIntBuiltinOp<"smin", "SMinOp">;
def CIR_UMaxOp : CIR_BinaryIntBuiltinOp<"umax", "UMaxOp">;
def CIR_UMinOp : CIR_BinaryIntBuiltinOp<"umin", "UMinOp">;

//===----------------------------------------------------------------------===//
// Integer Saturating Arithmetic Operations
//===----------------------------------------------------------------------===//

def CIR_SAddSatOp : CIR_BinaryIntBuiltinOp<"sadd.sat", "SAddSat">;
def CIR_UAddSatOp : CIR_BinaryIntBuiltinOp<"uadd.sat", "UAddSat">;
def CIR_SSubSatOp : CIR_BinaryIntBuiltinOp<"ssub.sat", "SSubSat">;
def CIR_USubSatOp : CIR_BinaryIntBuiltinOp<"usub.sat", "USubSat">;

//===----------------------------------------------------------------------===//
// Funnel Shift Operations
//===----------------------------------------------------------------------===//

class CIR_TernaryIntBuiltinOp<string mnemonic, string llvmOpName>
    : CIR_Op<mnemonic, [Pure, SameOperandsAndResultType]> {
  let arguments = (ins CIR_AnyIntOrVecOfIntType:$a,
      CIR_AnyIntOrVecOfIntType:$b,
      CIR_AnyIntOrVecOfIntType:$c);
  let results = (outs CIR_AnyIntOrVecOfIntType:$result);

  let assemblyFormat = "$a `,` $b `,` $c `:` type($a) attr-dict";

  let llvmOp = llvmOpName;
}

def CIR_FshlOp : CIR_TernaryIntBuiltinOp<"fshl", "FshlOp">;
def CIR_FshrOp : CIR_TernaryIntBuiltinOp<"fshr", "FshrOp">;

//===----------------------------------------------------------------------===//
// FP operations without auto-generated LLVM lowering
//===----------------------------------------------------------------------===//

def CIR_CanonicalizeOp : CIR_Op<"canonicalize", [Pure,
    SameOperandsAndResultType]> {
  let summary = "Canonicalize floating-point value (IEEE 754)";
  let description = [{
    Returns the platform-specific canonical encoding of a floating-point number.
    Maps to the `llvm.canonicalize` intrinsic.
  }];

  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$src,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat = "$src ($fastMathFlags^)? `:` type($src) attr-dict";
}

def CIR_MaximumNumOp : CIR_Op<"maximumnum", [Pure,
    SameOperandsAndResultType]> {
  let summary = "IEEE 754-2019 maximumNumber operation";
  let description = [{
    Returns the greater of two floating-point values, following IEEE 754-2019
    maximumNumber semantics. Maps to the `llvm.maximumnum` intrinsic.
  }];

  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$lhs,
      CIR_AnyFloatOrVecOfFloatType:$rhs,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat = "$lhs `,` $rhs ($fastMathFlags^)? `:` type($lhs) attr-dict";
}

def CIR_MinimumNumOp : CIR_Op<"minimumnum", [Pure,
    SameOperandsAndResultType]> {
  let summary = "IEEE 754-2019 minimumNumber operation";
  let description = [{
    Returns the lesser of two floating-point values, following IEEE 754-2019
    minimumNumber semantics. Maps to the `llvm.minimumnum` intrinsic.
  }];

  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$lhs,
      CIR_AnyFloatOrVecOfFloatType:$rhs,
      CIR_FastMathFlagsProp:$fastMathFlags);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat = "$lhs `,` $rhs ($fastMathFlags^)? `:` type($lhs) attr-dict";
}

//===----------------------------------------------------------------------===//
// Mixed-type FP/Int Operations (powi, ldexp)
//===----------------------------------------------------------------------===//

def CIR_PowiOp : CIR_Op<"powi", [Pure]> {
  let summary = "Raise floating-point value to integer power";
  let description = [{
    Computes `val ^ power` where `val` is floating-point and `power` is integer.
  }];

  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$val,
      CIR_AnyIntType:$power);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat =
      "$val `,` $power `:` `(` type($val) `,` type($power) `)` `->` type($result) attr-dict";

  let llvmOp = "PowIOp";
}

def CIR_LdexpOp : CIR_Op<"ldexp", [Pure]> {
  let summary = "Multiply floating-point value by power of 2";
  let description = [{
    Computes `val * 2^exp` where `val` is floating-point and `exp` is integer.
  }];

  let arguments = (ins CIR_AnyFloatOrVecOfFloatType:$val,
      CIR_AnyIntOrVecOfIntType:$exp);
  let results = (outs CIR_AnyFloatOrVecOfFloatType:$result);

  let assemblyFormat =
      "$val `,` $exp `:` `(` type($val) `,` type($exp) `)` `->` type($result) attr-dict";

  let llvmOp = "LoadExpOp";
}

//===----------------------------------------------------------------------===//
// Vector Reduction Operations
//===----------------------------------------------------------------------===//

class CIR_VecReduceIntOp<string mnemonic, string llvmOpName>
    : CIR_Op<mnemonic, [Pure]> {
  let arguments = (ins CIR_VectorOfIntOrBoolType:$vec);
  let results = (outs AnyTypeOf<[CIR_AnyIntType, CIR_AnyBoolType]>:$result);

  let assemblyFormat = "$vec `:` type($vec) `->` type($result) attr-dict";

  let llvmOp = llvmOpName;
}

class CIR_VecReduceFPOp<string mnemonic, string llvmOpName>
    : CIR_Op<mnemonic, [Pure]> {
  let arguments = (ins CIR_VectorOfFloatType:$vec);
  let results = (outs CIR_AnyFloatType:$result);

  let assemblyFormat = "$vec `:` type($vec) `->` type($result) attr-dict";

  let llvmOp = llvmOpName;
}

// Integer reductions
def CIR_VecReduceAddOp : CIR_VecReduceIntOp<"vec.reduce.add",
    "vector_reduce_add">;
def CIR_VecReduceMulOp : CIR_VecReduceIntOp<"vec.reduce.mul",
    "vector_reduce_mul">;
def CIR_VecReduceAndOp : CIR_VecReduceIntOp<"vec.reduce.and",
    "vector_reduce_and">;
def CIR_VecReduceOrOp : CIR_VecReduceIntOp<"vec.reduce.or",
    "vector_reduce_or">;
def CIR_VecReduceXorOp : CIR_VecReduceIntOp<"vec.reduce.xor",
    "vector_reduce_xor">;
def CIR_VecReduceSMaxOp : CIR_VecReduceIntOp<"vec.reduce.smax",
    "vector_reduce_smax">;
def CIR_VecReduceSMinOp : CIR_VecReduceIntOp<"vec.reduce.smin",
    "vector_reduce_smin">;
def CIR_VecReduceUMaxOp : CIR_VecReduceIntOp<"vec.reduce.umax",
    "vector_reduce_umax">;
def CIR_VecReduceUMinOp : CIR_VecReduceIntOp<"vec.reduce.umin",
    "vector_reduce_umin">;

// Floating-point reductions
def CIR_VecReduceFMaxOp : CIR_VecReduceFPOp<"vec.reduce.fmax",
    "vector_reduce_fmax">;
def CIR_VecReduceFMinOp : CIR_VecReduceFPOp<"vec.reduce.fmin",
    "vector_reduce_fmin">;
def CIR_VecReduceFMaximumOp : CIR_VecReduceFPOp<"vec.reduce.fmaximum",
    "vector_reduce_fmaximum">;
def CIR_VecReduceFMinimumOp : CIR_VecReduceFPOp<"vec.reduce.fminimum",
    "vector_reduce_fminimum">;

//===----------------------------------------------------------------------===//
// Variadic Operations
//===----------------------------------------------------------------------===//

def CIR_VAStartOp : CIR_Op<"va_start"> {
  let summary = "Starts a variable argument list";
  let description = [{
    The cir.va_start operation models the C/C++ va_start macro by
    initializing a variable argument list at the given va_list storage
    location.

    The first operand must be a pointer to the target's `va_list`
    representation. This operation has no results and produces its effect by
    mutating the storage referenced by the pointer operand. The second operand
    is the value of the last named parameter before the `...`, as evaluated
    by the compiler. This operand is not used during lowering but preserves
    source-level information.

    Each `cir.va_start` must be paired with a corresponding `cir.va_end`
    on the same logical `va_list` object along all control-flow paths. After
    `cir.va_end`, the `va_list` must not be accessed unless reinitialized
    with another `cir.va_start`.

    Lowering maps this to the LLVM intrinsic `llvm.va_start`, passing the
    appropriately decayed pointer to the underlying `va_list` storage.

    Example:

    ```mlir
    // %args : !cir.ptr<!cir.array<!rec___va_list_tag x 1>>
    %p = cir.cast array_to_ptrdecay %args
          : !cir.ptr<!cir.array<!rec___va_list_tag x 1>>)
          -> !cir.ptr<!rec___va_list_tag>
    %count = cir.load %0 : !cir.ptr<!s32i>, !s32i
    cir.va_start %p %count : !cir.ptr<!rec___va_list_tag>, !s32i
    ```
  }];
  let arguments = (ins CIR_PointerType:$arg_list, CIR_AnyType:$count);

  let assemblyFormat = [{
    $arg_list $count attr-dict `:` type(operands)
  }];
}

def CIR_VAEndOp : CIR_Op<"va_end"> {
  let summary = "Ends a variable argument list";
  let description = [{
    The `cir.va_end` operation models the C/C++ va_end macro by finalizing
    and cleaning up a variable argument list previously initialized with
    `cir.va_start`.

    The operand must be a pointer to the target's `va_list` representation.
    This operation has no results and produces its effect by mutating the
    storage referenced by the pointer operand.

    `cir.va_end` must only be called after a matching `cir.va_start` on the
    same `va_list` along all control-flow paths. After `cir.va_end`, the
    `va_list` is invalid and must not be accessed unless reinitialized.

    Lowering typically maps this to the LLVM intrinsic `llvm.va_end`,
    passing the appropriately decayed pointer to the underlying `va_list`
    storage.

    Example:
    ```mlir
    // %args : !cir.ptr<!cir.array<!rec___va_list_tag x 1>>
    %p = cir.cast array_to_ptrdecay %args
          : !cir.ptr<!cir.array<!rec___va_list_tag x 1>>
          -> !cir.ptr<!rec___va_list_tag>
    cir.va_end %p : !cir.ptr<!rec___va_list_tag>
    ```
  }];

  let arguments = (ins CIR_PointerType:$arg_list);

  let assemblyFormat = [{
    $arg_list attr-dict `:` type(operands)
  }];
}

def CIR_VACopyOp : CIR_Op<"va_copy"> {
  let summary = "Copied a variable argument list";
  let description = [{
    The `cir.copy` operation models the C/C++ va_copy macro.
    The variable argument list passed as the `$src_list` is copied to an
    unitialized `va_list` in the destination operand. The next argument that
    can be extracted from the copied list is the same as the next argument in
    the source list. The copied list must be destroyed with `va_end`.

    Example:

    ```mlir
    // %args : !cir.ptr<!cir.array<!rec___va_list_tag x 1>>
    %p = cir.cast array_to_ptrdecay %args
          : !cir.ptr<!cir.array<!rec___va_list_tag x 1>>
          -> !cir.ptr<!rec___va_list_tag>
    cir.va_copy %p to %dst
          : (!cir.ptr<!rec___va_list_tag>, !cir.ptr<!rec___va_list_tag>)
    ```
  }];

  let arguments = (ins CIR_PointerType:$dst_list, CIR_PointerType:$src_list);

  let assemblyFormat = [{
    $src_list `to` $dst_list attr-dict `:` type(operands)
  }];
}

def CIR_VAArgOp : CIR_Op<"va_arg"> {
  let summary = "Fetches next variadic element as a given type";
  let description = [{
    The `cir.va_arg` operation models the C/C++ `va_arg` macro by reading the
    next argument from an active variable argument list and producing it as a
    value of a specified result type.

    The operand must be a pointer to the target's `va_list` representation.
    The operation advances the `va_list` state as a side effect and returns
    the fetched value as the result, whose type is chosen by the user of the
    operation.

    A `cir.va_arg` must only be used on a `va_list` that has been initialized
    with `cir.va.start` and not yet finalized by `cir.va.end`. The semantics
    (including alignment and promotion rules) follow the platform ABI; the
    frontend is responsible for providing a `va_list` pointer that matches the
    target representation.

    Example:
    ```mlir
    // %args : !cir.ptr<!cir.array<!rec___va_list_tag x 1>>
    %p = cir.cast array_to_ptrdecay %args
            : !cir.ptr<!cir.array<!rec___va_list_tag x 1>>
            -> !cir.ptr<!rec___va_list_tag>
    cir.va.start %p : !cir.ptr<!rec___va_list_tag>

    // Fetch an `int` from the vararg list.
    %v = cir.va_arg %p : (!cir.ptr<!rec___va_list_tag>) -> !s32i

    cir.va.end %p : !cir.ptr<!rec___va_list_tag>
    ```
  }];

  let arguments = (ins CIR_PointerType:$arg_list,
                       OptionalAttr<I64Attr>:$alignment);
  let results = (outs CIR_AnyType:$result);

  let assemblyFormat = [{
    $arg_list attr-dict `:` functional-type(operands, $result)
  }];
}

//===----------------------------------------------------------------------===//
// ThrowOp
//===----------------------------------------------------------------------===//

def CIR_ThrowOp : CIR_Op<"throw"> {
  let summary = "(Re)Throws an exception";
  let description = [{
    This operation is equivalent to either __cxa_throw or __cxa_rethrow,
    depending on the arguments.

    The absense of arguments for `cir.throw` means it rethrows.

    For the no-rethrow version, it must have at least two operands, the RTTI
    information, a pointer to the exception object (likely allocated via
    `cir.alloc_exception`) and finally an optional dtor, which might run as
    part of this operation.

    Example:

    ```mlir
    // re-throw;
    cir.throw

    // if (b == 0)
    //   throw "Division by zero condition!";

    // Type info for char const*
    cir.global "private" constant external @_ZTIPKc : !cir.ptr<!u8i>
    cir.if %cond {
      %exception_addr = cir.alloc_exception 8 -> !cir.ptr<!void>
      ...
      // Store string addr for "Division by zero condition!"
      cir.store %string_addr, %exception_addr : !cir.ptr<!s8i>,
        !cir.ptr<!cir.ptr<!s8i>>
      cir.throw %exception_addr : !cir.ptr<!cir.ptr<!u8i>>,
        @_ZTIPKc
    ```
  }];

  let arguments = (ins Optional<CIR_PointerType>:$exception_ptr,
      OptionalAttr<FlatSymbolRefAttr>:$type_info,
      OptionalAttr<FlatSymbolRefAttr>:$dtor);

  let assemblyFormat = [{
    ($exception_ptr^ `:` type($exception_ptr))?
    (`,` $type_info^)?
    (`,` $dtor^)?
    attr-dict
  }];

  let extraClassDeclaration = [{
    bool rethrows() { return getNumOperands() == 0; }
  }];

  let hasVerifier = 1;
}

//===----------------------------------------------------------------------===//
// AllocExceptionOp
//===----------------------------------------------------------------------===//

def CIR_AllocExceptionOp : CIR_Op<"alloc.exception"> {
  let summary = "Allocates an exception according to Itanium ABI";
  let description = [{
    Implements a slightly higher level __cxa_allocate_exception:

    `void *__cxa_allocate_exception(size_t thrown_size);`

    If the operation fails, the program terminates rather than throw.

    Example:

    ```mlir
    // if (b == 0) {
    //   ...
    //   throw "...";
    cir.if %10 {
        %11 = cir.alloc_exception 8 -> !cir.ptr<!void>
        ... // store exception content into %11
        cir.throw %11 : !cir.ptr<!cir.ptr<!u8i>>, ...
    ```
  }];

  let arguments = (ins I64Attr:$size);
  let results =
      (outs Res<CIR_PointerType, "", [MemAlloc<DefaultResource>]>:$addr);

  let assemblyFormat = [{
    $size `->` qualified(type($addr)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// TryOp
//===----------------------------------------------------------------------===//

def CIR_TryOp
    : CIR_Op<"try", [DeclareOpInterfaceMethods<
                         RegionBranchOpInterface>,
                     RecursivelySpeculatable, AutomaticAllocationScope,
                     NoRegionArguments]> {
  let summary = "C++ try block";
  let description = [{
    Holds the lexical scope of `try {}`. Note that resources used on catch
    clauses are usually allocated in the same parent as `cir.try`.

    `synthetic`: use `cir.try` to represent try/catches not originally
    present in the source code. For example, a synthetic `cir.try` region
    is created around the constructor call when `operator new` is used
    so that the memory allocated will be freed if the constructor throws
    an exception.

    `cleanup`: indicates that there are cleanups that must be performed
    when exiting the try region via exception, even if the exception is not
    caught.

    Example:

    ```mlir
    cir.try {
      cir.call exception @function() : () -> ()
      cir.yield
    } catch [type #cir.global_view<@_ZTIPf> : !cir.ptr<!u8i>] {
      ...
      cir.yield
    } unwind {
      cir.resume
    }
    ```
  }];

  let arguments = (ins UnitAttr:$synthetic, UnitAttr:$cleanup,
      DefaultValuedAttr<CIR_TryHandlerArrayAttr, "{}">:$handler_types);

  let regions = (region AnyRegion:$try_region,
      VariadicRegion<AnyRegion>:$handler_regions);

  let assemblyFormat = [{
    (`synthetic` $synthetic^)?
    (`cleanup` $cleanup^)?
    $try_region
    custom<TryHandlerRegions>($handler_regions, $handler_types)
    attr-dict
  }];

  let builders = [OpBuilder<
      (ins "llvm::function_ref<void(mlir::OpBuilder &, "
           "mlir::Location)>":$tryBuilder,
          "llvm::function_ref<void(mlir::OpBuilder &, mlir::Location, "
          "mlir::OperationState &)>":$handlersBuilder),
      [{
      assert(tryBuilder && "expected builder callback for 'cir.try' body");
      assert(handlersBuilder
        && "expected builder callback for 'handlers' body");

      OpBuilder::InsertionGuard guard($_builder);

      // Try body region
      mlir::Region *tryBodyRegion = $_state.addRegion();

      // Create try body region and set insertion point
      $_builder.createBlock(tryBodyRegion);
      tryBuilder($_builder, $_state.location);
      handlersBuilder($_builder, $_state.location, $_state);
    }]>];

  let extraClassDeclaration = [{
    // Incubator-compatible API aliases
    mlir::ArrayAttr getCatchTypesAttr() { return getHandlerTypesAttr(); }
    llvm::MutableArrayRef<mlir::Region> getCatchRegions() {
      return getHandlerRegions();
    }
    bool isCatchAllOnly();
  }];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// CleanupScopeOp
//===----------------------------------------------------------------------===//

def CIR_CleanupScopeOp
    : CIR_Op<"cleanup.scope", [DeclareOpInterfaceMethods<RegionBranchOpInterface>,
                               RecursivelySpeculatable, AutomaticAllocationScope,
                               NoRegionArguments]> {
  let summary = "Scope with a single shared exception-cleanup dispatch";
  let description = [{
    Holds a `$body` region of constructions whose throwing operations, on
    exception unwind, run ONE shared `$cleanup` region — instead of each
    throwing call materializing the whole active-destructor prefix inline (the
    per-call cleanup materialization that turns O(N) initialization into O(N^2)
    cold cleanup code).

    Liveness of each constructed object is tracked with an ordinary `i1` flag
    (alloca, stored true after the object is constructed and false when the
    normal path completes), and the shared `$cleanup` guards each destructor on
    its flag, so exactly the constructed subset is destroyed regardless of which
    throwing call unwound. This mirrors OGCG's cleanup-dispatch / active-flag
    landing pad, but kept as a high-level CIR construct so passes can reason
    about and share it before FlattenCFG.

    Lowered (in FlattenCFG, `hasLLVMLowering = false`) to a single landing pad
    reached by every throwing op in `$body`, followed by the guarded destructor
    sequence, then resume.

    Example:

    ```mlir
    cir.cleanup.scope {
      cir.call exception @ctor(%o0) : ...      // throwing
      cir.store %true, %f0 : !cir.bool          // o0 now live
      cir.call exception @ctor(%o1) : ...
      cir.store %true, %f1 : !cir.bool
      cir.yield
    } cleanup {
      cir.if %f1 { cir.call @dtor(%o1) ; cir.yield }
      cir.if %f0 { cir.call @dtor(%o0) ; cir.yield }
      cir.yield
    }
    ```
  }];

  let regions = (region AnyRegion:$body, AnyRegion:$cleanup);

  let assemblyFormat = [{
    $body `cleanup` $cleanup attr-dict
  }];

  let builders = [OpBuilder<
      (ins "llvm::function_ref<void(mlir::OpBuilder &, mlir::Location)>":$bodyBuilder,
          "llvm::function_ref<void(mlir::OpBuilder &, mlir::Location)>":$cleanupBuilder),
      [{
      assert(bodyBuilder && "expected builder callback for 'body'");
      assert(cleanupBuilder && "expected builder callback for 'cleanup'");
      OpBuilder::InsertionGuard guard($_builder);
      mlir::Region *bodyRegion = $_state.addRegion();
      $_builder.createBlock(bodyRegion);
      bodyBuilder($_builder, $_state.location);
      mlir::Region *cleanupRegion = $_state.addRegion();
      $_builder.createBlock(cleanupRegion);
      cleanupBuilder($_builder, $_state.location);
    }]>];

  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// CatchParamOp
//===----------------------------------------------------------------------===//

def CIR_CatchParamKind
    : CIR_I32EnumAttr<"CatchParamKind",
                      "Designate limits for begin/end of catch param handling",
                      [I32EnumAttrCase<"Begin", 0, "begin">,
                       I32EnumAttrCase<"End", 1, "end">,
                       I32EnumAttrCase<"GetExceptionPtr", 2,
                                       "get_exception_ptr">]>;

def CIR_CatchParamOp : CIR_Op<"catch_param"> {
  let summary = "Represents the catch clause formal parameter";
  let description = [{
    The `cir.catch_param` can operate in two modes: within catch regions of
    `cir.try` or anywhere else with the `begin` or `end` markers. The `begin`
    version requires an exception pointer of `cir.ptr<!void>`.

    This operation is used only before the CFG flatterning pass (without kind),
    or after flattening (with begin/end kind).

    Example:

    ```mlir
    // Before flattening (within cir.try):
    %exception = cir.catch_param : !cir.ptr<!void>

    // After flattening:
    %exception = cir.catch_param begin %exception_ptr : !cir.ptr<!void>
    cir.catch_param end
    ```
  }];

  let arguments = (ins Optional<CIR_VoidPtrType>:$exception_ptr,
      OptionalAttr<CIR_CatchParamKind>:$kind);

  let results = (outs Optional<CIR_AnyType>:$param);
  // Only `begin` and `get_exception_ptr` take an exception pointer, so that
  // `cir.catch_param end` does not read the result of the next op as one.
  let hasCustomAssemblyFormat = 1;

  let extraClassDeclaration = [{
    bool isBegin() { return getKind() == cir::CatchParamKind::Begin; }
    bool isEnd() { return getKind() == cir::CatchParamKind::End; }
    bool isGetExceptionPtr() {
      return getKind() == cir::CatchParamKind::GetExceptionPtr;
    }
  }];

  let hasVerifier = 1;
  let hasLLVMLowering = false;
}

//===----------------------------------------------------------------------===//
// Exception related: EhInflightOp
//===----------------------------------------------------------------------===//

def CIR_EhInflightOp : CIR_Op<"eh.inflight_exception"> {
  let summary = "Materialize the catch clause formal parameter";
  let description = [{
    `cir.eh.inflight_exception` returns two values:
      - `exception_ptr`: The exception pointer for the inflight exception
      - `type_id`: the type info index for the exception type
    This operation is expected to be the first operation in the unwind
    destination basic blocks of a `cir.try_call` operation.

    The `cleanup` attribute indicates that clean up code must be run before the
    values produced by this operation are used to dispatch the exception. This
    cleanup code must be executed even if the exception is not caught.
    This helps CIR to pass down more accurate information for LLVM lowering
    to landingpads.

    The `catch_all` attribute indicates that there is a catch-all handler
    (`catch(...)`) that should catch any exception not matched by a typed
    handler. This maps to `catch ptr null` in the LLVM landing pad.

    The `filter_type_list` attribute indicates a dynamic exception specification
    filter. This maps to `filter [N x ptr] [...]` in the LLVM landing pad.
    The filter clause catches exceptions NOT in the type list, causing the
    selector value to be negative for unexpected exceptions.

    Example:

    ```mlir
    %exception_ptr, %type_id = cir.eh.inflight_exception
    %exception_ptr, %type_id = cir.eh.inflight_exception [@_ZTIi, @_ZTIPKc]
    %exception_ptr, %type_id = cir.eh.inflight_exception cleanup
    %exception_ptr, %type_id = cir.eh.inflight_exception [@_ZTIi] catch_all
    %exception_ptr, %type_id = cir.eh.inflight_exception filter [@_ZTIi]
    ``
  }];

  let arguments = (ins UnitAttr:$cleanup, UnitAttr:$catch_all,
      OptionalAttr<FlatSymbolRefArrayAttr>:$catch_type_list,
      OptionalAttr<FlatSymbolRefArrayAttr>:$filter_type_list);
  let results = (outs CIR_VoidPtrType:$exception_ptr, CIR_UInt32:$type_id);
  let assemblyFormat = [{
    (`cleanup` $cleanup^)?
    ($catch_type_list^)?
    (`catch_all` $catch_all^)?
    (`filter` $filter_type_list^)?
    attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// Exception related: EhTypeIdOp
//===----------------------------------------------------------------------===//

def CIR_EhTypeIdOp
    : CIR_Op<"eh.typeid", [Pure,
                           DeclareOpInterfaceMethods<SymbolUserOpInterface>]> {
  let summary = "Compute exception type id from its global type symbol";
  let description = [{
    Returns the exception type id for a given global symbol representing
    a type.

    Example:
    ```mlir
    %type_id = cir.eh.typeid @_ZTIi
    ```
  }];

  let arguments = (ins FlatSymbolRefAttr:$type_sym);
  let results = (outs CIR_UInt32:$type_id);
  let assemblyFormat = [{
    $type_sym attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// Atomic operations
//===----------------------------------------------------------------------===//

def CIR_AtomicFetchKind
    : CIR_I32EnumAttr<
          "AtomicFetchKind",
          "Binary opcode for atomic fetch-and-update operations",
          [I32EnumAttrCase<"Add", 0, "add">, I32EnumAttrCase<"Sub", 1, "sub">,
           I32EnumAttrCase<"And", 2, "and">, I32EnumAttrCase<"Xor", 3, "xor">,
           I32EnumAttrCase<"Or", 4, "or">, I32EnumAttrCase<"Nand", 5, "nand">,
           I32EnumAttrCase<"Max", 6, "max">, I32EnumAttrCase<"Min", 7, "min">,
           I32EnumAttrCase<"UMax", 8, "umax">,
           I32EnumAttrCase<"UMin", 9, "umin">,
           I32EnumAttrCase<"UIncWrap", 10, "uinc_wrap">,
           I32EnumAttrCase<"UDecWrap", 11, "udec_wrap">]>;

def CIR_AtomicFetchOp
    : CIR_Op<
          "atomic.fetch",
          [AllTypesMatch<["result", "val"]>,
           TypesMatchWith<
               "type of 'val' must match the pointee type of 'ptr'", "ptr",
               "val", "mlir::cast<cir::PointerType>($_self).getPointee()">,
           DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Atomic fetch-and-update operation";
  let description = [{
    C/C++ atomic fetch-and-update operation. This operation implements the C/C++
    builtin functions `__atomic_<binop>_fetch`, `__atomic_fetch_<binop>`, and
    `__c11_atomic_fetch_<binop>`, where `<binop>` is one of the following binary
    opcodes: `add`, `sub`, `and`, `xor`, `or`, `nand`, `max`, `min`,
    `uinc_wrap`, and `udec_wrap`.

    This operation takes 2 arguments: a pointer `ptr` and a value `val`. The
    type of `val` must match the pointee type of `ptr`. If the binary operation
    is `add`, `sub`, `max`, or `min`, the type of `val` may either be an integer
    type or a floating-point type. Otherwise, `val` must be an integer.

    This operation atomically loads the value from `ptr`, performs the binary
    operation as indicated by `binop` on the loaded value and `val`, and stores
    the result back to `ptr`. If the `fetch_first` flag is present, the result
    of this operation is the old value loaded from `ptr` before the binary
    operation. Otherwise, the result of this operation is the result of the
    binary operation.

    Example:
    %res = cir.atomic.fetch add seq_cst %ptr, %val
        : (!cir.ptr<!s32i>, !s32i) -> !s32i
  }];
  let results = (outs CIR_AnyIntOrFloatType:$result);
  let arguments =
      (ins CIR_PtrToIntOrFloatType:$ptr,
          CIR_AnyIntOrFloatType:$val, CIR_AtomicFetchKind:$binop,
          Arg<CIR_MemOrder, "memory order">:$mem_order,
          OptionalAttr<I64Attr>:$alignment,
          UnitAttr:$is_volatile,
          UnitAttr:$fetch_first,
          OptionalAttr<CIR_SyncScopeKind>:$sync_scope);

  let assemblyFormat = [{
    $binop $mem_order
    (`fetch_first` $fetch_first^)?
    $ptr `,` $val
    (`align` `(` $alignment^ `)`)?
    (`volatile` $is_volatile^)?
    (`syncscope` `(` $sync_scope^ `)`)?
    `:` `(` qualified(type($ptr)) `,` qualified(type($val)) `)`
    `->` type($result) attr-dict
  }];

  let hasVerifier = 1;

  let extraLLVMLoweringPatternDecl = [{
    mlir::Value buildPostOp(cir::AtomicFetchOp op, OpAdaptor adaptor,
                            mlir::ConversionPatternRewriter &rewriter,
                            mlir::Value rmwVal, bool isInt) const;

    mlir::Value buildMinMaxPostOp(cir::AtomicFetchOp op, OpAdaptor adaptor,
                                  mlir::ConversionPatternRewriter &rewriter,
                                  mlir::Value rmwVal, bool isInt,
                                  bool isSigned) const;
  }];
}

def CIR_AtomicXchgOp
    : CIR_Op<
          "atomic.xchg",
          [AllTypesMatch<["result", "val"]>,
           TypesMatchWith<
               "type of 'val' must match the pointee type of 'ptr'", "ptr",
               "val", "mlir::cast<cir::PointerType>($_self).getPointee()">,
           DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Atomic exchange";
  let description = [{
    C/C++ atomic exchange operation. This operation implements the C/C++
    builtin function `__atomic_exchange`, `__atomic_exchange_n`, and
    `__c11_atomic_exchange`.

    This operation takes two arguments: a pointer `ptr` and a value `val`. The
    operation atomically replaces the value of the object pointed-to by `ptr`
    with `val`, and returns the original value of the object.

    Example:

    ```mlir
    %res = cir.atomic.xchg seq_cst %ptr, %val : !cir.ptr<!u64i> -> !u64i
    ```
  }];

  let results = (outs CIR_AnyType:$result);
  let arguments = (ins CIR_PointerType:$ptr,
      CIR_AnyType:$val, Arg<CIR_MemOrder, "memory order">:$mem_order,
      OptionalAttr<I64Attr>:$alignment,
      UnitAttr:$is_volatile,
      OptionalAttr<CIR_SyncScopeKind>:$sync_scope);

  let assemblyFormat = [{
    $mem_order (`volatile` $is_volatile^)?
    $ptr `,` $val
    (`align` `(` $alignment^ `)`)?
    (`syncscope` `(` $sync_scope^ `)`)?
    `:` functional-type(operands, results) attr-dict
  }];
}

def CIR_AtomicCmpXchgOp
    : CIR_Op<
          "atomic.cmpxchg",
          [AllTypesMatch<["old", "expected", "desired"]>,
           TypesMatchWith<
               "type of 'expected' must match the pointee type of 'ptr'", "ptr",
               "expected", "mlir::cast<cir::PointerType>($_self).getPointee()">,
           TypesMatchWith<
               "type of 'desired' must match the pointee type of 'ptr'", "ptr",
               "desired",
               "mlir::cast<cir::PointerType>($_self).getPointee()">,
           DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Atomic compare and exchange";
  let description = [{
    C/C++ atomic compare and exchange operation. Implements builtins like
    `__atomic_compare_exchange_n` and `__atomic_compare_exchange`.

    This operation takes three arguments: a pointer `ptr` and two values
    `expected` and `desired`. This operation compares the value of the object
    pointed-to by `ptr` with `expected`, and if they are equal, it sets the
    value of the object to `desired`.

    The `succ_order` attribute gives the memory order of this atomic operation
    when the exchange takes place. The `fail_order` attribute gives the memory
    order of this atomic operation when the exchange does not take place.

    The `weak` attribute is a boolean flag that indicates whether this is a
    "weak" compare-and-exchange operation. A weak compare-and-exchange operation
    allows "spurious failures", meaning that be treated as if the comparison
    failed and not exchange values even if `*ptr` and `expected` indeed compare
    equal.
    
    The type of `expected` and `desired` must be the same. The pointee type of
    `ptr` must be the same as the type of `expected` and `desired`.

    This operation has two results. The first result `old` gives the old value
    of the object pointed-to by `ptr`, regardless of whether the exchange
    actually took place. The second result `success` is a boolean flag
    indicating whether the exchange actually took place.

    Example:

    ```mlir
    %old, %success = cir.atomic.cmpxchg weak success(seq_cst) failure(acquire)
        %ptr, %expected, %desired
        : (!cir.ptr<!u64i>, !u64i, !u64i) -> (!u64i, !cir.bool)
    ```
  }];
  let results = (outs CIR_AnyType:$old, CIR_BoolType:$success);
  let arguments = (ins CIR_PointerType:$ptr,
      CIR_AnyType:$expected, CIR_AnyType:$desired,
      Arg<CIR_MemOrder, "success memory order">:$succ_order,
      Arg<CIR_MemOrder, "failure memory order">:$fail_order,
      OptionalAttr<I64Attr>:$alignment, UnitAttr:$weak, UnitAttr:$is_volatile,
      OptionalAttr<CIR_SyncScopeKind>:$sync_scope);

  let assemblyFormat = [{
    (`weak` $weak^)?
    `success` `(` $succ_order `)` `failure` `(` $fail_order `)`
    $ptr `,` $expected `,` $desired
    (`align` `(` $alignment^ `)`)?
    (`volatile` $is_volatile^)?
    (`syncscope` `(` $sync_scope^ `)`)?
    `:` functional-type(operands, results) attr-dict
  }];
}

def CIR_AtomicTestAndSetOp
    : CIR_Op<"atomic.test_and_set",
             [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Atomic test and set";
  let description = [{
    C/C++ atomic test and set operation. Implements the builtin function
    `__atomic_test_and_set`.

    The operation takes as its only operand a pointer to an 8-bit integer
    (signed or unsigned). The operation atomically set the integer to an
    implementation-defined non-zero "set" value. The result of the operation is
    a boolean value indicating whether the previous value of the integer was the
    "set" value.

    Example:
    ```mlir
      %res = cir.atomic.test_and_set seq_cst %ptr : !cir.ptr<!s8i> -> !cir.bool
    ```
  }];

  let arguments =
      (ins CIR_PtrToType<CIR_IntOfWidths<[8]>>:$ptr,
          Arg<CIR_MemOrder, "memory order">:$mem_order,
          OptionalAttr<I64Attr>:$alignment, UnitAttr:$is_volatile,
          OptionalAttr<CIR_SyncScopeKind>:$sync_scope);

  let results = (outs CIR_BoolType:$result);

  let assemblyFormat = [{
    $mem_order $ptr
    (`volatile` $is_volatile^)?
    (`syncscope` `(` $sync_scope^ `)`)?
    `:` qualified(type($ptr)) `->` qualified(type($result)) attr-dict
  }];
}

def CIR_AtomicClearOp
    : CIR_Op<"atomic.clear",
             [DeclareOpInterfaceMethods<MemoryEffectsOpInterface>]> {
  let summary = "Atomic clear";
  let description = [{
    C/C++ atomic clear operation. Implements the builtin function
    `__atomic_clear`.

    The operation takes as its only operand a pointer to an 8-bit integer
    (signed or unsigned). The operation atomically sets the integer to zero.

    Example:
    ```mlir
      cir.atomic.clear seq_cst %ptr : !cir.ptr<!s8i>
    ```
  }];

  let arguments =
      (ins CIR_PtrToType<CIR_IntOfWidths<[8]>>:$ptr,
          Arg<CIR_MemOrder, "memory order">:$mem_order,
          OptionalAttr<I64Attr>:$alignment, UnitAttr:$is_volatile,
          OptionalAttr<CIR_SyncScopeKind>:$sync_scope);

  let assemblyFormat = [{
    $mem_order $ptr
    (`volatile` $is_volatile^)?
    (`syncscope` `(` $sync_scope^ `)`)?
    `:` qualified(type($ptr)) attr-dict
  }];
}

def CIR_AtomicFenceOp : CIR_Op<"atomic.fence"> {
  let summary = "Atomic thread fence";
  let description = [{
    C/C++ Atomic thread fence synchronization primitive. Implements the builtin
    `__atomic_thread_fence` which enforces memory ordering constraints across
    threads within the specified synchronization scope.

    This handles all variations including:
      - `__atomic_thread_fence`
      - `__atomic_signal_fence`
      - `__c11_atomic_thread_fence`
      - `__c11_atomic_signal_fence`

    Example:
    ```mlir
      cir.atomic.fence syncscope(system) seq_cst
      cir.atomic.fence syncscope(single_thread) seq_cst
    ```
  }];

  let arguments = (ins Arg<CIR_MemOrder, "memory order">:$ordering,
      OptionalAttr<CIR_SyncScopeKind>:$syncscope);

  let assemblyFormat = [{
    (`syncscope` `(` $syncscope^ `)`)? $ordering attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// LinkerOptionsOp
//===----------------------------------------------------------------------===//

def CIR_LinkerOptionsOp
    : CIR_Op<"linker_options", [HasParent<"mlir::ModuleOp">]> {
  let summary = "Options to pass to the linker when the object file is linked";
  let description = [{
    Pass the given options to the linker when the resulting object file
    is linked.
    This is used extensively on Windows to determine the C runtime that the
    object files should link against.

    Examples:
    ```mlir
    // Link against the MSVC static threaded CRT.
    cir.linker_options ["/DEFAULTLIB:", "libcmt"]

    // Link against aarch64 compiler-rt builtins
    cir.linker_options ["-l", "clang_rt.builtins-aarch64"]
    ```
  }];

  let arguments = (ins StrArrayAttr:$options);

  let assemblyFormat = [{
    $options attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// BlockAddressOp
//===----------------------------------------------------------------------===//

def CIR_BlockAddressOp : CIR_Op<"block_address", [Pure]> {
  let summary = "Get the address of a cir.label within a function";
  let description = [{
    The `cir.blockaddress` operation takes a function name and a label and
    produces a pointer value that represents the address of that cir.label
    within the specified function.

    This operation models GCC's "labels as values" extension (`&&label`), which
    allows taking the address of a local label and using it as a computed
    jump target (e.g., with `goto *addr;`).

    Example:
    ```mlir
    %1 = cir.alloca !cir.ptr<!void>, !cir.ptr<!cir.ptr<!void>>, ["ptr", init]
                                                          {alignment = 8 : i64}
    %addr = cir.block_address <@c, "label1"> : !cir.ptr<!cir.void>
    cir.store align(8) %addr, %1 : !cir.ptr<!void>, !cir.ptr<!cir.ptr<!void>>
    cir.br ^bb1
   ^bb1:
    cir.label "label"
    ```
  }];

  let arguments = (ins CIR_BlockAddrInfoAttr:$block_addr_info);
  let results = (outs CIR_VoidPtrType:$addr);
  let assemblyFormat = [{
    $block_addr_info `:` qualified(type($addr)) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// CpuIdOp
//===----------------------------------------------------------------------===//

def CIR_CpuIdOp : CIR_Op<"cpuid"> {
  let summary = "Get information about the CPU";
  let description = [{
    The `cir.cpuid` operation retrieves different types of CPU information and
    stores it in an array of 4 integers.

    This operation takes 3 arguments: `cpu_info`, a pointer to an array of 4
    integers; `function_id`, an integer determining what type of information to
    be retrieved (for instance, basic information, processor information and
    features, or cache/TLB information); and `sub_function_id`, an integer that
    adds more detail about what information is requested.

    As a result, the array of 4 integers is filled with the requested
    information.

    Example:

    ```mlir
    cir.cpuid %cpui_info, %function_id, %sub_function_id : (!cir.ptr<!s32i>,
        !s32i, !s32i)
    ```
  }];

  let arguments = (ins Arg<CIR_PtrToType<CIR_SInt32>,
                           "array address", [MemWrite]>:$cpu_info,
      CIR_SInt32:$function_id, CIR_SInt32:$sub_function_id);

  let assemblyFormat = [{
    $cpu_info`,` $function_id`,` $sub_function_id `:`
        qualified(type($cpu_info)) `,`
        type($function_id) `,`
        type($sub_function_id) attr-dict
    }];
}

include "clang/CIR/Dialect/IR/CIRStdOps.td"

//===----------------------------------------------------------------------===//
// InvariantGroupOp
//===----------------------------------------------------------------------===//

def CIR_InvariantGroupOp : CIR_Op<"invariant_group", [
  Pure, SameOperandsAndResultType
]> {
  let summary = "Start an invariant group";
  let description = [{
    The `cir.invariant_group` operation takes a single pointer value as argument
    and returns the same pointer value with fresh invariant group information.
    All loads and stores that access the returned pointer value are presumed by
    the optimizer to load or store the same value.

    This operation is created when hoisting constant alloca operations from
    loop bodies to the entry block of a function. It marks the syntactic scope
    of the constant local variable, allowing correct LLVM IR generation with
    invariant.group metadata.

    During LLVM lowering, this operation becomes a call to
    @llvm.launder.invariant.group.
  }];

  let arguments = (ins CIR_PointerType:$ptr);
  let results = (outs CIR_PointerType:$result);

  let hasLLVMLowering = false;

  let assemblyFormat = [{
    $ptr `:` type($result) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// StripInvariantGroupOp
//===----------------------------------------------------------------------===//

def CIR_StripInvariantGroupOp : CIR_Op<"strip_invariant_group", [
  Pure, SameOperandsAndResultType
]> {
  let summary = "Strip invariant group information from a pointer";
  let description = [{
    The `cir.strip_invariant_group` operation takes a single pointer value as
    argument and returns the same pointer value with invariant group information
    removed. This is used under `-fstrict-vtable-pointers` when a pointer leaves
    a context where vtable invariant group metadata is meaningful, such as
    casting a dynamic class pointer to a non-dynamic type, converting a pointer
    to an integer, or comparing pointers to dynamic objects.

    During LLVM lowering, this operation becomes a call to
    @llvm.strip.invariant.group.
  }];

  let arguments = (ins CIR_PointerType:$ptr);
  let results = (outs CIR_PointerType:$result);

  let hasLLVMLowering = false;

  let assemblyFormat = [{
    $ptr `:` type($result) attr-dict
  }];
}

//===----------------------------------------------------------------------===//
// OmpScopeReductionOp
//===----------------------------------------------------------------------===//
//
// CIR-private mirror of `mlir::omp::ScopeReductionOp`. Carries the same
// operand/attribute payload as the upstream op so that CIRGen no longer
// emits the foreign `omp.scope_reduction` directly. During CIR→LLVM
// dialect conversion, a custom OpConversionPattern rewrites it into the
// upstream `omp::ScopeReductionOp` with the converted (LLVM-typed) operand
// values. This stages the eventual extraction of the reduction lowering
// into CIR-Lowering: the leak boundary moves from CIRGen out into the
// dialect-conversion phase. Stage 2 (multi-week) replaces the rewrite
// with a direct `OpenMPIRBuilder::createReductions` call from a CIR-side
// LLVM translation hook, deleting the upstream op entirely.
//
def CIR_OmpScopeReductionOp : CIR_Op<"omp.scope_reduction", [
    AttrSizedOperandSegments
  ]> {
  let summary = "CIR-private mirror of omp.scope_reduction";
  let description = [{
    Internal helper op used by ClangIR for `#pragma omp scope reduction(...)`.
    Mirrors the operand/attribute payload of `mlir::omp::ScopeReductionOp`
    so that CIR can stop emitting the upstream `omp.scope_reduction` op
    directly from CIRGen. The custom CIR→LLVM lowering pattern materialises
    the upstream op with type-converted operands; the upstream op then
    flows through the standard MLIR-OpenMP→LLVM-IR translator.

    `reduction_vars` reference the original shared accumulators and
    `private_reduction_vars` reference the thread-local accumulators that
    were materialised by the enclosing scope lowering. The reduction
    declaration and by-ref bookkeeping mirror the standard OpenMP reduction
    clause operands, but this op intentionally has no region or block
    arguments.
  }];

  // Operand types are intentionally `AnyType` (rather than the more
  // descriptive `CIR_PointerType`) so the same op can survive CIR→LLVM
  // dialect conversion: stage-2.2's `CIRToLLVMOmpScopeReductionOpLowering`
  // re-creates the op with `!llvm.ptr` operands so the LLVM-IR translation
  // hook in `LowerToLLVMIR.cpp` can call `OpenMPIRBuilder::createReductions`
  // directly. The `OpenMPPointerLikeModel` extension still applies — the
  // operand pointer-likeness is policy, not a type-system constraint.
  let arguments = (ins UnitAttr:$nowait,
                       OptionalAttr<AnyAttr>:$reduction_mod,
                       Variadic<AnyType>:$reduction_vars,
                       OptionalAttr<DenseBoolArrayAttr>:$reduction_byref,
                       OptionalAttr<ArrayAttr>:$reduction_syms,
                       Variadic<AnyType>:$private_reduction_vars);

  let assemblyFormat = [{
    $reduction_vars `private` `(` $private_reduction_vars `)` attr-dict
      `:` type($reduction_vars) `,` type($private_reduction_vars)
  }];

  let extraClassDeclaration = [{
    unsigned getNumReductionVars() { return getReductionVars().size(); }
  }];

  let hasLLVMLowering = false;
}

#endif // CLANG_CIR_DIALECT_IR_CIROPS_TD
