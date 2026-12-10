//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file declares the CIR dialect attributes.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_IR_CIRATTRS_TD
#define CLANG_CIR_DIALECT_IR_CIRATTRS_TD

include "mlir/IR/BuiltinAttributeInterfaces.td"
include "mlir/Dialect/Ptr/IR/MemorySpaceInterfaces.td"

include "clang/CIR/Dialect/IR/CIRAttrConstraints.td"
include "clang/CIR/Dialect/IR/CIRDialect.td"
include "clang/CIR/Dialect/IR/CIREnumAttr.td"
include "clang/CIR/Interfaces/ASTAttrInterfaces.td"

//===----------------------------------------------------------------------===//
// CIR Attrs
//===----------------------------------------------------------------------===//

class CIR_Attr<string name, string attrMnemonic, list<Trait> traits = [],
               string baseCppClass = "::mlir::Attribute">
    : AttrDef<CIR_Dialect, name, traits, baseCppClass> {
  let mnemonic = attrMnemonic;
}

class CIR_TypedAttr<string name, string attrMnemonic, list<Trait> traits = []>
    : CIR_Attr<name, attrMnemonic, !listconcat(traits, [TypedAttrInterface])> {

  let parameters = (ins AttributeSelfTypeParameter<"">:$type);

  let builders = [AttrBuilderWithInferredContext<(ins "mlir::Type":$type), [{
      return $_get(type.getContext(), type);
    }]>];

  let assemblyFormat = [{}];
}

class CIR_UnitAttr<string name, string attrMnemonic, list<Trait> traits = []>
    : CIR_Attr<name, attrMnemonic, traits> {
  let returnType = "bool";
  let defaultValue = "false";
  let valueType = NoneType;
  let isOptional = 1;
}

//===----------------------------------------------------------------------===//
// SourceLanguageAttr
//===----------------------------------------------------------------------===//

// TODO: Add cases for other languages that Clang supports.

def CIR_SourceLanguage
    : CIR_I32EnumAttr<"SourceLanguage", "source language",
                      [I32EnumAttrCase<"C", 1, "c">,
                       I32EnumAttrCase<"CXX", 2, "cxx">,
                       I32EnumAttrCase<"OpenCLC", 3, "opencl_c">]> {
  // The enum attr class is defined in `CIR_SourceLanguageAttr` below,
  // so that it can define extra class methods.
  let genSpecializedAttr = 0;
}

def CIR_SourceLanguageAttr : CIR_EnumAttr<CIR_SourceLanguage, "lang"> {

  let summary = "Module source language";
  let description = [{
    Represents the source language used to generate the module.

    Example:
    ```
    // Module compiled from C.
    module attributes {cir.lang = cir.lang<c>} {}
    // Module compiled from C++.
    module attributes {cir.lang = cir.lang<cxx>} {}
    ```

    Module source language attribute name is `cir.lang` is defined by
    `getSourceLanguageAttrName` method in CIRDialect class.
  }];

  let extraClassDeclaration = [{
    bool isC() const { return getValue() == SourceLanguage::C; }
    bool isCXX() const { return getValue() == SourceLanguage::CXX; }
    bool isOpenCLC() const { return getValue() == SourceLanguage::OpenCLC; }
  }];
}

//===----------------------------------------------------------------------===//
// SignedOverflowBehaviorAttr
//===----------------------------------------------------------------------===//

def CIR_SignedOverflowBehavior
    : CIR_I32EnumAttr<"SignedOverflowBehavior", "signed overflow behavior",
                      [I32EnumAttrCase<"Undefined", 0, "undefined">,
                       I32EnumAttrCase<"Defined", 1, "defined">,
                       I32EnumAttrCase<"Trapping", 2, "trapping">]> {
  let genSpecializedAttr = 0;
}

def CIR_SignedOverflowBehaviorAttr
    : CIR_EnumAttr<CIR_SignedOverflowBehavior, "signed_overflow_behavior"> {
  let summary = "Signed overflow behavior for the module";
  let description = [{
    Represents the signed overflow behavior used for the module.

    - `undefined`: Default C standard behavior, signed overflow is undefined.
    - `defined`: Signed overflow wraps (as if using -fwrapv).
    - `trapping`: Signed overflow traps (as if using -ftrapv).

    Example:
    ```
    module attributes {cir.sob = #cir.signed_overflow_behavior<undefined>} {}
    ```

    Module signed overflow behavior attribute name is `cir.sob` and is defined by
    `getSOBAttrName` method in CIRDialect class.
  }];
}

//===----------------------------------------------------------------------===//
// TypeSizeInfoAttr
//===----------------------------------------------------------------------===//

def CIR_TypeSizeInfoAttr : CIR_Attr<"TypeSizeInfo", "type_size_info"> {
  let summary = "A module-level attribute that holds type size information";
  let description = [{
    The `#cir.type_size_info` attribute holds type size information for the
    target. This includes the size (in bits) of fundamental C types.

    The `char_` parameter gives the size of `char` type in bits.
    The `int_` parameter gives the size of `int` type in bits.
    The `size_t` parameter gives the size of `size_t` type in bits.

    Examples:

    ```mlir
    #cir.type_size_info<char = 8, int = 32, size_t = 64>
    ```
  }];

  let parameters = (ins "unsigned":$char_, "unsigned":$int_,
      "unsigned":$size_t);

  let assemblyFormat = [{
    `<` `char` `=` $char_ `,` `int` `=` $int_ `,` `size_t` `=` $size_t `>`
  }];
}

//===----------------------------------------------------------------------===//
// OptInfoAttr
//===----------------------------------------------------------------------===//

def CIR_OptInfoAttr : CIR_Attr<"OptInfo", "opt_info"> {
  let summary =
      "A module-level attribute that holds the optimization information";
  let description = [{
    The `#cir.opt_info` attribute holds optimization related information. For
    now this attribute is a module-level attribute that gets attached to the
    module operation during CIRGen.

    The `level` parameter gives the optimization level. It must be an integer
    between 0 and 3, inclusive. It corresponds to the `OptimizationLevel` field
    within the `clang::CodeGenOptions` structure.

    The `size` parameter gives the code size optimization level. It must be an
    integer between 0 and 2, inclusive. It corresponds to the `OptimizeSize`
    field within the `clang::CodeGenOptions` structure.

    The `level` and `size` parameters correspond to the optimization level
    command line options passed to clang driver. The table below lists the
    current correspondance relationship:

    | Flag             | `level` | `size` |
    |------------------|---------|--------|
    | `-O0` or nothing | 0       | 0      |
    | `-O1`            | 1       | 0      |
    | `-O2`            | 2       | 0      |
    | `-O3`            | 3       | 0      |
    | `-Os`            | 2       | 1      |
    | `-Oz`            | 2       | 2      |

    Examples:

    ```mlir
    #cir.opt_info<level = 2, size = 0>  // -O2
    ```
  }];

  let parameters = (ins "unsigned":$level, "unsigned":$size);

  let assemblyFormat = [{
    `<` struct(params) `>`
  }];
  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// BoolAttr
//===----------------------------------------------------------------------===//

def CIR_BoolAttr : CIR_Attr<"Bool", "bool", [TypedAttrInterface]> {
  let summary = "Represent true/false for !cir.bool types";
  let description = [{
    The BoolAttr represents a 'true' or 'false' value.
  }];

  let parameters = (ins AttributeSelfTypeParameter<"", "cir::BoolType">:$type,
      "bool":$value);

  let builders = [AttrBuilder<(ins "bool":$value), [{
      return $_get($_ctxt, cir::BoolType::get($_ctxt), value);
    }]>,
  ];

  let assemblyFormat = [{
    `<` $value `>`
  }];
}

//===----------------------------------------------------------------------===//
// ZeroAttr
//===----------------------------------------------------------------------===//

def CIR_ZeroAttr : CIR_TypedAttr<"Zero", "zero"> {
  let summary = "Attribute to represent zero initialization";
  let description = [{
    The ZeroAttr is used to indicate zero initialization on structs.
  }];
}

//===----------------------------------------------------------------------===//
// UndefAttr
//===----------------------------------------------------------------------===//

def CIR_UndefAttr : CIR_TypedAttr<"Undef", "undef"> {
  let summary = "Represent an undef constant";
  let description = [{
    The UndefAttr represents an undef constant, corresponding to LLVM's notion
    of undef.
  }];
}

//===----------------------------------------------------------------------===//
// PatternInitAttr
//===----------------------------------------------------------------------===//

def CIR_PatternInitAttr : CIR_TypedAttr<"PatternInit", "pattern_init"> {
  let summary = "Attribute to represent pattern initialization";
  let description = [{
    The PatternInitAttr represents pattern initialization for types that lack
    typed constant attributes capable of holding arbitrary bit patterns (e.g.
    VPtrType, DataMemberType, MethodType). During lowering, the pattern byte
    is 0xAA on 64-bit targets and 0xFF on 32-bit targets, matching OGCG's
    initializationPatternFor() behavior.
  }];
}

//===----------------------------------------------------------------------===//
// PoisonAttr
//===----------------------------------------------------------------------===//

def CIR_PoisonAttr : CIR_TypedAttr<"Poison", "poison"> {
  let summary = "Represent a typed poison constant";
  let description = [{
    The PoisonAttr represents a typed poison constant, corresponding to LLVM's
    notion of poison.
  }];
}

//===----------------------------------------------------------------------===//
// IntegerAttr
//===----------------------------------------------------------------------===//

def CIR_IntAttr : CIR_Attr<"Int", "int", [TypedAttrInterface]> {
  let summary = "An attribute containing an integer value";
  let description = [{
    An integer attribute is a literal attribute that represents an integral
    value of the specified integer type.
  }];

  let parameters =
      (ins AttributeSelfTypeParameter<"", "cir::IntTypeInterface">:$type,
          APIntParameter<"">:$value);

  let builders = [AttrBuilderWithInferredContext<
                      (ins "mlir::Type":$type, "const llvm::APInt &":$value),
                      [{
      auto intType = mlir::cast<cir::IntTypeInterface>(type);
      return $_get(type.getContext(), intType, value);
    }]>,
                  AttrBuilderWithInferredContext<
                      (ins "mlir::Type":$type, "int64_t":$value), [{
      auto intType = mlir::cast<cir::IntTypeInterface>(type);
      mlir::APInt apValue(intType.getWidth(), value, intType.isSigned(), /*implicitTrunc=*/true);
      return $_get(intType.getContext(), intType, apValue);
    }]>,
  ];

  let extraClassDeclaration = [{
    int64_t getSInt() const;
    uint64_t getUInt() const;
    bool isNullValue() const;
    bool isSigned() const;
    bool isUnsigned() const;
    uint64_t getBitWidth() const;
  }];

  let extraClassDefinition = [{
    int64_t $cppClass::getSInt() const {
      return getValue().getSExtValue();
    }
    uint64_t $cppClass::getUInt() const {
      return getValue().getZExtValue();
    }
    bool $cppClass::isNullValue() const {
      return getValue() == 0;
    }
    bool $cppClass::isSigned() const {
      return mlir::cast<IntTypeInterface>(getType()).isSigned();
    }
    bool $cppClass::isUnsigned() const {
      return mlir::cast<IntTypeInterface>(getType()).isUnsigned();
    }
    uint64_t $cppClass::getBitWidth() const {
      return mlir::cast<IntTypeInterface>(getType()).getWidth();
    }
  }];

  let assemblyFormat = [{
    `<` custom<IntLiteral>($value, ref($type)) `>`
  }];

  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// FPAttr
//===----------------------------------------------------------------------===//

def CIR_FPAttr : CIR_Attr<"FP", "fp", [TypedAttrInterface]> {
  let summary = "An attribute containing a floating-point value";
  let description = [{
    An fp attribute is a literal attribute that represents a floating-point
    value of the specified floating-point type. Supporting only CIR FP types.
  }];

  let parameters =
      (ins AttributeSelfTypeParameter<"", "::cir::FPTypeInterface">:$type,
          APFloatParameter<"">:$value);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "const llvm::APFloat &":$value), [{
      return $_get(type.getContext(), mlir::cast<FPTypeInterface>(type), value);
    }]>];

  let extraClassDeclaration = [{
    static FPAttr getZero(mlir::Type type);
  }];

  let assemblyFormat = [{
    `<` custom<FloatLiteral>($value, ref($type)) `>`
  }];

  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// ConstArrayAttr
//===----------------------------------------------------------------------===//

def CIR_ConstArrayAttr
    : CIR_Attr<"ConstArray", "const_array", [TypedAttrInterface]> {
  let summary = "A constant array from ArrayAttr or StringRefAttr";
  let description = [{
    An CIR array attribute is an array of literals of the specified attr types.
  }];

  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      "mlir::Attribute":$elts, "int64_t":$trailingZerosNum);

  // Define a custom builder for the type; that removes the need to pass
  // in an MLIRContext instance, as it can be infered from the `type`.
  let builders = [AttrBuilderWithInferredContext<
                      (ins "cir::ArrayType":$type, "mlir::Attribute":$elts), [{
      int64_t zeros = 0;
      auto typeSize = mlir::cast<cir::ArrayType>(type).getSize();
      if (auto str = mlir::dyn_cast<mlir::StringAttr>(elts))
        zeros = typeSize - str.size();
      else
        zeros = typeSize - mlir::cast<mlir::ArrayAttr>(elts).size();

      return $_get(type.getContext(), type, elts, zeros);
    }]>,
                  AttrBuilderWithInferredContext<(ins "cir::ArrayType":$type,
                                                     "mlir::Attribute":$elts,
                                                     "int64_t":$trailingZerosNum),
                                                 [{
      return $_get(type.getContext(), type, elts, trailingZerosNum);
    }]>];

  // Printing and parsing available in CIRAttrs.cpp
  let hasCustomAssemblyFormat = 1;

  // Enable verifier.
  let genVerifyDecl = 1;

  let extraClassDeclaration = [{
    bool hasTrailingZeros() const { return getTrailingZerosNum() != 0; };
  }];
}

