//===- CIRTypes.td - CIR dialect types ---------------------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// This file declares the CIR dialect types.
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_IR_CIRTYPES_TD
#define CLANG_CIR_DIALECT_IR_CIRTYPES_TD

include "clang/CIR/Dialect/IR/CIRDialect.td"
include "clang/CIR/Dialect/IR/CIREnumAttr.td"
include "clang/CIR/Dialect/IR/CIRTypeConstraints.td"
include "clang/CIR/Interfaces/ASTAttrInterfaces.td"
include "clang/CIR/Interfaces/CIRTypeInterfaces.td"
include "mlir/Dialect/Ptr/IR/MemorySpaceInterfaces.td"
include "mlir/Interfaces/DataLayoutInterfaces.td"
include "mlir/Interfaces/MemorySlotInterfaces.td"
include "mlir/IR/AttrTypeBase.td"
include "mlir/IR/EnumAttr.td"

//===----------------------------------------------------------------------===//
// CIR Types
//===----------------------------------------------------------------------===//

class CIR_Type<string name, string typeMnemonic, list<Trait> traits = [],
               string baseCppClass = "::mlir::Type">
    : TypeDef<CIR_Dialect, name, traits, baseCppClass> {
  let mnemonic = typeMnemonic;
}

//===----------------------------------------------------------------------===//
// IntType
//===----------------------------------------------------------------------===//

def CIR_IntType : CIR_Type<"Int", "int", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_SizedTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_IntTypeInterface>,
]> {
  let summary = "Integer type with arbitrary precision up to a fixed limit";
  let description = [{
    CIR type that represents integer types with arbitrary precision, including
    standard integral types such as `int` and `long`, extended integral types
    such as `__int128`, and arbitrary width types such as `_BitInt(n)`.

    Those integer types that are directly available in C/C++ standard are called
    fundamental integer types. Said types are: `signed char`, `short`, `int`,
    `long`, `long long`, and their unsigned variations.
  }];
  let parameters = (ins "unsigned":$width, "bool":$isSigned);
  let hasCustomAssemblyFormat = 1;
  let extraClassDeclaration = [{
    /// Return true if this is a signed integer type.
    bool isSigned() const { return getIsSigned(); }
    /// Return true if this is an unsigned integer type.
    bool isUnsigned() const { return !getIsSigned(); }
    /// Return type alias.
    std::string getAlias() const {
      return (isSigned() ? 's' : 'u') + std::to_string(getWidth()) + 'i';
    }
    /// Return true if this is a fundamental integer type (i.e. signed or
    /// unsigned integer types whose bit width is 8, 16, 32, or 64).
    bool isFundamental() const {
      return isFundamentalIntType(*this);
    }
    bool isSignedFundamental() const {
      return isFundamentalSIntType(*this);
    }
    bool isUnsignedFundamental() const {
      return isFundamentalUIntType(*this);
    }

    /// Returns a minimum bitwidth of cir::IntType
    static unsigned minBitwidth() { return 1; }
    /// Returns a maximum bitwidth of cir::IntType
    /// Matches LLVM's IntegerType::MAX_INT_BITS (1 << 23).
    static unsigned maxBitwidth() { return 8388608; }
  }];
  let genVerifyDecl = 1;
}

//===----------------------------------------------------------------------===//
// FloatType
//===----------------------------------------------------------------------===//

class CIR_FloatType<string name, string mnemonic> : CIR_Type<name, mnemonic, [
  DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
  DeclareTypeInterfaceMethods<CIR_FPTypeInterface>,
  DeclareTypeInterfaceMethods<CIR_SizedTypeInterface>
]>;

def CIR_Single : CIR_FloatType<"Single", "float"> {
  let summary = "CIR single-precision 32-bit float type";
  let description = [{
    A 32-bit floating-point type whose format is IEEE-754 `binary32`.  It
    represents the types `float`, `_Float32`, and `std::float32_t` in C and C++.
  }];
}

def CIR_Double : CIR_FloatType<"Double", "double"> {
  let summary = "CIR double-precision 64-bit float type";
  let description = [{
    A 64-bit floating-point type whose format is IEEE-754 `binary64`. It
    represents the types `double', '_Float64`, `std::float64_t`, and `_Float32x`
    in C and C++.  This is the underlying type for `long double` on some
    platforms, including Windows.
  }];
}

