//===- ModuleFacts.cpp - ClangIR's module attributes in the LLVM dialect --===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// The module flags and module metadata that the ModuleOp branch of the CIR
// translation interface's amendOperation makes in LLVM IR from a module's
// `cir.*` attributes, made in the LLVM dialect instead: entries of
// `llvm.module_flags`, `llvm.ident` and `llvm.dependent_libraries`. A
// program that never translates to LLVM IR (a cross-library optimizer's in-run
// conversion) gets the same facts.
//
//===----------------------------------------------------------------------===//

#include "clang/CIR/Dialect/IR/CIRAttrs.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/LowerToLLVM.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Analysis/ObjCARCUtil.h"
#include "llvm/IR/Metadata.h"
#include "llvm/Support/CodeGen.h"

#include <iterator>

using namespace mlir;
namespace LLVM = mlir::LLVM;

LogicalResult cir::direct::writeModuleAttributesInLLVMDialect(
    ModuleOp module, DictionaryAttr attributes, std::string &unsupported) {
  MLIRContext *context = module.getContext();
  Builder builder(context);
  SmallVector<Attribute> flags;
  auto has = [&](StringRef key) {
    return llvm::any_of(flags, [&](Attribute flag) {
      return cast<LLVM::ModuleFlagAttr>(flag).getKey() == key;
    });
  };
  auto add = [&](LLVM::ModFlagBehavior behavior, StringRef key,
                 Attribute value) {
    flags.push_back(LLVM::ModuleFlagAttr::get(
        context, behavior, builder.getStringAttr(key), value));
  };
  auto addI32 = [&](LLVM::ModFlagBehavior behavior, StringRef key,
                    uint64_t value) {
    add(behavior, key, builder.getI32IntegerAttr(static_cast<int32_t>(value)));
  };
  using B = LLVM::ModFlagBehavior;
  StringAttr ident;
  SmallVector<Attribute> dependentLibraries;
  bool anyDependentLibraries = false;
  // As amendOperation sees them: in the dictionary's order, by name.
  for (NamedAttribute attribute : attributes) {
    StringRef name = attribute.getName().getValue();
    Attribute value = attribute.getValue();
    auto integer = dyn_cast<IntegerAttr>(value);
    auto string = dyn_cast<StringAttr>(value);
    // emitIntegerModuleFlag: the attribute's own integer type.
    auto integerFlag = [&](StringRef attrName, B behavior, StringRef key) {
      if (name != attrName || !integer || !isa<IntegerType>(integer.getType()))
        return;
      unsigned width = cast<IntegerType>(integer.getType()).getWidth();
      add(behavior, key,
          builder.getIntegerAttr(builder.getIntegerType(width),
                                 integer.getValue().getZExtValue()));
    };
    auto stringFlag = [&](StringRef attrName, B behavior, StringRef key) {
      if (name == attrName && string)
        add(behavior, key, string);
    };
    if (auto uwtable = dyn_cast<cir::UWTableAttr>(value)) {
      addI32(B::Max, "uwtable", static_cast<uint32_t>(uwtable.getValue()));
    } else if (isa<cir::OpenCLVersionAttr>(value)) {
      unsupported = "the OpenCL version (opencl.ocl.version)";
      return failure();
    }
    if (name == "cir.wchar_size" && integer)
      addI32(B::Error, "wchar_size", integer.getInt());
    stringFlag("cir.alloc_token_mode", B::Error, "alloc-token-mode");
    integerFlag("cir.alloc_token_max", B::Error, "alloc-token-max");
    if (name == "cir.alloc_token_fast_abi")
      addI32(B::Error, "alloc-token-fast-abi", 1);
    if (name == "cir.alloc_token_extended")
      addI32(B::Error, "alloc-token-extended", 1);
    integerFlag("cir.nvvm_reflect_ftz", B::Override, "nvvm-reflect-ftz");
    integerFlag("cir.objc_version", B::Error, "Objective-C Version");
    integerFlag("cir.objc_image_info_version", B::Error,
                "Objective-C Image Info Version");
    stringFlag("cir.objc_image_info_section", B::Error,
               "Objective-C Image Info Section");
    integerFlag("cir.objc_garbage_collection", B::Error,
                "Objective-C Garbage Collection");
    integerFlag("cir.objc_gc_only", B::Error, "Objective-C GC Only");
    if (name == "cir.objc_gc_only_require") {
      unsupported = "the Objective-C GC Only requirement flag";
      return failure();
    }
    integerFlag("cir.objc_is_simulated", B::Error, "Objective-C Is Simulated");
    integerFlag("cir.objc_class_properties", B::Error,
                "Objective-C Class Properties");
    integerFlag("cir.objc_enforce_class_ro_pointer_signing", B::Error,
                "Objective-C Enforce ClassRO Pointer Signing");
    stringFlag("cir.objc_arc_rv_marker", B::Error,
               llvm::objcarc::getRVMarkerModuleFlagStr());
    if (name == "cir.openmp" && integer)
      addI32(B::Max, "openmp", integer.getInt());
    if (name == "cir.openmp_device" && integer)
      addI32(B::Max, "openmp-device", integer.getInt());
    if (name == "cir.pic_level" && integer)
      addI32(B::Min, "PIC Level", integer.getInt());
    if (name == "cir.pie_level" && integer)
      addI32(B::Max, "PIE Level", integer.getInt());
    if (name == "cir.code_model" && integer)
      addI32(B::Error, "Code Model", integer.getInt());
    if (name == "cir.large_data_threshold" && integer)
      add(B::Error, "Large Data Threshold",
          builder.getI64IntegerAttr(integer.getInt()));
    if (name == "cir.frame_pointer" && integer) {
      static const llvm::FramePointerKind clangToLLVM[] = {
          llvm::FramePointerKind::NonLeafNoReserve,
          llvm::FramePointerKind::None,
          llvm::FramePointerKind::Reserved,
          llvm::FramePointerKind::NonLeaf,
          llvm::FramePointerKind::All,
      };
      unsigned index = integer.getInt();
      if (index < std::size(clangToLLVM))
        addI32(B::Max, "frame-pointer", static_cast<int>(clangToLLVM[index]));
    }
    if (name == "cir.memprof_filename" && string)
      add(B::Error, "MemProfProfileFilename", string);
    if (name == "cir.ident" && string)
      ident = string;
    if (name == "cir.stack_protector_guard" && string)
      add(B::Error, "stack-protector-guard", string);
    if (name == "cir.stack_protector_guard_reg" && string)
      add(B::Error, "stack-protector-guard-reg", string);
    if (name == "cir.stack_protector_guard_symbol" && string)
      add(B::Error, "stack-protector-guard-symbol", string);
    if (name == "cir.stack_protector_guard_offset" && integer)
      addI32(B::Error, "stack-protector-guard-offset", integer.getInt());
    if (name == "cir.probe_stack" && string)
      add(B::Override, "probe-stack", string);
    if (name == "cir.stack_probe_size" && integer)
      addI32(B::Min, "stack-probe-size", integer.getInt());
    integerFlag("cir.num_register_parameters", B::Error,
                "NumRegisterParameters");
    integerFlag("cir.direct_access_external_data", B::Max,
                "direct-access-external-data");
    if (name == "cir.skip_rax_setup")
      addI32(B::Override, "SkipRaxSetup", 1);
    if (name == "cir.max_tls_align" && integer)
      addI32(B::Error, "MaxTLSAlign", integer.getInt());
    integerFlag("cir.cf_protection_return", B::Min, "cf-protection-return");
    integerFlag("cir.cf_protection_branch", B::Min, "cf-protection-branch");
    if (name == "cir.cfguard" && integer)
      addI32(B::Warning, "cfguard", integer.getInt());
    if (name == "cir.ehcontguard")
      addI32(B::Warning, "ehcontguard", 1);
    if (name == "cir.ms_kernel")
      addI32(B::Warning, "ms-kernel", 1);
    if (name == "cir.regcallv4")
      addI32(B::Override, "RegCallv4", 1);
    if (name == "cir.semantic_interposition")
      addI32(B::Error, "SemanticInterposition", 1);
    if (name == "cir.strict_vtable_pointers") {
      unsupported = "the StrictVTablePointers requirement flag";
      return failure();
    }
    if (name == "cir.virtual_function_elim" && integer)
      addI32(B::Error, "Virtual Function Elim", integer.getInt());
    if (name == "cir.virtual_calls_tested" && !has("Virtual Calls Tested"))
      addI32(B::Min, "Virtual Calls Tested", 1);
    if (name == "cir.polymorphic_typeid_marked" &&
        !has("Polymorphic Typeid Marked"))
      addI32(B::Min, "Polymorphic Typeid Marked", 1);
    if (name == "cir.cross_dso_cfi")
      addI32(B::Override, "Cross-DSO CFI", 1);
    if (name == "cir.cfi_canonical_jump_tables" && integer)
      addI32(B::Override, "CFI Canonical Jump Tables", integer.getInt());
    if (name == "cir.cfi_normalize_integers")
      addI32(B::Override, "cfi-normalize-integers", 1);
    integerFlag("cir.tag_stack_memory_buildattr", B::Override,
                "tag-stack-memory-buildattr");
    if (name == "cir.rtlib_use_got")
      addI32(B::Max, "RtLibUseGOT", 1);
    if (name == "cir.dependent_libraries")
      if (auto array = dyn_cast<ArrayAttr>(value)) {
        anyDependentLibraries = true;
        for (Attribute library : array)
          if (auto text = dyn_cast<StringAttr>(library))
            dependentLibraries.push_back(text);
      }
    auto minFlag = [&](StringRef attrName, StringRef key) {
      if (name == attrName && integer)
        addI32(B::Min, key, static_cast<uint32_t>(integer.getInt()));
    };
    minFlag("cir.bte", "branch-target-enforcement");
    minFlag("cir.bp_pauth_lr", "branch-protection-pauth-lr");
    minFlag("cir.gcs", "guarded-control-stack");
    minFlag("cir.sign_return_address", "sign-return-address");
    minFlag("cir.sign_return_address_all", "sign-return-address-all");
    minFlag("cir.sign_return_address_with_bkey",
            "sign-return-address-with-bkey");
    minFlag("cir.ptrauth_elf_got", "ptrauth-elf-got");
    minFlag("cir.ptrauth_sign_personality", "ptrauth-sign-personality");
    integerFlag("cir.aarch64_elf_pauthabi_platform", B::Error,
                "aarch64-elf-pauthabi-platform");
    integerFlag("cir.aarch64_elf_pauthabi_version", B::Error,
                "aarch64-elf-pauthabi-version");
    if (name == "cir.kcfi" || name == "cir.kcfi_offset" ||
        name == "cir.kcfi_arity" || name == "cir.kcfi_hash") {
      unsupported = "KCFI";
      return failure();
    }
    integerFlag("cir.amdhsa_code_object_version", B::Error,
                "amdhsa_code_object_version");
  }
  // What follows the module's attributes in the LLVM IR that
  // lowerCIRModuleToLLVMIR writes: MLIR's translation adds the debug info
  // version to every module, and lowerDirectlyFromCIRToLLVMIR adds the DWARF
  // version and DWARF64 of a unit compiled with debug information, and value
  // profiling's flag for front-end instrumentation.
  if (!has("Debug Info Version"))
    addI32(B::Warning, "Debug Info Version", llvm::DEBUG_METADATA_VERSION);
  if (auto dwarf = attributes.getAs<IntegerAttr>("cir.debug_dwarf_version");
      dwarf && dwarf.getInt() != 0 && !has("Dwarf Version"))
    addI32(B::Max, "Dwarf Version", dwarf.getInt());
  if (attributes.contains("cir.debug_dwarf64") && !has("DWARF64"))
    addI32(B::Max, "DWARF64", 1);
  if (attributes.contains("cir.profile_clang_instr"))
    addI32(B::Warning, "EnableValueProfiling", 0);
  if (!flags.empty()) {
    OpBuilder opBuilder = OpBuilder::atBlockEnd(module.getBody());
    LLVM::ModuleFlagsOp::create(opBuilder, module.getLoc(),
                                opBuilder.getArrayAttr(flags));
  }
  // The LLVM IR import gives `llvm.ident` as the list of its entries.
  if (ident)
    module->setAttr(LLVM::LLVMDialect::getIdentAttrName(),
                    builder.getArrayAttr({ident}));
  if (anyDependentLibraries)
    module->setAttr(LLVM::LLVMDialect::getDependentLibrariesAttrName(),
                    builder.getArrayAttr(dependentLibraries));
  return success();
}