//===----------------------------------------------------------------------===//
// ConstVectorAttr
//===----------------------------------------------------------------------===//

def CIR_ConstVectorAttr
    : CIR_Attr<"ConstVector", "const_vector", [TypedAttrInterface]> {
  let summary = "A constant vector from ArrayAttr";
  let description = [{
    A CIR vector attribute is an array of literals of the specified attribute
    types.
  }];

  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      "mlir::ArrayAttr":$elts);

  // Define a custom builder for the type; that removes the need to pass in an
  // MLIRContext instance, as it can be inferred from the `type`.
  let builders = [AttrBuilderWithInferredContext<
      (ins "cir::VectorType":$type, "mlir::ArrayAttr":$elts), [{
      return $_get(type.getContext(), type, elts);
    }]>];

  let assemblyFormat = [{
    `<` $elts `>`
  }];

  // Enable verifier.
  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// ConstRecordAttr
//===----------------------------------------------------------------------===//

def CIR_ConstRecordAttr
    : CIR_Attr<"ConstRecord", "const_record", [TypedAttrInterface]> {
  let summary = "Represents a constant record";
  let description = [{
    Effectively supports "struct-like" constants. It's must be built from
    an `mlir::ArrayAttr` instance where each element is a typed attribute
    (`mlir::TypedAttribute`).

    Example:
    ```
    cir.global external @rgb2 = #cir.const_record<{0 : i8,
                                                   5 : i64, #cir.null : !cir.ptr<i8>
                                                  }> : !cir.record<"", i8, i64, !cir.ptr<i8>>
    ```
  }];

  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      "mlir::ArrayAttr":$members);

  let builders = [AttrBuilderWithInferredContext<
      (ins "cir::RecordType":$type, "mlir::ArrayAttr":$members), [{
      return $_get(type.getContext(), type, members);
    }]>];

  let assemblyFormat = [{
    `<` custom<RecordMembers>($members) `>`
  }];

  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// ConstUnionAttr
//===----------------------------------------------------------------------===//

def CIR_ConstUnionAttr
    : CIR_Attr<"ConstUnion", "const_union", [TypedAttrInterface]> {
  let summary = "A constant union: its active member and that member's value";
  let description = [{
    A constant of a union type that names the member it holds. `member` is
    the index of the active member among the union's fields, as in
    `cir.get_member`; the trailing padding member of a padded union is not a
    field. `value` is a constant of exactly that member's type. The bytes
    past the member are undefined, or zero with `zero_padding`.

    LLVM has no union constants, so lowering gives such a constant the type
    of a record that holds the value and the padding, as CIRGen does when it
    builds a union constant of an anonymous record type.

    Example:
    ```
    !rec_U = !cir.record<union "U" {!s32i, !cir.float, !cir.double}>
    cir.global external @u = #cir.const_union<1 = #cir.fp<1.0> : !cir.float>
        : !rec_U
    cir.global external @v = #cir.const_union<0 = #cir.int<7> : !s32i,
        zero_padding> : !rec_U
    ```
  }];

  let parameters = (ins
      AttributeSelfTypeParameter<"", "cir::RecordType">:$type,
      "unsigned":$member, "mlir::TypedAttr":$value, "bool":$zeroPadding);

  let builders = [AttrBuilderWithInferredContext<
      (ins "cir::RecordType":$type, "unsigned":$member,
           "mlir::TypedAttr":$value, CArg<"bool", "false">:$zeroPadding), [{
      return $_get(type.getContext(), type, member, value, zeroPadding);
    }]>];

  let extraClassDeclaration = [{
    /// The type of the active member.
    mlir::Type getMemberType() const;
  }];

  let hasCustomAssemblyFormat = 1;
  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// ConstPtrAttr
//===----------------------------------------------------------------------===//

def CIR_ConstPtrAttr : CIR_Attr<"ConstPtr", "ptr", [TypedAttrInterface]> {
  let summary = "Holds a constant pointer value";
  let parameters =
      (ins AttributeSelfTypeParameter<"", "::cir::PointerType">:$type,
          "mlir::IntegerAttr":$value);
  let description = [{
    A pointer attribute is a literal attribute that represents an integral
    value of a pointer type.
  }];
  let builders = [
    AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::IntegerAttr":$value), [{
      assert(value && "use the int64_t overload for literal values");
      return $_get(type.getContext(), mlir::cast<cir::PointerType>(type),
                   value);
    }]>,
    AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "int64_t":$value), [{
      auto intAttr = mlir::IntegerAttr::get(
          mlir::IntegerType::get(type.getContext(), 64), value);
      return $_get(type.getContext(), mlir::cast<cir::PointerType>(type),
                   intAttr);
    }]>
  ];
  let extraClassDeclaration = [{
    bool isNullValue() const { return getValue().getInt() == 0; }
  }];

  let assemblyFormat = [{
    `<` custom<ConstPtr>($value) `>`
  }];
}

def CIR_ConstPtrAuthAttr
    : CIR_Attr<"ConstPtrAuth", "", [TypedAttrInterface]> {
  let summary = "Temporary constant pointer-auth wrapper";
  let description = [{
    Wraps an unsigned constant pointer together with explicit pointer-auth
    signing payload during constant emission. ConstantEmitter strips this
    wrapper before attaching the final initializer to a global and records the
    equivalent global pointer-auth fixup instead.
  }];
  let parameters =
      (ins AttributeSelfTypeParameter<"", "::cir::PointerType">:$type,
          "mlir::TypedAttr":$unsigned_pointer,
          "unsigned":$key,
          "uint64_t":$discriminator,
          "bool":$address_discriminated);
  let builders = [AttrBuilderWithInferredContext<
      (ins "cir::PointerType":$type, "mlir::TypedAttr":$unsignedPointer,
           "unsigned":$key, "uint64_t":$discriminator,
           "bool":$addressDiscriminated), [{
      return $_get(type.getContext(), type, unsignedPointer, key,
                   discriminator, addressDiscriminated);
    }]>];
  let assemblyFormat = [{
    `<` $unsigned_pointer `,` $key `,` $discriminator `,`
        $address_discriminated `>`
  }];
}

//===----------------------------------------------------------------------===//
// DataMemberAttr
//===----------------------------------------------------------------------===//

def CIR_DataMemberAttr
    : CIR_Attr<"DataMember", "data_member", [TypedAttrInterface]> {
  let summary = "Holds a constant data member pointer value";
  let parameters =
      (ins AttributeSelfTypeParameter<"", "cir::DataMemberType">:$type,
          OptionalParameter<"std::optional<unsigned>">:$member_index,
          OptionalParameter<"std::optional<unsigned>">:$offset_bytes);
  let description = [{
    A data member attribute is a literal attribute that represents a constant
    pointer-to-data-member value.

    The `member_index` parameter represents the index of the pointed-to member
    within its containing record. It is an optional parameter; lack of this
    parameter indicates a null pointer-to-data-member value.

    The `offset_bytes` parameter, when present, provides a pre-computed byte
    offset for the member pointer. This is used for cross-class member pointer
    conversions (e.g., `&Base::x` cast to `int (Derived::*)`) where the field
    index in the destination class cannot represent the adjusted offset.
    When `offset_bytes` is set, `member_index` should be absent and the
    lowering uses the byte offset directly.

    Example:
    ```
    #ptr = #cir.data_member<1> : !cir.data_member<!s32i in !rec_22Point22>

    #null = #cir.data_member<null> : !cir.data_member<!s32i in !rec_22Point22>

    #adjusted = #cir.data_member<offset_bytes = 8> : !cir.data_member<!s32i in !rec_D>
    ```
  }];

  let builders =
      [AttrBuilderWithInferredContext<(ins "cir::DataMemberType":$type), [{
      return $_get(type.getContext(), type, std::nullopt, std::nullopt);
    }]>,
       AttrBuilderWithInferredContext<
           (ins "cir::DataMemberType":$type, "unsigned":$member_index), [{
      return $_get(type.getContext(), type, member_index, std::nullopt);
    }]>,
  ];

  let genVerifyDecl = 1;

  let hasCustomAssemblyFormat = 1;

  let extraClassDeclaration = [{
    bool isNullPtr() const {
      return !getMemberIndex().has_value() && !getOffsetBytes().has_value();
    }
  }];
}

//===----------------------------------------------------------------------===//
// MethodAttr
//===----------------------------------------------------------------------===//