def CIR_FP16 : CIR_FloatType<"FP16", "f16"> {
  let summary = "CIR half-precision 16-bit float type";
  let description = [{
    A 16-bit floating-point type whose format is IEEE-754 `binary16`. It
    represents the types '_Float16` and `std::float16_t` in C and C++.
  }];
}

def CIR_BFloat16 : CIR_FloatType<"BF16", "bf16"> {
  let summary = "CIR bfloat16 16-bit float type";
  let description = [{
    A 16-bit floating-point type in the bfloat16 format, which is the same as
    IEEE `binary32` except that the lower 16 bits of the mantissa are missing.
    It represents the type `std::bfloat16_t` in C++, also spelled `__bf16` in
    some implementations.
  }];
}

def CIR_FP80 : CIR_FloatType<"FP80", "f80"> {
  let summary = "CIR x87 80-bit float type";
  let description = [{
    An 80-bit floating-point type in the x87 extended precision format.  The
    size and alignment of the type are both 128 bits, even though only 80 of
    those bits are used.  This is the underlying type for `long double` on Linux
    x86 platforms, and it is available as an extension in some implementations.
  }];
}

def CIR_FP128 : CIR_FloatType<"FP128", "f128"> {
  let summary = "CIR quad-precision 128-bit float type";
  let description = [{
    A 128-bit floating-point type whose format is IEEE-754 `binary128`. It
    represents the types `_Float128` and `std::float128_t` in C and C++, and the
    extension `__float128` in some implementations.  This is the underlying type
    for `long double` on some platforms including Linux Arm.
  }];
}

def CIR_LongDouble : CIR_FloatType<"LongDouble", "long_double"> {
  let summary = "CIR float type for `long double`";
  let description = [{
    A floating-point type that represents the `long double` type in C and C++.

    The underlying floating-point format of a `long double` value depends on the
    target platform and the implementation. The `underlying` parameter specifies
    the CIR floating-point type that corresponds to this format. Underlying
    types of IEEE 64-bit, IEEE 128-bit, x87 80-bit, and IBM's double-double
    format are all in use.
  }];

  let parameters = (ins AnyTypeOf<[CIR_Double, CIR_FP80, CIR_FP128],
    "expects !cir.double, !cir.fp80 or !cir.fp128">:$underlying);

  let assemblyFormat = [{
    `<` $underlying `>`
  }];
}

//===----------------------------------------------------------------------===//
// ComplexType
//===----------------------------------------------------------------------===//

def CIR_ComplexType : CIR_Type<"Complex", "complex", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_SizedTypeInterface>
]> {
  let summary = "CIR complex type";
  let description = [{
    CIR type that represents a C complex number. `cir.complex` models the C type
    `T _Complex`.

    `cir.complex` type is not directly mapped to `std::complex`.

    The type models complex values, per C99 6.2.5p11. It supports the C99
    complex float types as well as the GCC integer complex extensions.

    The parameter `elementType` gives the type of the real and imaginary part of
    the complex number. `elementType` must be either a CIR integer type or a CIR
    floating-point type.

    ```mlir
    !cir.complex<!s32i>
    !cir.complex<!cir.float>
    ```
  }];

  let parameters = (ins CIR_AnyIntOrFloatType:$elementType);

  let builders = [
    TypeBuilderWithInferredContext<(ins "mlir::Type":$elementType), [{
      return $_get(elementType.getContext(), elementType);
    }]>,
  ];

  let assemblyFormat = [{
    `<` $elementType `>`
  }];

  let extraClassDeclaration = [{
    bool isFloatingPointComplex() const {
      return isAnyFloatingPointType(getElementType());
    }

    bool isIntegerComplex() const {
      return mlir::isa<cir::IntType>(getElementType());
    }
  }];
}

//===----------------------------------------------------------------------===//
// PointerType
//===----------------------------------------------------------------------===//