def CIR_MethodAttr : CIR_Attr<"Method", "method", [TypedAttrInterface]> {
  let summary = "Holds a constant pointer-to-member-function value";
  let description = [{
    A method attribute is a literal attribute that represents a constant
    pointer-to-member-function value.

    If the member function is a non-virtual function, the `symbol` parameter
    gives the global symbol for the non-virtual member function.

    Virtual function handling is not yet implemented.

    If `symbol` is not present, the attribute represents a null pointer
    constant.

    Examples:
    ```
    // Non-virtual method
    %0 = cir.const #cir.method<@_ZN1S2m1Ei> :
             !cir.method<!cir.func<(!s32i)> in !rec_S>

    // Virtual method (not yet implemented)
    %1 = cir.const #cir.method<vtable_offset = 8> :
             !cir.method<!cir.func<(!s32i)> in !rec_S>

    // Null method pointer
    %0 = cir.const #cir.method<null> :
             !cir.method<!cir.func<(!s32i)> in !rec_S>
  }];

  let parameters = (ins AttributeSelfTypeParameter<"", "cir::MethodType">:$type,
      OptionalParameter<"std::optional<mlir::FlatSymbolRefAttr>">:$symbol,
      OptionalParameter<"std::optional<uint64_t>">:$vtable_offset,
      DefaultValuedParameter<"int64_t", "0">:$this_adjustment,
      OptionalParameter<"std::optional<uint64_t>">:$ptrauth_discriminator,
      DefaultValuedParameter<"bool", "false">:$noCFI);

  let builders =
      [AttrBuilderWithInferredContext<(ins "cir::MethodType":$type), [{
      return $_get(type.getContext(), type, std::nullopt, std::nullopt, 0,
                   std::nullopt, /*noCFI=*/false);
    }]>,
       AttrBuilderWithInferredContext<
           (ins "cir::MethodType":$type, "mlir::FlatSymbolRefAttr":$symbol), [{
      return $_get(type.getContext(), type, symbol, std::nullopt, 0,
                   std::nullopt, /*noCFI=*/false);
    }]>,
       AttrBuilderWithInferredContext<
           (ins "cir::MethodType":$type, "uint64_t":$vtable_offset), [{
      return $_get(type.getContext(), type, std::nullopt, vtable_offset, 0,
                   std::nullopt, /*noCFI=*/false);
    }]>,
       AttrBuilderWithInferredContext<
           (ins "cir::MethodType":$type, "mlir::FlatSymbolRefAttr":$symbol,
                "int64_t":$thisAdj, CArg<"bool", "false">:$noCFI), [{
      return $_get(type.getContext(), type, symbol, std::nullopt, thisAdj,
                   std::nullopt, noCFI);
    }]>,
       AttrBuilderWithInferredContext<
           (ins "cir::MethodType":$type, "mlir::FlatSymbolRefAttr":$symbol,
                "int64_t":$thisAdj, "uint64_t":$ptrauthDisc,
                CArg<"bool", "false">:$noCFI), [{
      return $_get(type.getContext(), type, symbol, std::nullopt, thisAdj,
                   ptrauthDisc, noCFI);
    }]>,
       AttrBuilderWithInferredContext<
           (ins "cir::MethodType":$type, "uint64_t":$vtable_offset,
                "int64_t":$thisAdj), [{
      return $_get(type.getContext(), type, std::nullopt, vtable_offset,
                   thisAdj, std::nullopt, /*noCFI=*/false);
    }]>,
  ];

  let hasCustomAssemblyFormat = 1;

  let genVerifyDecl = 1;

  let extraClassDeclaration = [{
    bool isNull() const {
      return !getSymbol().has_value() && !getVtableOffset().has_value();
    }

    bool isVirtual() const {
      return getVtableOffset().has_value();
    }

    bool hasPtrauthDiscriminator() const {
      return getPtrauthDiscriminator().has_value();
    }
  }];
}

//===----------------------------------------------------------------------===//
// GlobalViewAttr
//===----------------------------------------------------------------------===//

def CIR_GlobalViewAttr
    : CIR_Attr<"GlobalView", "global_view", [TypedAttrInterface]> {
  let summary = "Provides constant access to a global address";
  let description = [{
    Get constant address of global `symbol` and optionally apply offsets to
    access existing subelements. It provides a way to access globals from other
    global and always produces a pointer.

    The type of the input symbol can be different from `#cir.global_view`
    output type, since a given view of the global might require a static
    cast for initializing other globals.

    A list of indices can be optionally passed and each element subsequently
    indexes underlying types. For `symbol` types like `!cir.array`
    and `!cir.record`, it leads to the constant address of sub-elements, while
    for `!cir.ptr`, an offset is applied. The first index is relative to the
    original symbol type, not the produced one.

    The result type of this attribute may be an integer type. In such a case,
    the pointer to the referenced global is casted to an integer and this
    attribute represents the casted result.

    Example:

    ```
      cir.global external @s = @".str2": !cir.ptr<i8>
      cir.global external @x = #cir.global_view<@s> : !cir.ptr<i8>
      cir.global external @s_addr = #cir.global_view<@s> : !s64i

      cir.global external @rgb = #cir.const_array<[0 : i8, -23 : i8, 33 : i8]
                                                   : !cir.array<i8 x 3>>
      cir.global external @elt_ptr = #cir.global_view<@rgb, [1]> : !cir.ptr<i8>
    ```

    Note, that unlike LLVM IR's gep instruction, CIR doesn't add the leading
    zero index when it's known to be constant zero, e.g. for pointers, i.e. we
    use indexes exactly to access sub elements or for the offset. The leading
    zero index is added later in the lowering.

    Example:
    ```
    struct A {
      int a;
    };

    struct B:  virtual A {
      int b;
    };
    ```
    VTT for B in CIR:
    ```
    cir.global linkonce_odr @_ZTT1B = #cir.const_array<[
              #cir.global_view<@_ZTV1B, [0 : i32, 3 : i32]> : !cir.ptr<!u8i>]>
                   : !cir.array<!cir.ptr<!u8i> x 1>
    ```
    VTT for B in LLVM IR:
    ```
    @_ZTT1B = linkonce_odr global [1 x ptr] [ptr getelementptr inbounds
              ({ [3 x ptr] }, ptr @_ZTV1B, i32 0, i32 0, i32 3)], align 8
    ```
    When the offset into the global cannot be decomposed into structured
    member indices (e.g. offsets into tail padding, bitfields, or virtual
    bases), a raw byte offset can be specified instead. This is lowered to
    a byte-granularity `getelementptr i8`, matching OGCG's approach.

    Some ABI encodings need a raw integral adjustment applied to the
    materialized address bits rather than a byte GEP. In those cases an
    address adjustment can be attached; lowering applies it after any GEP-like
    indexing / byte offset and before casting to the final result type. This
    is used, for example, by Darwin RTTI name pointers that set the sign bit
    to request string-based type_info comparison.

    Example:

    ```
      // Raw byte offset (cannot be decomposed into struct member indices)
      cir.global external @raw_ptr =
        #cir.global_view<@some_struct, byte_offset = 5> : !cir.ptr<!u8i>

      // Raw address-bit adjustment after materializing the symbol address.
      cir.global external @tagged_name =
        #cir.global_view<@_ZTS1A, addr_adjustment = -9223372036854775808 : i64>
          : !cir.ptr<!u8i>
    ```
  }];

  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      "mlir::FlatSymbolRefAttr":$symbol,
      OptionalParameter<"mlir::ArrayAttr">:$indices,
      OptionalParameter<"mlir::IntegerAttr">:$rawByteOffset,
      OptionalParameter<"mlir::IntegerAttr">:$addrAdjustment,
      OptionalParameter<"mlir::DenseI32ArrayAttr">:$inRange,
      DefaultValuedParameter<"bool", "false">:$noCFI,
      DefaultValuedParameter<"bool", "false">:$inbounds);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::FlatSymbolRefAttr":$symbol,
          CArg<"mlir::ArrayAttr", "{}">:$indices),
      [{
      return $_get(type.getContext(), type, symbol, indices,
                   mlir::IntegerAttr{}, mlir::IntegerAttr{},
                   mlir::DenseI32ArrayAttr{}, /*noCFI=*/false,
                   /*inbounds=*/false);
    }]>,
    AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::FlatSymbolRefAttr":$symbol,
          "mlir::ArrayAttr":$indices, "mlir::IntegerAttr":$rawByteOffset),
      [{
      return $_get(type.getContext(), type, symbol, indices, rawByteOffset,
                   mlir::IntegerAttr{}, mlir::DenseI32ArrayAttr{},
                   /*noCFI=*/false,
                   /*inbounds=*/false);
    }]>,
    AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::FlatSymbolRefAttr":$symbol,
          "mlir::IntegerAttr":$addrAdjustment),
      [{
      return $_get(type.getContext(), type, symbol, mlir::ArrayAttr{},
                   mlir::IntegerAttr{}, addrAdjustment,
                   mlir::DenseI32ArrayAttr{}, /*noCFI=*/false,
                   /*inbounds=*/false);
    }]>,
    AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::FlatSymbolRefAttr":$symbol,
          "mlir::ArrayAttr":$indices, "mlir::IntegerAttr":$rawByteOffset,
          "mlir::DenseI32ArrayAttr":$inRange),
      [{
      return $_get(type.getContext(), type, symbol, indices, rawByteOffset,
                   mlir::IntegerAttr{}, inRange, /*noCFI=*/false,
                   /*inbounds=*/false);
    }]>,
    AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::FlatSymbolRefAttr":$symbol,
          "mlir::ArrayAttr":$indices, "mlir::IntegerAttr":$rawByteOffset,
          "mlir::DenseI32ArrayAttr":$inRange, "bool":$inbounds,
          CArg<"mlir::IntegerAttr", "{}">:$addrAdjustment,
          CArg<"bool", "false">:$noCFI),
      [{
      return $_get(type.getContext(), type, symbol, indices, rawByteOffset,
                   addrAdjustment, inRange, noCFI, inbounds);
    }]>,
    AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::FlatSymbolRefAttr":$symbol,
          "mlir::ArrayAttr":$indices, "bool":$inbounds,
          CArg<"bool", "false">:$noCFI),
      [{
      return $_get(type.getContext(), type, symbol, indices,
                   mlir::IntegerAttr{}, mlir::IntegerAttr{},
                   mlir::DenseI32ArrayAttr{}, noCFI, inbounds);
    }]>];

  // let genVerifyDecl = 1;
  // The optional members must be independently skippable. MLIR's declarative
  // positional optional-group parser anchors each `(`,` ...)?` group on the
  // leading `,`, so it cannot skip a middle group and resume at a later one:
  // a printed value that omits a middle optional but emits a later one (e.g.
  // `#cir.global_view<@g, [2 : i32], inbounds = true>`) fails to reparse. A
  // custom parser/printer handles arbitrary present/absent subsets, keying each
  // member on its distinct keyword.
  let hasCustomAssemblyFormat = 1;
}

//===----------------------------------------------------------------------===//
// GlobalViewDiffAttr
//===----------------------------------------------------------------------===//

def CIR_GlobalViewDiffAttr
    : CIR_Attr<"GlobalViewDiff", "global_view_diff", [TypedAttrInterface]> {
  let summary = "Difference of two global addresses as a constant";
  let description = [{
    Represents the constant difference between two global addresses:
    `ptrtoint(lhs) - ptrtoint(rhs)`.

    This is primarily used for ABIs that encode symbol references as offsets
    relative to another global address, such as Itanium relative vtables.
  }];

  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      CIR_GlobalViewAttr:$lhs,
      CIR_GlobalViewAttr:$rhs);

  // qualified() on the operands, and no $type: qualified prints a sub-attribute
  // with its type, so the operand's type survives instead of being dropped and
  // re-parsed as null. $type is left to MLIR's self-type mechanism, which
  // prints it once after the closing `>` where it cannot escape the brackets.
  let genVerifyDecl = 1;
  let assemblyFormat = "`<` qualified($lhs) `,` qualified($rhs) `>`";
}

//===----------------------------------------------------------------------===//
// VTableAttr
//===----------------------------------------------------------------------===//

def CIR_VTableAttr : CIR_Attr<"VTable", "vtable", [TypedAttrInterface]> {
  let summary = "Represents a C++ vtable";
  let description = [{
    Wraps a #cir.const_record containing one or more vtable arrays.

    In most cases, the anonymous record type wrapped by this attribute will
    contain a single array corresponding to the vtable for one class. However,
    in the case of multiple inheritence, the anonymous structure may contain
    multiple arrays, each of which is a vtable.

    Example 1 (single vtable):
    ```mlir
    cir.global linkonce_odr @_ZTV6Mother =
      #cir.vtable<{
        #cir.const_array<[
          #cir.ptr<null> : !cir.ptr<!u8i>,
          #cir.global_view<@_ZTI6Mother> : !cir.ptr<!u8i>,
          #cir.global_view<@_ZN6Mother9MotherFooEv> : !cir.ptr<!u8i>,
          #cir.global_view<@_ZN6Mother10MotherFoo2Ev> : !cir.ptr<!u8i>
        ]> : !cir.array<!cir.ptr<!u8i> x 4>
      }> : !rec_anon_struct1
    ```

    Example 2 (multiple vtables):
    ```mlir
    cir.global linkonce_odr @_ZTV5Child =
      #cir.vtable<{
        #cir.const_array<[
          #cir.ptr<null> : !cir.ptr<!u8i>,
          #cir.global_view<@_ZTI5Child> : !cir.ptr<!u8i>,
          #cir.global_view<@_ZN5Child9MotherFooEv> : !cir.ptr<!u8i>,
          #cir.global_view<@_ZN6Mother10MotherFoo2Ev> : !cir.ptr<!u8i>
        ]> : !cir.array<!cir.ptr<!u8i> x 4>,
        #cir.const_array<[
          #cir.ptr<-8 : i64> : !cir.ptr<!u8i>,
          #cir.global_view<@_ZTI5Child> : !cir.ptr<!u8i>,
          #cir.global_view<@_ZN6Father9FatherFooEv> : !cir.ptr<!u8i>
        ]> : !cir.array<!cir.ptr<!u8i> x 3>
      }> : !rec_anon_struct2
    ```
  }];

  // `data` is a const record with one element, containing an array of
  // vtable information.
  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      "mlir::ArrayAttr":$data);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::ArrayAttr":$data), [{
      return $_get(type.getContext(), type, data);
    }]>];

  let genVerifyDecl = 1;
  let assemblyFormat = [{
    `<` custom<RecordMembers>($data) `>`
  }];
}