def CIR_PointerType : CIR_Type<"Pointer", "ptr", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_SizedTypeInterface>
]> {
  let summary = "CIR pointer type";
  let description = [{
    The `!cir.ptr` type is a typed pointer type. It is used to represent
    pointers to objects in C/C++. The type of the pointed-to object is given by
    the `pointee` parameter. The `addrSpace` parameter is an optional address
    space attribute that specifies the address space of the pointer. If not
    specified, the pointer is assumed to be in the default address space.

    The `!cir.ptr` type can point to any type, including fundamental types,
    records, arrays, vectors, functions, and other pointers. It can also point
    to incomplete types, such as incomplete records.

    Examples:

    ```mlir
    !cir.ptr<!cir.int<u, 8>>
    !cir.ptr<!cir.float>
    !cir.ptr<!cir.record<struct "MyStruct">>
    !cir.ptr<!cir.int<u, 8>, target_address_space(1)>
    !cir.ptr<!cir.record<struct "MyStruct">, target_address_space(5)>
    ```
  }];

  let parameters = (ins
    "mlir::Type":$pointee,
    OptionalParameter<
        "mlir::ptr::MemorySpaceAttrInterface">:$addrSpace
  );

  let skipDefaultBuilders = 1;
  let genVerifyDecl = 1;
  let builders = [
    TypeBuilderWithInferredContext<(ins
      "mlir::Type":$pointee,
       CArg<"mlir::ptr::MemorySpaceAttrInterface", "nullptr">:$addrSpace), [{
        return $_get(pointee.getContext(), pointee, addrSpace);
    }]>,
    TypeBuilder<(ins
      "mlir::Type":$pointee,
      CArg<"mlir::ptr::MemorySpaceAttrInterface", "nullptr">:$addrSpace), [{
        return $_get($_ctxt, pointee, addrSpace);
    }]>
  ];

  let assemblyFormat = [{
    `<`
      $pointee
      ( `,` ` ` custom<AddressSpaceValue>($addrSpace)^ )?
    `>`
  }];

  let extraClassDeclaration = [{
    template <typename ...Types>
    bool isPtrTo() const {
      return mlir::isa< Types... >(getPointee());
    }

    bool isVoidPtr() const {
      return isPtrTo<cir::VoidType>();
    }

    template <typename ...Types>
    bool isPtrToPtrTo() const {
      if (auto ptrType = mlir::dyn_cast<cir::PointerType>(getPointee()))
        return ptrType.isPtrTo<Types...>();
      return false;
    }

    bool isPtrTo(mlir::Type type) const {
      return getPointee() == type;
    }

    bool isPtrToPtrTo(mlir::Type type) const {
      if (auto ptrType = mlir::dyn_cast<cir::PointerType>(getPointee()))
        return ptrType.isPtrTo(type);
      return false;
    }
  }];
}

//===----------------------------------------------------------------------===//
// CIR_DataMemberType
//===----------------------------------------------------------------------===//

def CIR_DataMemberType : CIR_Type<"DataMember", "data_member",
    [DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
     DeclareTypeInterfaceMethods<CIR_SizedTypeInterface>]
> {
  let summary = "CIR type that represents a pointer-to-data-member in C++";
  let description = [{
    `cir.data_member` models a pointer-to-data-member in C++. Values of this
    type are essentially offsets of the pointed-to member within one of its
    containing record.
  }];

  let parameters = (ins "mlir::Type":$member_ty,
                        "cir::RecordType":$class_ty);

  let builders = [
    TypeBuilderWithInferredContext<(ins
      "mlir::Type":$member_ty, "cir::RecordType":$class_ty
    ), [{
      return $_get(member_ty.getContext(), member_ty, class_ty);
    }]>,
  ];

  let assemblyFormat = [{
    `<` $member_ty `in` $class_ty `>`
  }];
}

//===----------------------------------------------------------------------===//
// CIR_VPtrType
//===----------------------------------------------------------------------===//