//===----------------------------------------------------------------------===//
// DynamicCastInfoAttr
//===----------------------------------------------------------------------===//

def CIR_DynamicCastInfoAttr : CIR_Attr<"DynamicCastInfo", "dyn_cast_info"> {
  let summary = "ABI specific information about a dynamic cast";
  let description = [{
    Provide ABI specific information about a dynamic cast operation.

    The `src_rtti` and the `dest_rtti` parameters give the RTTI of the source
    record type and the destination record type, respectively.

    The `runtime_func` parameter gives the `__dynamic_cast` function which is
    provided by the runtime. The `bad_cast_func` parameter gives the
    `__cxa_bad_cast` function which is also provided by the runtime.

    The `offset_hint` parameter gives the hint value that should be passed to
    the `__dynamic_cast` runtime function.
  }];

  let parameters = (ins CIR_GlobalViewAttr:$src_rtti,
      CIR_GlobalViewAttr:$dest_rtti, "mlir::FlatSymbolRefAttr":$runtime_func,
      "mlir::FlatSymbolRefAttr":$bad_cast_func, CIR_IntAttr:$offset_hint);

  let builders = [AttrBuilderWithInferredContext<
                      (ins "GlobalViewAttr":$src_rtti,
                          "GlobalViewAttr":$dest_rtti,
                          "mlir::FlatSymbolRefAttr":$runtime_func,
                          "mlir::FlatSymbolRefAttr":$bad_cast_func,
                          "IntAttr":$offset_hint),
                      [{
      return $_get(src_rtti.getContext(), src_rtti, dest_rtti, runtime_func,
                   bad_cast_func, offset_hint);
    }]>,
  ];

  let genVerifyDecl = 1;
  let assemblyFormat = [{
    `<`
      struct(qualified($src_rtti),
             qualified($dest_rtti),
             $runtime_func,
             $bad_cast_func,
             qualified($offset_hint))
    `>`
  }];

  let extraClassDeclaration = [{
    /// Get attribute alias name for this attribute.
    std::string getAlias() const;
  }];
}

//===----------------------------------------------------------------------===//
// TargetAddressSpaceAttr
//===----------------------------------------------------------------------===//

def CIR_TargetAddressSpaceAttr
    : CIR_Attr<"TargetAddressSpace", "target_address_space",
               [DeclareAttrInterfaceMethods<MemorySpaceAttrInterface>]> {
  let summary = "Represents a target-specific numeric address space";
  let description = [{
    The TargetAddressSpaceAttr represents a target-specific numeric address space,
    corresponding to the LLVM IR `addressspace` qualifier and the clang
     `address_space` attribute.

    A value of zero represents the default address space. The semantics of non-zero
    address spaces are target-specific.

    Example:
    ```mlir
    // Target-specific numeric address spaces
    !cir.ptr<!s32i, addrspace(target<1>)>
    !cir.ptr<!s32i, addrspace(target<10>)>
    ```
  }];

  let parameters = (ins "unsigned":$value);
  let assemblyFormat = "`<` `target` `<` $value `>` `>`";
}

//===----------------------------------------------------------------------===//
// LangAddressSpaceAttr
//===----------------------------------------------------------------------===//

def CIR_LangAddressSpaceAttr
    : CIR_EnumAttr<CIR_LangAddressSpace, "lang_address_space",
                   [DeclareAttrInterfaceMethods<MemorySpaceAttrInterface>]> {
  let summary = "Represents a language-specific address space";
  let description = [{
    The LangAddressSpaceAttr represents a language-level address space
    (e.g., OpenCL global, local, constant, private, generic).

    Example:
    ```mlir
    !cir.ptr<!s32i, addrspace(offload_global)>
    !cir.ptr<!s32i, addrspace(offload_local)>
    ```
  }];
}

//===----------------------------------------------------------------------===//
// ConstComplexAttr
//===----------------------------------------------------------------------===//

def CIR_ConstComplexAttr
    : CIR_Attr<"ConstComplex", "const_complex", [TypedAttrInterface]> {
  let summary = "An attribute that contains a constant complex value";
  let description = [{
    The `#cir.const_complex` attribute contains a constant value of complex
    number type. The `real` parameter gives the real part of the complex number
    and the `imag` parameter gives the imaginary part of the complex number.

    The `real` and `imag` parameters must both reference the same type and must
    be either IntAttr or FPAttr.

    ```mlir
    %ci = #cir.const_complex<#cir.int<1> : !s32i, #cir.int<2> : !s32i>
        : !cir.complex<!s32i>
    %cf = #cir.const_complex<#cir.fp<1.000000e+00> : !cir.float,
        #cir.fp<2.000000e+00> : !cir.float> : !cir.complex<!cir.float>
    ```
  }];

  let parameters =
      (ins AttributeSelfTypeParameter<"", "cir::ComplexType">:$type,
          CIR_AnyIntOrFloatAttr:$real, CIR_AnyIntOrFloatAttr:$imag);

  let builders = [AttrBuilderWithInferredContext<(ins "mlir::TypedAttr":$real,
                                                     "mlir::TypedAttr":$imag),
                                                 [{
      auto type = cir::ComplexType::get(real.getType());
      return $_get(type.getContext(), type, real, imag);
    }]>,
  ];

  let genVerifyDecl = 1;

  let assemblyFormat = [{
    `<` qualified($real) `,` qualified($imag) `>`
  }];
}

//===----------------------------------------------------------------------===//
// VisibilityAttr
//===----------------------------------------------------------------------===//

def CIR_VisibilityKind
    : CIR_I32EnumAttr<"VisibilityKind", "C/C++ visibility",
                      [I32EnumAttrCase<"Default", 0, "default">,
                       I32EnumAttrCase<"Hidden", 1, "hidden">,
                       I32EnumAttrCase<"Protected", 2, "protected">]> {
  let genSpecializedAttr = 0;
}

def CIR_VisibilityAttr : CIR_EnumAttr<CIR_VisibilityKind, "visibility"> {
  let summary = "Visibility attribute";
  let description = [{
    Visibility attributes.
  }];

  let cppClassName = "VisibilityAttr";

  let skipDefaultBuilders = 1;
  let builders = [AttrBuilder<
      (ins CArg<"VisibilityKind", "cir::VisibilityKind::Default">:$value), [{
      return $_get($_ctxt, value);
    }]>];

  let assemblyFormat = [{
    $value
  }];

  let extraClassDeclaration = [{
    bool isDefault() const { return getValue() == VisibilityKind::Default; };
    bool isHidden() const { return getValue() == VisibilityKind::Hidden; };
    bool isProtected() const { return getValue() == VisibilityKind::Protected; };
  }];
}

//===----------------------------------------------------------------------===//
// GloblCtorAttr
//===----------------------------------------------------------------------===//

class CIR_GlobalCtorDtor<string name, string attrMnemonic>
    : CIR_Attr<"Global"#name, "global_"#attrMnemonic> {
  let parameters = (ins "mlir::StringAttr":$name, "int":$priority,
                        OptionalParameter<"mlir::StringAttr">:$associatedData);

  let skipDefaultBuilders = 1;
  let builders =
      [AttrBuilder<
           (ins "llvm::StringRef":$name, CArg<"int", "65535">:$priority,
                CArg<"mlir::StringAttr", "{}">:$associatedData), [{
      return $_get($_ctxt, mlir::StringAttr::get($_ctxt, name), priority,
                   associatedData);
    }]>,
       AttrBuilderWithInferredContext<
           (ins "mlir::StringAttr":$name, CArg<"int", "65535">:$priority,
                CArg<"mlir::StringAttr", "{}">:$associatedData), [{
      return $_get(name.getContext(), name, priority, associatedData);
    }]>];

  let assemblyFormat = [{
    `<` $name `,` $priority (`,` $associatedData^)? `>`
  }];

  let extraClassDeclaration = [{
    bool isDefaultPriority() const {
      return getPriority() == getDefaultPriority();
    };

    static int getDefaultPriority() {
      return 65535;
    }
  }];
}

def CIR_GlobalCtorAttr : CIR_GlobalCtorDtor<"Ctor", "ctor"> {
  let summary = "Marks a function as a global constructor";
  let description = [{
    Marks the function as a global constructor in the module's constructor list.
    It will be executed before main() is called.
  }];
}

def CIR_GlobalDtorAttr : CIR_GlobalCtorDtor<"Dtor", "dtor"> {
  let summary = "Marks a function as a global destructor";
  let description = [{
      Marks a function as a global destructor in the module dtors list.
      The function will be executed before the module unloading.
  }];
}

//===----------------------------------------------------------------------===//
// StructorDedupAttr
//===----------------------------------------------------------------------===//

def CIR_StructorDedupAttr : CIR_Attr<"StructorDedup", "structor_dedup"> {
  let summary = "Marks a complete-object structor as foldable into its base variant";
  let description = [{
    Attached by CIRGen to a complete-object constructor (C1) or destructor (D1)
    that is semantically identical to its base-object variant (`base`), i.e. the
    class has no virtual bases and `-mconstructor-aliases` is in effect. The
    tagged function is a plain delegating stub whose only effect is to call
    `base` with its own arguments.

    OGCG drops such structors during CodeGen (`StructorCodegen::RAUW`). CIR
    cannot do it there: `CIRGenModule::applyReplacements()` runs before
    CXXABILowering and LoweringPrepare, so the references those passes
    materialize afterwards — vtable initializers, member-pointer and
    ptrauth-signed forms, `__cxa_atexit` registrations, global ctor/dtor
    arrays — would keep pointing at a symbol that no longer exists. CIRGen
    therefore emits the stub and records the intent here; LoweringPrepare
    performs the fold once the module is fully formed.

    Example:
    ```mlir
    cir.func linkonce_odr @_ZN1SC1Ev(!cir.ptr<!rec_S>)
        attributes {cir.structor_dedup = #cir.structor_dedup<@_ZN1SC2Ev>}
    ```
  }];

  let parameters = (ins "mlir::FlatSymbolRefAttr":$base);

  let assemblyFormat = [{ `<` $base `>` }];

  let extraClassDeclaration = [{
    /// Name of the discardable `cir.func` attribute carrying this.
    static llvm::StringRef getAttrName() { return "cir.structor_dedup"; }
  }];
}

//===----------------------------------------------------------------------===//
// CXX SpecialMemberAttr
//===----------------------------------------------------------------------===//

def CIR_CtorKind : CIR_I32EnumAttr<"CtorKind", "CXX Constructor Kind",
                                   [I32EnumAttrCase<"Custom", 0, "custom">,
                                    I32EnumAttrCase<"Default", 1, "default">,
                                    I32EnumAttrCase<"Copy", 2, "copy">,
                                    I32EnumAttrCase<"Move", 3, "move">,
]> {
  let genSpecializedAttr = 0;
}

def CIR_StructorVariant
    : CIR_I32EnumAttr<"StructorVariant", "CXX Structor Variant",
                      [I32EnumAttrCase<"Unknown", 0, "unknown">,
                       I32EnumAttrCase<"Complete", 1, "complete">,
                       I32EnumAttrCase<"Base", 2, "base">,
                       I32EnumAttrCase<"Deleting", 3, "deleting">,
                       I32EnumAttrCase<"Comdat", 4, "comdat">,
                       I32EnumAttrCase<"Closure", 5, "closure">,
]> {
  let genSpecializedAttr = 0;
}

def CIR_CXXCtorAttr : CIR_Attr<"CXXCtor", "cxx_ctor"> {
  let summary = "Marks a function as a C++ constructor";
  let description = [{
    This attribute identifies a C++ constructor and classifies its kind:

    - `custom`: a user-defined constructor
    - `default`: a default constructor
    - `copy`: a copy constructor
    - `move`: a move constructor

    It also records which structor variant the function is -- `complete` (C1),
    `base` (C2), and so on. Itanium emits a separate function per variant, and
    for a class with no virtual bases those variants share one signature, so
    without this the variants of a given constructor are indistinguishable in
    CIR. Consumers that need to swap one structor for another (copy->move in
    `cir-move-opt`) must match variant to variant; guessing calls the wrong
    function.

    Example:
    ```mlir
    #cir.cxx_ctor<!rec_a, copy, complete>
    #cir.cxx_ctor<!rec_b, default, base, trivial>
    ```
  }];

  let parameters = (ins "mlir::Type":$type,
      EnumParameter<CIR_CtorKind>:$ctor_kind,
      EnumParameter<CIR_StructorVariant>:$variant,
      DefaultValuedParameter<"bool", "false">:$is_trivial);

  let builders = [AttrBuilderWithInferredContext<
                      (ins "mlir::Type":$type,
                          CArg<"CtorKind", "cir::CtorKind::Custom">:$ctorKind,
                          CArg<"StructorVariant",
                               "cir::StructorVariant::Unknown">:$variant,
                          CArg<"bool", "false">:$isTrivial),
                      [{
      return $_get(type.getContext(), type, ctorKind, variant, isTrivial);
    }]>,
  ];

  let assemblyFormat = [{
    `<` $type `,` $ctor_kind `,` $variant (`,` `trivial` $is_trivial^)? `>`
  }];
}

def CIR_CXXDtorAttr : CIR_Attr<"CXXDtor", "cxx_dtor"> {
  let summary = "Marks a function as a CXX destructor";
  let description = [{
    This attribute identifies a C++ destructor, and records which structor
    variant it is -- `complete` (D1), `base` (D2), `deleting` (D0). See
    `CIR_CXXCtorAttr` for why the variant has to be carried explicitly.
  }];

  let parameters = (ins "mlir::Type":$type,
      EnumParameter<CIR_StructorVariant>:$variant,
      DefaultValuedParameter<"bool", "false">:$is_trivial);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type,
          CArg<"StructorVariant", "cir::StructorVariant::Unknown">:$variant,
          CArg<"bool", "false">:$isTrivial), [{
      return $_get(type.getContext(), type, variant, isTrivial);
    }]>];

  let assemblyFormat = [{
    `<` $type `,` $variant (`,` `trivial` $is_trivial^)? `>`
  }];
}

def CIR_AssignKind
    : CIR_I32EnumAttr<"AssignKind", "CXX Assignment Operator Kind",
                      [I32EnumAttrCase<"Copy", 0, "copy">,
                       I32EnumAttrCase<"Move", 1, "move">,
]> {
  let genSpecializedAttr = 0;
}

def CIR_CXXAssignAttr : CIR_Attr<"CXXAssign", "cxx_assign"> {
  let summary = "Marks a function as a CXX assignment operator";
  let description = [{
    This attribute identifies a C++ assignment operator and classifies its kind:

    - `copy`: a copy assignment
    - `move`: a move assignment
  }];

  let parameters = (ins "mlir::Type":$type,
      EnumParameter<CIR_AssignKind>:$assign_kind,
      DefaultValuedParameter<"bool", "false">:$is_trivial);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, CArg<"AssignKind">:$assignKind,
          CArg<"bool", "false">:$isTrivial),
      [{
      return $_get(type.getContext(), type, assignKind, isTrivial);
    }]>];

  let assemblyFormat = [{
    `<` $type `,` $assign_kind (`,` `trivial` $is_trivial^)? `>`
  }];
}

def CIR_CXXSpecialMemberAttr
    : AnyAttrOf<[CIR_CXXCtorAttr, CIR_CXXDtorAttr, CIR_CXXAssignAttr]>;

//===----------------------------------------------------------------------===//
// RefcountedMemberAttr
//===----------------------------------------------------------------------===//

def CIR_RefcountFamily
    : CIR_I32EnumAttr<"RefcountFamily", "refcounted smart pointer family",
                      [I32EnumAttrCase<"None", 0, "none">,
                       I32EnumAttrCase<"SharedPtr", 1, "shared_ptr">,
                       I32EnumAttrCase<"IntrusiveRefCntPtr", 2,
                                       "intrusive_ref_cnt_ptr">,
                       I32EnumAttrCase<"ScopedRefptr", 3, "scoped_refptr">,
                       I32EnumAttrCase<"RefPtr", 4, "ref_ptr">,
                       I32EnumAttrCase<"IntrusivePtr", 5, "intrusive_ptr">,
                       I32EnumAttrCase<"RetainRelease", 6, "retain_release">,
]> {
  let genSpecializedAttr = 0;
}

def CIR_RefcountRole
    : CIR_I32EnumAttr<"RefcountRole", "role in refcount elimination",
                      [I32EnumAttrCase<"None", 0, "none">,
                       I32EnumAttrCase<"Copy", 1, "copy">,
                       I32EnumAttrCase<"Move", 2, "move">,
                       I32EnumAttrCase<"Destroy", 3, "destroy">,
                       I32EnumAttrCase<"Observer", 4, "observer">,
                       I32EnumAttrCase<"ConsumeSink", 5, "consume_sink">,
                       I32EnumAttrCase<"CopyAssign", 6, "copy_assign">,
                       I32EnumAttrCase<"MoveAssign", 7, "move_assign">,
                       I32EnumAttrCase<"PureDestroy", 8, "pure_destroy">,
                       I32EnumAttrCase<"Deallocate", 9, "deallocate">,
                       I32EnumAttrCase<"CountObserver", 10, "count_observer">,
                       I32EnumAttrCase<"Retain", 11, "retain">,
                       I32EnumAttrCase<"Release", 12, "release">,
                       I32EnumAttrCase<"MoveOut", 13, "move_out">,
]> {
  let genSpecializedAttr = 0;
}

// Statistics only: what the census counters of cir-refcount-opt classify a
// callee by. Nothing the pass decides reads these.
def CIR_RefcountCensusNone : I32BitEnumCaseNone<"none">;
def CIR_RefcountCensusStd : I32BitEnumCaseBit<"std", 0>;
def CIR_RefcountCensusOwningContainer
    : I32BitEnumCaseBit<"owning_container", 1>;
def CIR_RefcountCensusSinkMethod : I32BitEnumCaseBit<"sink_method", 2>;
def CIR_RefcountCensusContainerEntry : I32BitEnumCaseBit<"container_entry", 3>;
def CIR_RefcountCensusUnregisteredPointerLike
    : I32BitEnumCaseBit<"unregistered_pointer_like", 4>;

def CIR_RefcountCensus
    : I32BitEnumAttr<"RefcountCensus", "refcount-opt census classification",
                     [CIR_RefcountCensusNone, CIR_RefcountCensusStd,
                      CIR_RefcountCensusOwningContainer,
                      CIR_RefcountCensusSinkMethod,
                      CIR_RefcountCensusContainerEntry,
                      CIR_RefcountCensusUnregisteredPointerLike]> {
  let cppNamespace = "::cir";
  let genSpecializedAttr = 0;
}