def CIR_VPtrType : CIR_Type<"VPtr", "vptr", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>
]> {
  let summary = "CIR type that is used for the vptr member of C++ objects";
  let description = [{
    `cir.vptr` is a special type used as the type for the vptr member of a C++
    object. This avoids using arbitrary pointer types to declare vptr values
    and allows stronger type-based checking for operations that use or provide
    access to the vptr.

    This type will be the element type of the 'vptr' member of structures that
    require a vtable pointer. The `cir.vtable.address_point` operation returns
    this type. The `cir.vtable.get_vptr` operations returns a pointer to this
    type. This pointer may be passed to the `cir.vtable.get_virtual_fn_addr`
    operation to get the address of a virtual function pointer.

    The pointer may also be cast to other pointer types in order to perform
    pointer arithmetic based on information encoded in the AST layout to get
    the offset from a pointer to a dynamic object to the base object pointer,
    the base object offset value from the vtable, or the type information
    entry for an object.
    TODO: We should have special operations to do that too.
  }];
}

//===----------------------------------------------------------------------===//
// BoolType
//===----------------------------------------------------------------------===//

def CIR_BoolType : CIR_Type<"Bool", "bool", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_SizedTypeInterface>
]> {
  let summary = "CIR bool type";
  let description = [{
    `!cir.bool` represents C++ bool type.
  }];
}

//===----------------------------------------------------------------------===//
// ArrayType
//===----------------------------------------------------------------------===//

def CIR_ArrayType : CIR_Type<"Array", "array", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_SizedTypeInterface, ["isSized"]>,
    DeclareTypeInterfaceMethods<DestructurableTypeInterface>,
]> {
  let summary = "CIR array type";
  let description = [{
    `!cir.array` represents C/C++ constant arrays.
  }];

  let parameters = (ins "mlir::Type":$elementType, "uint64_t":$size);

  let builders = [
    TypeBuilderWithInferredContext<(ins
      "mlir::Type":$elementType, "uint64_t":$size
    ), [{
        return $_get(elementType.getContext(), elementType, size);
    }]>,
  ];

  let assemblyFormat = [{
    `<` $elementType `x` $size `>`
  }];

  let extraClassDefinition = [{
    bool $cppClass::isSized() const {
      return ::cir::isSized(getElementType());
    }
  }];
}

//===----------------------------------------------------------------------===//
// VectorType (fixed size)
//===----------------------------------------------------------------------===//

def CIR_VectorType : CIR_Type<"Vector", "vector", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_SizedTypeInterface, ["isSized"]>,
]> {
  let summary = "CIR vector type";
  let description = [{
    The `!cir.vector` type represents a one-dimensional vector.
    It takes the element type, the number of elements, an optional scalability
    flag (defaults to `false`), and an optional SVE-fixed-length flag (defaults
    to `false`).

    Syntax:

    ```mlir
    vector-type ::= !cir.vector<size x element-type>
    size ::= (decimal-literal | `[` decimal-literal `]`)
    element-type ::= float-type | integer-type | pointer-type
    ```

    The `element-type` must be a scalar CIR type. Zero-sized vectors are not
    allowed. The `size` must be a positive integer.

    Examples:

    ```mlir
    !cir.vector<4 x !cir.int<u, 8>>
    !cir.vector<2 x !cir.float>
    ```

    Scalable vectors are indicated by enclosing size in square brackets.

    Example:
    ```mlir
    !cir.vector<[4] x !cir.int<u, 8>>
    ```

    SVE fixed-length vectors (from `arm_sve_vector_bits`) are indicated by a
    trailing `, sve_fixed` keyword. These are fixed-length vectors in memory
    but must be coerced to their scalable equivalents for ABI purposes (PST
    classification).

    Example:
    ```mlir
    !cir.vector<4 x !cir.float, sve_fixed>
    ```
  }];

  let parameters = (ins
    CIR_VectorElementType:$element_type,
    "uint64_t":$size,
    OptionalParameter<"bool">:$is_scalable,
    OptionalParameter<"bool">:$is_sve_fixed_length
  );

  let builders = [
    TypeBuilderWithInferredContext<(ins
      "mlir::Type":$element_type, "uint64_t":$size, CArg<"bool",
      "false">:$is_scalable, CArg<"bool", "false">:$is_sve_fixed_length
    ), [{
        return $_get(element_type.getContext(), element_type, size, is_scalable,
                     is_sve_fixed_length);
    }]>,
  ];

  let extraClassDefinition = [{
    bool $cppClass::isSized() const {
      return ::cir::isSized(getElementType());
    }
  }];

  let genVerifyDecl = 1;
  let skipDefaultBuilders = 1;
  let hasCustomAssemblyFormat = 1;
}