def CIR_RefcountedMemberAttr
    : CIR_Attr<"RefcountedMember", "refcounted_member"> {
  let summary = "What cir-refcount-opt needs to know about a C++ function";
  let description = [{
    Set by CIRGen on a `cir.func` (definition or declaration) under the
    discardable name `cir.refcounted_member`, from the clang AST, for the
    functions `cir-refcount-opt` cares about. The pass reads this and the
    function's `special_member` attribute and nothing else about a callee, so
    it decides the same way in a TU compile and on a module cir-link merges
    from fat objects, which carry no AST. CIRGen emits it when refcount-opt or
    fat objects are enabled.

    Decision inputs:

    - `family`: the refcounted smart pointer family the function's class
      belongs to (its owner class or one of its auxiliary classes, such as a
      shared_ptr control block), or `none`. For a retain/release runtime
      (`retain_release`), the runtime of a `retain` or `release` function, or of the
      handle class whose member this is. A handle is recognized by structure,
      not by name: its whole state is one pointer (directly, or as its only
      member or base, itself a handle), and its destructor releases it,
      unconditionally or through that member or base. Since every handle's
      destructor releases, its copy constructor must retain once, and a move
      constructor that neither retains nor releases must leave the source
      empty.
    - `role`:
      - `copy`, `move`: the owner class's copy or move constructor, which takes
        or transfers a reference;
      - `destroy`: a destructor that releases a reference (the owner class's,
        or an auxiliary class's);
      - `observer`: a member that only reads the pointer (`operator*`,
        `operator->`, `operator bool`, a conversion to the raw pointer, `get`
        and their library aliases),
        either const or with a body that is one `return` without side
        effects;
      - `count_observer`: a member that observes the number or identity of
        owners (`use_count`, `unique`, `expired`, `owner_before` and their
        library aliases), or creates an owner or weak reference from it;
      - `consume_sink`: a std owning container's element-inserting member
        (`push_back`, `emplace_back`, ...) that takes the element by value or
        by rvalue reference, so it consumes the reference it is given.
      - `copy_assign`, `move_assign`: the owner class's copy or move
        assignment operator;
      - `pure_destroy`: a destructor that runs no code able to observe or
        modify a refcounted object it does not own (std::basic_string's), so
        the aggregate phase of `cir-refcount-opt` may run it while a member
        borrows its source;
      - `deallocate`: a replaceable global `operator delete`, which only
        returns memory.
      - `retain`, `release`: a retain/release runtime's function that takes
        one reference on its pointer argument and returns that argument, or
        drops one (and on the last one runs the object's finalizer, which can
        run any code). Recognized by name, declaring header and signature.
      - `move_out`: a non-const member of a handle, without parameters and
        that cannot throw, returning a handle of the same family by value,
        that neither retains nor releases: what it returns holds the reference
        it takes out of `*this`.

    STATISTICS ONLY -- never a decision input, and safe to be absent:

    - `census`: classification bits the pass's census counters and analysis
      remarks are keyed on: `std` (declared in namespace std, through inline
      namespaces), `owning_container` (a member of a std owning container
      class), `sink_method` (an element-inserting member name),
      `container_entry` (an ownership-taking member of an observed container,
      std or not), `unregistered_pointer_like` (the copy constructor of a
      copyable owning pointer-like class missing from the family registry).
    - `label`: the name the census remarks print (`Class::method`, or the class
      name for `unregistered_pointer_like`).

    Example:
    ```mlir
    #cir.refcounted_member<shared_ptr, copy>
    #cir.refcounted_member<retain_release, release>
    #cir.refcounted_member<none, consume_sink, census = std|owning_container|sink_method|container_entry, label = "vector::push_back">
    #cir.refcounted_member<none, none, census = unregistered_pointer_like, label = "Handle">
    ```
  }];

  let parameters = (ins EnumParameter<CIR_RefcountFamily>:$family,
      EnumParameter<CIR_RefcountRole>:$role,
      CIR_DefaultValuedEnumParameter<CIR_RefcountCensus,
                                     "::cir::RefcountCensus::none">:$census,
      OptionalParameter<"mlir::StringAttr">:$label);

  let assemblyFormat = [{
    `<` $family `,` $role (`,` `census` `=` $census^)? (`,` `label` `=` $label^)? `>`
  }];

  let extraClassDeclaration = [{
    static llvm::StringRef getAttrName() { return "cir.refcounted_member"; }
  }];
}

//===----------------------------------------------------------------------===//
// BitfieldInfoAttr
//===----------------------------------------------------------------------===//

def CIR_BitfieldInfoAttr : CIR_Attr<"BitfieldInfo", "bitfield_info"> {
  let summary = "Represents info for a bit-field member";
  let description = [{
    Holds the following information about bitfields: name, storage type, size
    and position in the storage, and signedness.
    Example:
      Given the following struct with bitfields:
        ```c++
        typedef struct {
          int a : 4;
          int b : 27;
          int c : 17;
          int d : 2;
          int e : 15;
        } S;
        ```

      The CIR representation of the struct `S` might look like:
      ```mlir
        !rec_S = !cir.record<struct "S" packed padded {!u64i, !u16i,
                                                       !cir.array<!u8i x 2>}>
      ```
      And the bitfield info attribute for member `a` would be:
      ```mlir
        #bfi_a = #cir.bitfield_info<name = "a", storage_type = !u64i,
                                    size = 4, offset = 0, is_signed = true>
      ```

      This metadata describes that field `a` is stored in a 64-bit integer,
      is 4 bits wide, starts at offset 0, and is signed.
  }];
  let parameters = (ins "mlir::StringAttr":$name, "mlir::Type":$storage_type,
      "uint64_t":$size, "uint64_t":$offset, "bool":$is_signed);

  let assemblyFormat = [{`<` struct($name,
                                    $storage_type,
                                    $size,
                                    $offset,
                                    $is_signed)
                         `>`
                        }];

  let builders = [AttrBuilder<(ins "llvm::StringRef":$name,
                                  "mlir::Type":$storage_type, "uint64_t":$size,
                                  "uint64_t":$offset, "bool":$is_signed),
                              [{
      return $_get($_ctxt, mlir::StringAttr::get($_ctxt, name), storage_type,
                   size, offset, is_signed);
    }]>];
}

//===----------------------------------------------------------------------===//
// AddressPointAttr
//===----------------------------------------------------------------------===//

def CIR_AddressPointAttr : CIR_Attr<"AddressPoint", "address_point"> {
  let summary = "Address point attribute";

  let description = [{
    Attribute specifying the address point within a C++ virtual table (vtable).

    The `index` (vtable index) parameter identifies which vtable to use within a
    vtable group, while the `offset` (address point index) specifies the offset
    within that vtable where the address begins.

    Example:
    ```mlir
    cir.global linkonce_odr @_ZTV1B = ...
    ...
    %3 = cir.vtable.address_point(@_ZTV1B,
                                  address_point = <index = 0, offset = 2>)
                                 : !cir.vptr
    ```
  }];

  let parameters = (ins "int32_t":$index, "int32_t":$offset);

  let assemblyFormat = [{
    `<` struct($index, $offset) `>`
  }];
}

//===----------------------------------------------------------------------===//
// Class hierarchy attributes
//===----------------------------------------------------------------------===//

def CIR_ClassBaseAttr : CIR_Attr<"ClassBase", "class_base"> {
  let summary = "A direct base of a class in the class hierarchy table";
  let description = [{
    One direct base of a `cir.class_info`: the base's `cir.class_info`
    symbol, the base subobject's offset in the derived class, and whether the
    base is virtual (whose offset is then the one in the complete object of
    the derived class).

    ```mlir
    #cir.class_base<base = @"class:1B", offset = 8>
    #cir.class_base<base = @"class:1V", offset = 16, is_virtual = true>
    ```
  }];

  let parameters = (ins "mlir::FlatSymbolRefAttr":$base, "int64_t":$offset,
      DefaultValuedParameter<"bool", "false">:$is_virtual);

  let assemblyFormat = [{
    `<` struct(params) `>`
  }];
}

def CIR_VTableSlotKind
    : CIR_I32EnumAttr<"VTableSlotKind", "vtable slot kind",
                      [I32EnumAttrCase<"Method", 0, "method">,
                       I32EnumAttrCase<"CompleteDtor", 1, "complete_dtor">,
                       I32EnumAttrCase<"DeletingDtor", 2, "deleting_dtor">,
                       I32EnumAttrCase<"Pure", 3, "pure">,
                       I32EnumAttrCase<"Deleted", 4, "deleted">,
                       I32EnumAttrCase<"Unused", 5, "unused">,
]> {
  let genSpecializedAttr = 0;
}

def CIR_VTableSlotAttr : CIR_Attr<"VTableSlot", "vtable_slot"> {
  let summary = "What one virtual function slot of a vtable holds";
  let description = [{
    The function a virtual call loads from one slot of an address point:
    a method, a complete or deleting destructor, or a thunk that adjusts
    `this` or the return value before reaching one (`is_thunk`). `fn` names
    the function the vtable entry points to and `fn_type` gives the type a
    unit that defines the vtable declares it with. `may_be_absent` marks a
    function every unit that uses it must emit itself (inline, a template
    instantiation, internal), so naming it from a unit that did not emit it
    is not enough. A pure virtual, deleted or unused slot has no function.

    ```mlir
    #cir.vtable_slot<kind = method, fn = @_ZN1B1fEv,
                     fn_type = !cir.func<(!cir.ptr<!rec_B>)>>
    #cir.vtable_slot<kind = pure>
    ```
  }];

  let parameters = (ins EnumParameter<CIR_VTableSlotKind>:$kind,
      OptionalParameter<"mlir::FlatSymbolRefAttr">:$fn,
      OptionalParameter<"mlir::Type">:$fn_type,
      DefaultValuedParameter<"bool", "false">:$is_thunk,
      DefaultValuedParameter<"bool", "false">:$may_be_absent);

  let assemblyFormat = [{
    `<` struct(params) `>`
  }];
}

def CIR_VTableAddressPointAttr
    : CIR_Attr<"VTableAddressPoint", "vtable_address_point"> {
  let summary = "One address point of a class's vtable group";
  let description = [{
    One address point of a class's vtable group: the `cir.class_info` of
    each base subobject it serves (a class and the primary bases that share
    its vtable pointer; the class itself is one of them for its own address
    point), those subobjects' offset in the complete object, the vtable index
    within the group and the address-point index within that vtable (as
    `cir.vtable.address_point` names them), the offset-to-top entry, and the
    function slots that follow the address point. Slot `i` is what a virtual
    call through a pointer to one of those subobjects loads with index `i`.
  }];

  let parameters = (ins "mlir::ArrayAttr":$bases, "int64_t":$offset,
      "int32_t":$vtable_index, "int32_t":$address_point_index,
      "int64_t":$offset_to_top, "mlir::ArrayAttr":$slots);

  let assemblyFormat = [{
    `<` struct(params) `>`
  }];
}

//===----------------------------------------------------------------------===//
// TypeInfoAttr
//===----------------------------------------------------------------------===//

def CIR_TypeInfoAttr : CIR_Attr<"TypeInfo", "typeinfo", [TypedAttrInterface]> {
  let summary = "Represents a typeinfo used for RTTI";
  let description = [{
    The typeinfo data for a given class is stored into an ArrayAttr. The
    layout is determined by the C++ ABI used (clang only implements
    itanium on CIRGen).

    The verifier enforces that the output type is always a `!cir.record`,
    and that the ArrayAttr element types match the equivalent member type
    for the resulting record, i.e, a GlobalViewAttr for symbol reference or
    an IntAttr for flags.

    Example:

    ```
    cir.global "private" external @_ZTVN10__cxxabiv120__si_class_type_infoE
      : !cir.ptr<i32>

    !rec_anon_struct = !cir.record<struct  {!cir.ptr<!u8i>, !cir.ptr<!u8i>,
      !cir.ptr<!u8i>}>

    cir.global constant external @type_info = #cir.typeinfo<{
      #cir.global_view<@_ZTVN10__cxxabiv120__si_class_type_infoE, [2 : i32]>
      : !cir.ptr<!u8i>, #cir.global_view<@_ZTS1B> : !cir.ptr<!u8i>,
      #cir.global_view<@_ZTI1A> : !cir.ptr<!u8i>}> : !rec_anon_struct
    ```
  }];

  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      CIR_IntOrGlobalViewArrayAttr:$data);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::Type":$type, "mlir::ArrayAttr":$data), [{
      return $_get(type.getContext(), type, data);
    }]>];

  // Checks record element types should match the array for every equivalent
  // element type.
  let genVerifyDecl = 1;
  let assemblyFormat = [{
    `<` custom<RecordMembers>($data) `>`
  }];
}
//===----------------------------------------------------------------------===//
// InlineAttr
//===----------------------------------------------------------------------===//

def CIR_InlineKind
    : CIR_I32EnumAttr<"InlineKind", "inlineKind",
                      [I32EnumAttrCase<"NoInline", 1, "no_inline">,
                       I32EnumAttrCase<"AlwaysInline", 2, "always_inline">,
                       I32EnumAttrCase<"InlineHint", 3, "inline_hint">]>;

//===----------------------------------------------------------------------===//
// CatchAllAttr & UnwindAttr
//===----------------------------------------------------------------------===//

// Represents the catch_all region.
def CIR_CatchAllAttr : CIR_UnitAttr<"CatchAll", "all"> {
  let storageType = [{ CatchAllAttr }];
}

// Represents the unwind region where unwind continues or
// the program std::terminate's.
def CIR_UnwindAttr : CIR_UnitAttr<"Unwind", "unwind"> {
  let storageType = [{ CatchUnwind }];
}

//===----------------------------------------------------------------------===//
// CIR_BlockAddrInfoAttr
//===----------------------------------------------------------------------===//

def CIR_BlockAddrInfoAttr : CIR_Attr<"BlockAddrInfo", "block_addr_info"> {
  let summary = "Block Addres attribute";
  let description = [{
    This attribute is used to represent the address of a basic block
    within a function. It combines the symbol reference to a function
    with the name of a label inside that function.
  }];
  let parameters = (ins "mlir::FlatSymbolRefAttr":$func,
      "mlir::StringAttr":$label);

  let assemblyFormat = "`<` $func `,` $label `>`";
  let builders = [AttrBuilder<
      (ins "llvm::StringRef":$func_name, "llvm::StringRef":$label_name), [{
      return $_get($_ctxt, mlir::FlatSymbolRefAttr::get($_ctxt, func_name),
                   mlir::StringAttr::get($_ctxt, label_name));
    }]>];
}

//===----------------------------------------------------------------------===//
// CIR_BlockAddrAttr
//===----------------------------------------------------------------------===//

def CIR_BlockAddrAttr
    : CIR_Attr<"BlockAddr", "block_addr", [TypedAttrInterface]> {
  let summary = "Typed block address constant attribute";
  let description = [{
    Represents the constant address of a label within a function, as a
    typed attribute suitable for use in global initializers.
    Wraps a BlockAddrInfoAttr with a pointer type.
  }];
  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      CIR_BlockAddrInfoAttr:$info);
  // Custom, like GlobalViewDiffAttr: the type goes inside the brackets (after
  // them it escapes the pretty form and bytecode cannot read it back), and the
  // generic spelling's trailing self type has to be checked against it.
  // No $type: MLIR's self-type mechanism prints it once after the closing
  // `>`, where it cannot escape the brackets.
  let assemblyFormat = "`<` $info `>`";
}

//===----------------------------------------------------------------------===//
// CIR_BlockAddrDiffAttr
//===----------------------------------------------------------------------===//