//===----------------------------------------------------------------------===//
// FuncType
//===----------------------------------------------------------------------===//

def CIR_FuncType : CIR_Type<"Func", "func"> {
  let summary = "CIR function type";
  let description = [{
    The `!cir.func` is a function type. It consists of an optional return type,
    a list of parameter types and can optionally be variadic.

    Example:

    ```mlir
    !cir.func<()>
    !cir.func<() -> bool>
    !cir.func<(!s8i, !s8i)>
    !cir.func<(!s8i, !s8i) -> !s32i>
    !cir.func<(!s32i, ...) -> !s32i>
    ```
  }];

  let parameters = (ins ArrayRefParameter<"mlir::Type">:$inputs,
                        OptionalParameter<"mlir::Type">:$optionalReturnType,
                        "bool":$varArg);
  // Use a custom parser to handle argument types with variadic elipsis.
  let assemblyFormat = [{
    `<` custom<FuncTypeParams>($inputs, $varArg)  (`->` $optionalReturnType^)? `>`
  }];

  let builders = [
    // Create a FuncType, converting the return type from C-style to
    // MLIR-style.  If the given return type is `cir::VoidType`, ignore it
    // and create the FuncType with no return type, which is how MLIR
    // represents function types.
    //
    // A null return type is already that MLIR-style spelling of void, so it
    // has to be accepted rather than dereferenced: generic walks over the
    // type -- AttrTypeReplacer, for one -- round-trip a void function type
    // back through this builder with the return type they were given.
    TypeBuilderWithInferredContext<(ins
      "llvm::ArrayRef<mlir::Type>":$inputs, "mlir::Type":$returnType,
      CArg<"bool", "false">:$isVarArg), [{
        bool isVoid = !returnType || mlir::isa<cir::VoidType>(returnType);
        assert((returnType || !inputs.empty()) &&
               "cannot infer a context from a void function type with no "
               "inputs; use the MLIRContext overload of get()");
        mlir::MLIRContext *ctx = returnType ? returnType.getContext()
                                            : inputs.front().getContext();
        return $_get(ctx, inputs, isVoid ? nullptr : returnType, isVarArg);
    }]>
  ];

  let genVerifyDecl = 1;

  let extraClassDeclaration = [{
    /// Returns whether the function is variadic.
    bool isVarArg() const { return getVarArg(); }

    /// Returns the `i`th input operand type. Asserts if out of bounds.
    mlir::Type getInput(unsigned i) const { return getInputs()[i]; }

    /// Returns the number of arguments to the function.
    unsigned getNumInputs() const { return getInputs().size(); }

    /// Get the C-style return type of the function, which is !cir.void if the
    /// function returns nothing and the actual return type otherwise.
    mlir::Type getReturnType() const;

    /// Get the MLIR-style return type of the function, which is an empty
    /// ArrayRef if the function returns nothing and a single-element ArrayRef
    /// with the actual return type otherwise.
    llvm::ArrayRef<mlir::Type> getReturnTypes() const;

    /// Does the function type return nothing?
    bool hasVoidReturn() const;

    /// Returns a clone of this function type with the given argument
    /// and result types.
    FuncType clone(mlir::TypeRange inputs, mlir::TypeRange results) const;
  }];
}

//===----------------------------------------------------------------------===//
// MethodType
//===----------------------------------------------------------------------===//

def CIR_MethodType : CIR_Type<"Method", "method",
    [DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
     DeclareTypeInterfaceMethods<CIR_SizedTypeInterface>]> {
  let summary = "CIR type that represents C++ pointer-to-member-function type";
  let description = [{
    `cir.method` models the pointer-to-member-function type in C++. The layout
    of this type is ABI-dependent.
  }];

  let parameters = (ins "cir::FuncType":$member_func_ty,
                        "cir::RecordType":$class_ty);

  let builders = [
    TypeBuilderWithInferredContext<(ins
      "cir::FuncType":$member_func_ty, "cir::RecordType":$class_ty
    ), [{
      return $_get(member_func_ty.getContext(), member_func_ty, class_ty);
    }]>,
  ];

  let assemblyFormat = [{
    `<` qualified($member_func_ty) `in` $class_ty `>`
  }];
}