def CIR_BlockAddrDiffAttr
    : CIR_Attr<"BlockAddrDiff", "block_addr_diff", [TypedAttrInterface]> {
  let summary = "Difference of two block addresses as a constant";
  let description = [{
    Represents the constant difference between two label addresses within
    the same function: `&&label1 - &&label2`. This is used with GCC's
    "labels as values" extension for computed goto dispatch tables.

    The result type is an integer type representing the difference.
  }];
  let parameters = (ins AttributeSelfTypeParameter<"">:$type,
      CIR_BlockAddrInfoAttr:$lhs,
      CIR_BlockAddrInfoAttr:$rhs);
  // No $type -- see BlockAddrAttr above.
  let assemblyFormat = "`<` $lhs `,` $rhs `>`";
}

//===----------------------------------------------------------------------===//
// AnnotationAttr
//===----------------------------------------------------------------------===//

def CIR_AnnotationAttr : CIR_Attr<"Annotation", "annotation"> {
  let summary = "Annotation attribute for global variables and functions";
  let description = [{
    Represent C/C++ attribute of annotate in CIR.
    Example C code:
    ```
     int *a __attribute__((annotate("testptr", "21", 12 )));
    ```
    In this example code, the `AnnotationAttr` has annotation name "testptr",
    and arguments "21" and 12 constitutes an `ArrayAttr` type parameter `args`
    for global variable `a`. The `loc` parameter stores the source location
    of the annotated declaration (file + line), used for `@llvm.global.annotations`.
    In CIR, the attribute for above annotation looks like:
    ```
    [#cir.annotation<name = "withargs", args = ["21", 12 : i32], loc = #loc1>]
    ```
  }];

  // The parameter args is empty when there is no arg.
  // loc stores the declaration source location for @llvm.global.annotations
  // line number. Without it, the global's own location would be used, which
  // is wrong when a function is re-declared with an annotation.
  let parameters = (ins "mlir::StringAttr":$name, "mlir::ArrayAttr":$args,
                        OptionalParameter<"mlir::LocationAttr">:$loc);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::StringAttr":$name, CArg<"mlir::ArrayAttr", "{}">:$args,
           CArg<"mlir::LocationAttr", "{}">:$loc), [{
      return $_get(name.getContext(), name, args, loc);
    }]>];

  let assemblyFormat = "`<` struct($name, $args, $loc) `>`";

  let extraClassDeclaration = [{
    bool isNoArgs() const { return getArgs().empty(); };
  }];
}

//===----------------------------------------------------------------------===//
// GlobalAnnotationValuesAttr
//===----------------------------------------------------------------------===//

def CIR_GlobalAnnotationValuesAttr
    : CIR_Attr<"GlobalAnnotationValues", "global_annotations"> {
  let summary = "Array of annotations, each element consists of name of"
                "a global var or func and one of its annotations";
  let description = [{
    This is annotation value array, which holds the annotation
    values for all global variables and functions in a module.
    This array is used to create the initial value of a global annotation
    metadata variable in LLVM IR.
    Example C code:
    ```
    double *a __attribute__((annotate("withargs", "21", 12 )));
    int *b __attribute__((annotate("withargs", "21", 12 )));
    void *c __attribute__((annotate("noargvar")));
    void foo(int i) __attribute__((annotate("noargfunc"))) {}
    ```
    After CIR lowering prepare pass, compiler generates a
    `GlobalAnnotationValuesAttr` like the following:
    ```
    #cir<global_annotations [
      ["a", #cir.annotation<name = "withargs", args = ["21", 12 : i32]>],
      ["b", #cir.annotation<name = "withargs", args = ["21", 12 : i32]>],
      ["c", #cir.annotation<name = "noargvar", args = []>],
      ["foo", #cir.annotation<name = "noargfunc", args = []>]]>
    ```
  }];

  let parameters = (ins "mlir::ArrayAttr":$annotations);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::ArrayAttr":$annotations), [{
      return $_get(annotations.getContext(), annotations);
    }]>];

  let assemblyFormat = [{ $annotations }];

  // Enable verifier.
  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// ExtraFuncAttr
//===----------------------------------------------------------------------===//

def CIR_ExtraFuncAttr : CIR_Attr<"ExtraFuncAttributes", "extra"> {
  let summary = "Represents aggregated attributes for a function";
  let description = [{
    This is a wrapper of attribute dictionary that contains extra attributes of
    a function.
  }];

  let parameters = (ins "mlir::DictionaryAttr":$elements);

  let builders = [AttrBuilderWithInferredContext<
      (ins "mlir::DictionaryAttr":$elements), [{
      return $_get(elements.getContext(), elements);
    }]>];

  let assemblyFormat = [{ `(` $elements `)` }];
}

//===----------------------------------------------------------------------===//
// Unit Function Attributes
//===----------------------------------------------------------------------===//

def CIR_NoThrowAttr : CIR_UnitAttr<"NoThrow", "nothrow"> {
  let storageType = [{ NoThrowAttr }];
}

def CIR_NoReturnAttr : CIR_UnitAttr<"NoReturn", "noreturn"> {
  let storageType = [{ NoReturnAttr }];
}

def CIR_ConvergentAttr : CIR_UnitAttr<"Convergent", "convergent"> {
  let storageType = [{ ConvergentAttr }];
}

def CIR_HotAttr : CIR_UnitAttr<"Hot", "hot"> {
  let storageType = [{ HotAttr }];
}

def CIR_ReturnsTwiceAttr : CIR_UnitAttr<"ReturnsTwice", "returns_twice"> {
  let storageType = [{ ReturnsTwiceAttr }];
}

def CIR_OpenCLKernelAttr : CIR_UnitAttr<"OpenCLKernel", "cl.kernel"> {
  let summary = "OpenCL kernel";
  let description = [{
    Indicate the function is a OpenCL kernel.
  }];
}

def CIR_OpenCLKernelUniformWorkGroupSizeAttr
    : CIR_UnitAttr<"OpenCLKernelUniformWorkGroupSize",
                   "cl.uniform_work_group_size"> {
  let summary = "OpenCL kernel work-group uniformity";
  let description = [{
    In OpenCL v2.0, work groups can either be uniform or non-uniform.
    This attribute is associated with kernels to represent the work group type.
  }];
  let storageType = [{ OpenCLKernelUniformWorkGroupSizeAttr }];
}

//===----------------------------------------------------------------------===//
// OpenCLKernelMetadataAttr
//===----------------------------------------------------------------------===//

def CIR_OpenCLKernelMetadataAttr
    : CIR_Attr<"OpenCLKernelMetadata", "cl.kernel_metadata"> {
  let summary = "OpenCL kernel metadata";
  let description = [{
    Provide the required information of an OpenCL kernel for the SPIR-V backend.
  }];

  let parameters =
      (ins OptionalParameter<"mlir::ArrayAttr">:$work_group_size_hint,
          OptionalParameter<"mlir::ArrayAttr">:$reqd_work_group_size,
          OptionalParameter<"mlir::TypeAttr">:$vec_type_hint,
          OptionalParameter<"std::optional<bool>">:$vec_type_hint_signedness,
          OptionalParameter<"mlir::IntegerAttr">:$intel_reqd_sub_group_size);

  let assemblyFormat = "`<` struct(params) `>`";

  let genVerifyDecl = 1;

  let extraClassDeclaration = [{
    /// Extract the signedness from int or int vector types.
    static std::optional<bool> isSignedHint(mlir::Type vecTypeHint);
  }];

  let extraClassDefinition = [{
    std::optional<bool> $cppClass::isSignedHint(mlir::Type hintQTy) {
      // Only types in CIR carry signedness
      if (!mlir::isa<cir::CIRDialect>(hintQTy.getDialect()))
        return std::nullopt;

      auto hintEltQTy = mlir::dyn_cast<cir::VectorType>(hintQTy);
      auto isCIRSignedIntType = [](mlir::Type t) {
        return mlir::isa<cir::IntType>(t) &&
               mlir::cast<cir::IntType>(t).isSigned();
      };
      return isCIRSignedIntType(hintQTy) ||
              (hintEltQTy && isCIRSignedIntType(hintEltQTy.getElementType()));
    }
  }];
}

//===----------------------------------------------------------------------===//
// OpenCLKernelArgMetadataAttr
//===----------------------------------------------------------------------===//