//===----------------------------------------------------------------------===//
// Void type
//===----------------------------------------------------------------------===//

def CIR_VoidType : CIR_Type<"Void", "void"> {
  let summary = "CIR void type";
  let description = [{
    The `!cir.void` type represents the C and C++ `void` type.
  }];
  let extraClassDeclaration = [{
    std::string getAlias() const { return "void"; };
  }];
}

//===----------------------------------------------------------------------===//
// RecordType
//
// The base type for all RecordDecls.
//===----------------------------------------------------------------------===//

def CIR_RecordType : CIR_Type<"Record", "record", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_SizedTypeInterface>,
    DeclareTypeInterfaceMethods<DestructurableTypeInterface>,
    MutableType,
]> {
  let summary = "CIR record type";
  let description = [{
    Each unique clang::RecordDecl is mapped to a `cir.record` and any object in
    C/C++ that has a struct or class type will have a `cir.record` in CIR.

    There are three possible formats for this type:

     - Identified and complete records: unique name and a known body.
     - Identified and incomplete records: unique name and unknown body.
     - Anonymous records: no name and a known body.

    Identified records are uniqued by their name, and anonymous records are
    uniqued by their body. This means that two anonymous records with the same
    body will be the same type, and two identified records with the same name
    will be the same type. Attempting to build a record with an existing name,
    but a different body will result in an error.

    Each record type will have a `RecordKind` that is either `Class`, `Struct`,
    or `Union`, depending on the C/C++ type that it is representing. Note that
    `Class` and `Struct` are semantically identical, but the kind preserves the
    keyword that was used to declare the type in the original source code.

    A few examples:

    ```mlir
        !rec_complete = !cir.record<struct "complete" {!u8i}>
        !rec_incomplete = !cir.record<struct "incomplete" incomplete>
        !anonymous_struct = !cir.record<struct {!u8i}>
        !rec_p1 = !cir.record<struct "p1" packed {!u8i, !u8i}>
        !rec_p2 = !cir.record<struct "p2" padded {!u8i, !u8i}>
        !rec_p3 = !cir.record<struct "p3" packed padded {!s32i, !u8i, !u8i}>
    ```

    Incomplete records are mutable, meaning they can be later completed with a
    body automatically updating in place every type in the code that uses the
    incomplete record. Mutability allows for recursive types to be represented,
    meaning the record can have members that refer to itself. This is useful for
    representing recursive records and is implemented through a special syntax.
    In the example below, the `Node` record has a member that is a pointer to a
    `Node` record:

    ```mlir
        !s = !cir.record<struct "Node" {!cir.ptr<!cir.record<struct "Node">>}>
    ```
  }];

  let parameters = (ins
    OptionalArrayRefParameter<"mlir::Type">:$members,
    OptionalParameter<"mlir::StringAttr">:$name,
    "bool":$incomplete,
    "bool":$packed,
    "bool":$padded,
    "RecordType::RecordKind":$kind,
    OptionalParameter<"ASTRecordDeclInterface">:$ast
  );

  // StorageClass is defined in C++ for mutability.
  let storageClass = "RecordTypeStorage";
  let genStorageClass = 0;

  let skipDefaultBuilders = 1;
  let genVerifyDecl = 1;

  let builders = [
    // Create an identified and complete record type.
    TypeBuilder<(ins
      "llvm::ArrayRef<mlir::Type>":$members,
      "mlir::StringAttr":$name,
      "bool":$packed,
      "bool":$padded,
      "RecordKind":$kind
    ), [{
      return $_get($_ctxt, members, name, /*incomplete=*/false, packed, padded,
                   kind, ASTRecordDeclInterface{});
    }]>,

    // Create an identified and incomplete record type.
    TypeBuilder<(ins
      "mlir::StringAttr":$name,
      "RecordKind":$kind
    ), [{
      return $_get($_ctxt, /*members=*/llvm::ArrayRef<Type>{}, name,
                         /*incomplete=*/true, /*packed=*/false,
                         /*padded=*/false, kind,
                         ASTRecordDeclInterface{});
    }]>,

    // Create an anonymous record type (always complete).
    TypeBuilder<(ins
      "llvm::ArrayRef<mlir::Type>":$members,
      "bool":$packed,
      "bool":$padded,
      "RecordKind":$kind
    ), [{
      return $_get($_ctxt, members, mlir::StringAttr{}, /*incomplete=*/false,
                      packed, padded, kind, ASTRecordDeclInterface{});
    }]>];

  let extraClassDeclaration = [{
    using Base::verifyInvariants;

    enum RecordKind : uint32_t { Class, Struct, Union };

    bool isClass() const { return getKind() == RecordKind::Class; };
    bool isStruct() const { return getKind() == RecordKind::Struct; };
    bool isUnion() const { return getKind() == RecordKind::Union; };
    bool isComplete() const { return !isIncomplete(); };
    bool isIncomplete() const;

    mlir::Type getLargestMember(const mlir::DataLayout &dataLayout) const;

    /// Return the member type that should be used as the LLVM struct body
    /// for this union. For non-padded unions, this is the largest member.
    /// For padded unions, this is the member at the union storage index when
    /// one is set, and otherwise the member derived from the padding.
    mlir::Type getStorageMember(const mlir::DataLayout &dataLayout) const;

    /// The index of the member that CIRGen chose as the storage of a padded
    /// union. CIRGen sets it only when getStorageMember would derive another
    /// member from the padding; it prints as `storage <index>`.
    std::optional<unsigned> getUnionStorageIndex() const;
    void setUnionStorageIndex(unsigned index);

    /// How far a record's mangled name is unique. `ODR`: a C++ type visible
    /// outside its translation unit, so every unit that has the name has the
    /// same type (the one-definition rule). `C`: a C type visible outside its
    /// unit; units agree on the name, but C lets two units define the tag
    /// differently. `Local`: a type its unit alone can name (an anonymous
    /// namespace, an unnamed type, a local class of an internal function),
    /// whose name another unit may give another type.
    enum class MangledScope : uint8_t { ODR, C, Local };

    /// The Itanium mangling of the C or C++ type the record stands for, as in
    /// its type-info name (`N2ns3FooE`, without `_ZTS`), when CIRGen recorded
    /// it (-cir-record-mangled-names); null otherwise. A record that is the
    /// base-subobject layout of a class has the class's name followed by
    /// `.base`. It prints as `mangled "..."`, with `c` or `local` before
    /// the name for those scopes.
    mlir::StringAttr getMangledName() const;
    MangledScope getMangledScope() const;
    bool isMangledNameLocal() const {
      return getMangledName() && getMangledScope() == MangledScope::Local;
    }
    bool isMangledNameODR() const {
      return getMangledName() && getMangledScope() == MangledScope::ODR;
    }
    /// Gives an identified record its mangled name; fails when the record is
    /// anonymous, already has another name, or has the name with another
    /// scope where one of the two is `Local`. A `C` and an `ODR` scope for one
    /// name (a C struct that C and C++ units share) keep the first.
    mlir::LogicalResult setMangledName(mlir::StringAttr name,
                                       MangledScope scope);

    size_t getNumElements() const { return getMembers().size(); };
    std::string getKindAsStr() {
      switch (getKind()) {
      case RecordKind::Class:
        return "class";
      case RecordKind::Union:
        return "union";
      case RecordKind::Struct:
        return "struct";
      }
      llvm_unreachable("Invalid value for RecordType::getKind()");
    }
    mlir::Type getElementType(size_t idx) {
      return getMembers()[idx];
    }
    std::string getPrefixedName() {
      return getKindAsStr() + "." + getName().getValue().str();
    }

    void complete(llvm::ArrayRef<mlir::Type> members, bool packed,
                  bool isPadded, ASTRecordDeclInterface ast = {});

    // Complete the record if it is still incomplete, and otherwise leave it
    // as it is, atomically: isIncomplete() followed by complete() races when
    // another thread completes the same record in between.
    void completeIfIncomplete(llvm::ArrayRef<mlir::Type> members, bool packed,
                              bool isPadded);

    // Replace member types for a complete identified record. This is
    // used by the CXX ABI lowering pass to update member types (e.g.,
    // lowering MethodType and DataMemberType) within record types.
    // Unlike complete(), this allows modifying members of complete
    // records but requires the same number of members.
    void replaceMemberTypes(llvm::ArrayRef<mlir::Type> newMembers);

    uint64_t getElementOffset(const mlir::DataLayout &dataLayout,
              unsigned idx) const;

    bool isLayoutIdentical(const RecordType &other);

  private:
    uint64_t computeStructSize(const mlir::DataLayout &dataLayout) const;
    uint64_t computeUnionSize(const mlir::DataLayout &dataLayout) const;
    uint64_t computeStructAlignment(const mlir::DataLayout &dataLayout) const;
  public:
  }];

  let hasCustomAssemblyFormat = 1;
}