def CIR_OpenCLKernelArgMetadataAttr
    : CIR_Attr<"OpenCLKernelArgMetadata", "cl.kernel_arg_metadata"> {

  let summary = "OpenCL kernel argument metadata";
  let description = [{
    Provide the required information of an OpenCL kernel argument for the SPIR-V
    backend.

    All parameters are arrays, containing the information of the argument in
    the same order as they appear in the source code.

    The `addr_space` parameter is an array of I32 that provides the address
    space of the argument. It's useful for special types like `image`, which
    have implicit global address space.

    Other parameters are arrays of strings that pass through the information
    from the source code correspondingly.

    All the fields are mandatory except for `name`, which is optional.

    Example:
    ```
    #fn_attr = #cir<extra({cl.kernel_arg_metadata = #cir.cl.kernel_arg_metadata<
      addr_space = [1 : i32],
      access_qual = ["none"],
      type = ["char*"],
      base_type = ["char*"],
      type_qual = [""],
      name = ["in"]
    >})>

    cir.func @kernel(%arg0: !s32i) extra(#fn_attr) {
      cir.return
    }
    ```
  }];

  let parameters = (ins "mlir::ArrayAttr":$addr_space,
      "mlir::ArrayAttr":$access_qual, "mlir::ArrayAttr":$type,
      "mlir::ArrayAttr":$base_type, "mlir::ArrayAttr":$type_qual,
      OptionalParameter<"mlir::ArrayAttr">:$name);

  let assemblyFormat = "`<` struct(params) `>`";

  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// OpenCLVersionAttr
//===----------------------------------------------------------------------===//

def CIR_OpenCLVersionAttr : CIR_Attr<"OpenCLVersion", "cl.version"> {
  let summary = "OpenCL version";
  let parameters = (ins "int32_t":$major, "int32_t":$minor);
  let description = [{
    Represents the version of OpenCL.

    Example:
    ```
    // Module compiled from OpenCL 1.2.
    module attributes {cir.cl.version = #cir.cl.version<1, 2>} {}
    // Module compiled from OpenCL 3.0.
    module attributes {cir.cl.version = #cir.cl.version<3, 0>} {}
    ```
  }];
  let assemblyFormat = "`<` $major `,` $minor `>`";
}

//===----------------------------------------------------------------------===//
// DontCallAttr
//===----------------------------------------------------------------------===//

def CIR_DontCallAttr : CIR_Attr<"DontCall", "dontcall"> {
  let summary = "Indicates a function should not be called";
  let description = [{
    Marks a function as one that should not be called, emitting either an
    error or warning with a custom diagnostic message. This corresponds to
    __attribute__((error("msg"))) and __attribute__((warning("msg"))).
  }];

  let parameters = (ins "mlir::StringAttr":$message, "bool":$is_error);

  let skipDefaultBuilders = 1;
  let builders = [AttrBuilder<
                      (ins "llvm::StringRef":$message, "bool":$is_error), [{
      return $_get($_ctxt, mlir::StringAttr::get($_ctxt, message), is_error);
    }]>,
                  AttrBuilderWithInferredContext<
                      (ins "mlir::StringAttr":$message, "bool":$is_error), [{
      return $_get(message.getContext(), message, is_error);
    }]>];

  let assemblyFormat = "`<` $message `,` $is_error `>`";
}

//===----------------------------------------------------------------------===//
// UWTableAttr
//===----------------------------------------------------------------------===//

def CIR_UWTableKind : CIR_I32EnumAttr<"UWTableKind", "Unwind table kind",
                                      [I32EnumAttrCase<"None", 0, "none">,
                                       I32EnumAttrCase<"Sync", 1, "sync">,
                                       I32EnumAttrCase<"Async", 2, "async">]> {
  let genSpecializedAttr = 0;
}

def CIR_UWTableAttr : CIR_EnumAttr<CIR_UWTableKind, "uwtable"> {
  let summary = "Unwind table kind attribute";
  let description = [{
    The kind of unwind tables to generate for a function.
    - None: No unwind tables
    - Sync: Synchronous unwind tables (default)
    - Async: Asynchronous unwind tables (for async exception handling)
  }];
  let cppClassName = "UWTableAttr";
}

//===----------------------------------------------------------------------===//
// CmpThreeWayInfoAttr
//===----------------------------------------------------------------------===//

def CIR_CmpOrdering
    : CIR_I32EnumAttr<"CmpOrdering", "three-way comparison ordering kind",
                      [I32EnumAttrCase<"Strong", 0, "strong">,
                       I32EnumAttrCase<"Partial", 1, "partial">]> {
  let genSpecializedAttr = 0;
}

def CIR_CmpThreeWayInfoAttr : CIR_Attr<"CmpThreeWayInfo", "cmp3way_info"> {
  let summary = "Holds information about a three-way comparison operation";
  let description = [{
    The `#cmp3way_info` attribute contains information about a three-way
    comparison operation `cir.cmp3way`.

    The `ordering` parameter gives the ordering kind of the three-way comparison
    operation. It may be either strong ordering or partial ordering.

    Given the two input operands of the three-way comparison operation `lhs` and
    `rhs`, the `lt`, `eq`, `gt`, and `unordered` parameters gives the result
    value that should be produced by the three-way comparison operation when the
    ordering between `lhs` and `rhs` is `lhs < rhs`, `lhs == rhs`, `lhs > rhs`,
    or neither, respectively.
  }];

  let parameters = (ins EnumParameter<CIR_CmpOrdering>:$ordering, "int64_t":$lt,
      "int64_t":$eq, "int64_t":$gt,
      OptionalParameter<"std::optional<int64_t>">:$unordered);

  let builders = [AttrBuilder<(ins "int64_t":$lt, "int64_t":$eq, "int64_t":$gt),
                              [{
      return $_get($_ctxt, CmpOrdering::Strong, lt, eq, gt, std::nullopt);
    }]>,
                  AttrBuilder<(ins "int64_t":$lt, "int64_t":$eq, "int64_t":$gt,
                                  "int64_t":$unordered),
                              [{
      return $_get($_ctxt, CmpOrdering::Partial, lt, eq, gt, unordered);
    }]>,
  ];

  let extraClassDeclaration = [{
    /// Get attribute alias name for this attribute.
    std::string getAlias() const;
  }];

  let assemblyFormat = [{
    `<`
      $ordering `,`
      `lt` `=` $lt `,`
      `eq` `=` $eq `,`
      `gt` `=` $gt
      (`,` `unordered` `=` $unordered^)?
    `>`
  }];

  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// InlinedFunctionAttr
//===----------------------------------------------------------------------===//

def CIR_InlinedFunctionAttr : CIR_Attr<"InlinedFunction", "inlined_function"> {
  let summary = "The function a frame of inlined code belongs to";
  let description = [{
    The CIR inliner fuses this attribute into the callee frame of the
    CallSiteLoc each inlined operation's location becomes, naming the callee
    and where it is defined. That is all an inline frame needs in debug info,
    and the callee itself may be gone by then: lowering builds the callee's
    DISubprogram from it.

    `key_instructions` says that cir-link marked the callee as coming from a
    unit compiled with key instructions, so its locations can carry atom
    groups and its DISubprogram must enable them.

    ```mlir
    loc(callsite(fused<#cir.inlined_function<@_Z4getti, loc("a.h":3:1)>>[
                   loc("a.h":3:22)] at loc("a.cpp":10:5)))
    ```
  }];

  let parameters = (ins "mlir::FlatSymbolRefAttr":$callee,
                        "mlir::LocationAttr":$calleeLoc,
                        DefaultValuedParameter<"bool", "false">:$keyInstructions);
  let builders = [
    AttrBuilder<(ins "mlir::FlatSymbolRefAttr":$callee,
                     "mlir::LocationAttr":$calleeLoc), [{
      return $_get($_ctxt, callee, calleeLoc, false);
    }]>
  ];
  let assemblyFormat = [{
    `<` $callee `,` $calleeLoc (`,` `key_instructions` `=` $keyInstructions^)?
    `>`
  }];
}

//===----------------------------------------------------------------------===//
// CUDAKernelNameAttr
//===----------------------------------------------------------------------===//

def CIR_CUDAKernelNameAttr : CIR_Attr<"CUDAKernelName", "cu.kernel_name"> {
  let summary = "Device-side function name for this stub.";
  let description = [{
    This attribute is attached to function definitions and records the
    mangled name of the kernel function used on the device.

    In CUDA, global functions (kernels) are processed differently for host
    and device. On host, Clang generates device stubs; on device, they are
    treated as normal functions. As they probably have different mangled
    names, we must record the corresponding device-side name for a stub.
  }];

  let parameters = (ins StringRefParameter<"">:$kernel_name);
  let assemblyFormat = "`<` $kernel_name `>`";
}

//===----------------------------------------------------------------------===//
// CUDAShadowNameAttr
//===----------------------------------------------------------------------===//

def CIR_CUDAShadowNameAttr : CIR_Attr<"CUDAShadowName", "cu.shadow_name"> {
  let summary = "Device-side global variable name for this shadow.";
  let description = [{
    This attribute is attached to global variable definitions and records the
    mangled name of the global variable used on the device.

    In CUDA, __device__, __constant__ and __shared__ variables, as well as
    surface and texture variables, will generate a shadow symbol on host.
    We must preserve the correspondence in order to generate registration
    functions.
  }];

  let parameters = (ins StringRefParameter<"">:$device_side_name);
  let assemblyFormat = "`<` $device_side_name `>`";
}

//===----------------------------------------------------------------------===//
// CUDAExternallyInitializedAttr
//===----------------------------------------------------------------------===//

def CIR_CUDAExternallyInitializedAttr
    : CIR_Attr<"CUDAExternallyInitialized", "cu.externally_initialized"> {
  let summary = "The marked variable is externally initialized.";
  let description = [{
    CUDA __device__ and __constant__ variables, along with surface and
    textures, might be initialized by host, hence "externally initialized".
    Therefore they must be emitted even if they are not referenced.

    The attribute corresponds to the attribute on LLVM with the same name.
  }];
}

//===----------------------------------------------------------------------===//
// CUDABinaryHandleAttr
//===----------------------------------------------------------------------===//

def CIR_CUDABinaryHandleAttr
    : CIR_Attr<"CUDABinaryHandle", "cu.binary_handle"> {
  let summary = "Fat binary handle for device code.";
  let description = [{
    This attribute is attached to the ModuleOp and records the binary file
    name passed to host.

    CUDA first compiles device-side code into a fat binary file. The file
    name is then passed into host-side code, which is used to create a handle
    and then generate various registration functions.
  }];

  let parameters = (ins StringRefParameter<"">:$name);
  let assemblyFormat = "`<` $name `>`";
}

//===----------------------------------------------------------------------===//
// CUDAVarRegistrationInfoAttr
//===----------------------------------------------------------------------===//

def CIR_CUDADeviceVarKind : I32EnumAttr<"CUDADeviceVarKind",
    "CUDA device variable kind", [
  I32EnumAttrCase<"Variable", 0>,
  I32EnumAttrCase<"Surface", 1>,
  I32EnumAttrCase<"Texture", 2>,
]> {
  let cppNamespace = "::cir";
}

def CIR_CUDAVarRegistrationInfoAttr
    : CIR_Attr<"CUDAVarRegistrationInfo", "cu.var_registration"> {
  let summary = "Device variable registration flags.";
  let parameters = (ins
    "CUDADeviceVarKind":$kind,
    "bool":$isExtern,
    "bool":$isConstant,
    "bool":$isManaged,
    // Surface/texture kind the builtin template was instantiated with, and
    // whether a texture reads normalized coordinates. Both are meaningless
    // for a plain device variable.
    "int":$surfTexType,
    "bool":$isNormalized
  );

  let hasCustomAssemblyFormat = 1;
}

include "clang/CIR/Dialect/IR/CIRTBAAAttrs.td"

//===----------------------------------------------------------------------===//
// AST Wrappers
//===----------------------------------------------------------------------===//

class CIR_AST<string name, string prefix, list<Trait> traits = []>
    : CIR_Attr<!strconcat("AST", name), !strconcat(prefix, ".ast"), traits> {
  string clang_name = !strconcat("const clang::", name, " *");

  let summary = !strconcat("Wraps a '", clang_name, "' AST node.");
  let description = [{
    Operations optionally refer to this node, they could be available depending
    on the CIR lowering stage. Whether it's attached to the appropriated
    CIR operation is delegated to the operation verifier.

    This always implies a non-null AST reference, and that is **enforced**:
    `verify` rejects a null payload, so the interface accessors in
    `ASTAttrInterfaces.td` may dereference `getAst()` unconditionally.

    The payload is a raw `clang::Decl *` / `clang::Expr *`, which lives only as
    long as the `ASTContext` that owns it -- that is, only inside the `cc1`
    invocation that built the module. It therefore cannot be serialized, and
    `parse` does not try: it **rejects** the attribute outright rather than
    manufacturing one with a null payload, which would hand every consumer a
    booby-trapped object that dereferences to nothing.

    The consequence is deliberate: an attribute of this kind cannot be written
    down in CIR text. A pass that needs an AST fact after deserialization needs
    that fact carried *in the IR*, not behind a pointer.
  }];

  let parameters = (ins clang_name:$ast);

  // Printing and parsing available in CIRDialect.cpp
  let hasCustomAssemblyFormat = 1;

  // Enable verifier.
  let genVerifyDecl = 1;

  let extraClassDefinition = [{
    ::mlir::Attribute $cppClass::parse(::mlir::AsmParser &parser,
                                       ::mlir::Type type) {
      // The payload is a pointer into an ASTContext and cannot be rebuilt from
      // text. Returning an attribute with a null payload would satisfy the
      // parser and violate this attribute's own invariant, leaving every
      // consumer to dereference nothing -- so refuse instead.
      parser.emitError(parser.getCurrentLocation())
          << "'" << getMnemonic()
          << "' cannot be parsed: it wraps a clang AST node, which exists only "
             "inside the cc1 invocation that produced the module and is not "
             "serialized";
      return {};
    }

    void $cppClass::print(::mlir::AsmPrinter &printer) const {
    }

    ::mlir::LogicalResult $cppClass::verify(
      ::llvm::function_ref<::mlir::InFlightDiagnostic()> emitError,
      decltype(std::declval<$cppClass>().getAst()) ast) {
      if (!ast)
        return emitError() << "AST reference must not be null";
      return ::mlir::success();
    }
  }];
}

def CIR_ASTFunctionDeclAttr : CIR_AST<"FunctionDecl", "function.decl", [
  ASTFunctionDeclInterface
]>;

def CIR_ASTCXXMethodDeclAttr : CIR_AST<"CXXMethodDecl", "cxxmethod.decl", [
  ASTCXXMethodDeclInterface
]>;

def CIR_ASTCXXConstructorDeclAttr
  : CIR_AST<"CXXConstructorDecl", "cxxconstructor.decl", [
    ASTCXXConstructorDeclInterface
  ]>;

def CIR_ASTCXXConversionDeclAttr
  : CIR_AST<"CXXConversionDecl", "cxxconversion.decl", [
    ASTCXXConversionDeclInterface
  ]>;

def CIR_ASTCXXDestructorDeclAttr
  : CIR_AST<"CXXDestructorDecl", "cxxdestructor.decl", [
    ASTCXXDestructorDeclInterface
  ]>;

def CIR_ASTRecordDeclAttr : CIR_AST<"RecordDecl", "record.decl", [
  ASTRecordDeclInterface
]>;

def CIR_ASTVarDeclAttr : CIR_AST<"VarDecl", "var.decl", [
  ASTDeclaratorDeclInterface
]>;

def CIR_ASTCallExprAttr : CIR_AST<"CallExpr", "call.expr", [
  ASTCallExprInterface
]>;

#endif // CLANG_CIR_DIALECT_IR_CIRATTRS_TD