// Note CIRRecordType is used instead of CIR_RecordType
// because of tablegen conflicts.
def CIRRecordType : Type<
  CPred<"::mlir::isa<::cir::RecordType>($_self)">, "CIR record type">;

// RecordType or ArrayType — used by extract_member which can receive
// ABI-coerced member pointers as array<u64, 2> on AArch64.
def CIRRecordOrArrayType : Type<
  CPred<"::mlir::isa<::cir::RecordType, ::cir::ArrayType>($_self)">,
  "CIR record or array type">;

//===----------------------------------------------------------------------===//
// OpaqueType
//===----------------------------------------------------------------------===//

def CIR_OpaqueType : CIR_Type<"Opaque", "opaque", [
    DeclareTypeInterfaceMethods<DataLayoutTypeInterface>,
    DeclareTypeInterfaceMethods<CIR_SizedTypeInterface, ["isSized"]>
]> {
  let summary = "Named opaque type for target-specific builtin objects";

  let description = [{
    Represents a named opaque type used for target-specific builtin objects
    such as OpenCL opaque types (`event_t`, `sampler_t`, `clk_event_t`,
    `queue_t`), AArch64 `svcount_t`, AMDGPU named barriers, and the x86
    `x86_amx` tile-register type.

    Most opaque kinds have no defined size or layout. CIR carries them through
    lowering and delegates the final representation to the target codegen
    (e.g. SPIR/SPIR-V lowering), which maps the logical opaque kind to the
    correct LLVM type. Some target-specific opaque kinds, such as AArch64
    `svcount_t` and AMDGPU named barriers, are sized and provide
    target-defined layout.

    The `tag` attribute identifies the opaque category (e.g. `"event"`).

    Example:
    ```mlir
      !cir.opaque<"event">
    ```
  }];

  let parameters = (ins "mlir::StringAttr":$tag);

  let builders = [
    TypeBuilder<(ins "mlir::StringAttr":$tag), [{
      return $_get($_ctxt, tag);
    }]>
  ];

  let extraClassDeclaration = [{
    static llvm::StringRef getOpenCLEventTag() { return "event"; }
    static llvm::StringRef getAArch64SVCountTag() { return "aarch64.svcount"; }
    static llvm::StringRef getAMDGCNNamedBarrierTag() {
      return "amdgcn.named.barrier";
    }
    static llvm::StringRef getX86AMXTag() { return "x86.amx"; }
  }];

  let extraClassDefinition = [{
    bool $cppClass::isSized() const {
      return getTag() == getAArch64SVCountTag() ||
             getTag() == getAMDGCNNamedBarrierTag();
    }
  }];

  let assemblyFormat = [{
    `<` $tag `>`
  }];

  let skipDefaultBuilders = 1;
}

//===----------------------------------------------------------------------===//
// Global type constraints
//===----------------------------------------------------------------------===//

def CIR_AnyType : AnyTypeOf<[
  CIR_VoidType, CIR_BoolType, CIR_ArrayType, CIR_VectorType, CIR_IntType,
  CIR_AnyFloatType, CIR_PointerType, CIR_FuncType, CIR_RecordType,
  CIR_ComplexType, CIR_VPtrType, CIR_DataMemberType, CIR_MethodType,
  CIR_OpaqueType
]>;

#endif // CLANG_CIR_DIALECT_IR_CIRTYPES_TD
