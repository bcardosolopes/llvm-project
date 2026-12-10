//===- NvvmLibdeviceSimplify.cpp - Simplify pure NVPTX libdevice calls ----===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// On NVPTX targets, simplifies pure scalar integer, bit-manipulation, double
// pack/unpack, and bit-cast libdevice declarations (`__nv_*`) in CIR. Every
// rule matches the CUDA 12.8 `libdevice.10.bc` LLVM IR semantics bit for bit.
//
//===----------------------------------------------------------------------===//

#include "mlir/IR/Builders.h"
#include "mlir/IR/SymbolTable.h"
#include "clang/CIR/Dialect/IR/CIRDebugUses.h"
#include "clang/CIR/Dialect/IR/CIRDialect.h"
#include "clang/CIR/Dialect/Passes.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"
#include "llvm/ADT/StringRef.h"

#include <cstdint>
#include <limits>
#include <optional>

using namespace mlir;

namespace mlir {
#define GEN_PASS_DEF_NVVMLIBDEVICESIMPLIFY
#include "clang/CIR/Dialect/Passes.h.inc"
} // namespace mlir

namespace {

bool isNVPTXModule(ModuleOp mod) {
  auto tripleAttr = mod->getAttrOfType<StringAttr>("cir.triple");
  if (!tripleAttr)
    return false;
  llvm::StringRef t = tripleAttr.getValue();
  return t.starts_with("nvptx");
}

bool isIntWidth(Type t, unsigned w) {
  auto it = dyn_cast<cir::IntType>(t);
  return it && it.getWidth() == w;
}

std::optional<llvm::APInt> getConstInt(Value v, unsigned expectedWidth) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return std::nullopt;
  auto ia = dyn_cast<cir::IntAttr>(cst.getValue());
  if (!ia)
    return std::nullopt;
  auto it = dyn_cast<cir::IntType>(ia.getType());
  if (!it || it.getWidth() != expectedWidth)
    return std::nullopt;
  return ia.getValue();
}

std::optional<llvm::APFloat> getConstFloat(Value v) {
  auto cst = v.getDefiningOp<cir::ConstantOp>();
  if (!cst)
    return std::nullopt;
  auto fa = dyn_cast<cir::FPAttr>(cst.getValue());
  if (!fa)
    return std::nullopt;
  return fa.getValue();
}

cir::CallOp getDirectPureNvCall(Value v, llvm::StringRef name,
                                SymbolTable &symTable) {
  auto call = v.getDefiningOp<cir::CallOp>();
  if (!call || call.isIndirect() || call.getException() ||
      !call.getCleanup().empty() || call->getNumResults() != 1)
    return {};
  if (call.getCalleeAttr().getValue() != name)
    return {};
  auto callee = symTable.lookup<cir::FuncOp>(name);
  if (!callee || !callee.isDeclaration())
    return {};
  return call;
}

Value emitIntConst(OpBuilder &b, Location loc, cir::IntType ty,
                   const llvm::APInt &val) {
  llvm::APInt sized = val.zextOrTrunc(ty.getWidth());
  return cir::ConstantOp::create(b, loc, cir::IntAttr::get(ty, sized))
      .getResult();
}

Value emitFPConst(OpBuilder &b, Location loc, Type ty,
                  const llvm::APFloat &val) {
  return cir::ConstantOp::create(b, loc, cir::FPAttr::get(ty, val)).getResult();
}

struct NvvmLibdeviceSimplifyPass
    : public impl::NvvmLibdeviceSimplifyBase<NvvmLibdeviceSimplifyPass> {
  void runOnOperation() override {
    ModuleOp mod = getOperation();
    if (!isNVPTXModule(mod))
      return;

    SymbolTable symTable(mod);
    OpBuilder builder(mod.getContext());

    // Bounded fixpoint so chained pure calls (e.g. `__nv_clz(__nv_brev(c))` or
    // `__nv_int_as_float(__nv_float_as_int(x))`) simplify completely.
    constexpr unsigned kMaxRounds = 8;
    for (unsigned round = 0; round < kMaxRounds; ++round) {
      bool changed = false;
      SmallVector<cir::CallOp> calls;
      mod.walk([&](cir::CallOp call) {
        if (auto parent = call->getParentOfType<cir::FuncOp>();
            parent && parent.getOptNone())
          return;
        if (!call.isIndirect() && !call.getException() &&
            call.getCleanup().empty() && call->getNumResults() == 1)
          calls.push_back(call);
      });

      DenseSet<Operation *> erasedOps;
      for (cir::CallOp call : calls) {
        if (erasedOps.contains(call.getOperation()))
          continue;
        llvm::StringRef sym = call.getCalleeAttr().getValue();
        if (!sym.starts_with("__nv_"))
          continue;
        auto callee = symTable.lookup<cir::FuncOp>(sym);
        if (!callee || !callee.isDeclaration())
          continue;

        Location loc = call.getLoc();
        Type resTy = call->getResult(0).getType();
        auto args = call.getArgOperands();
        builder.setInsertionPoint(call);

        auto eraseDeadIfPure = [&](Operation *op) {
          if (!op || erasedOps.contains(op) || !cir::hasNoNonDebugUses(op))
            return;
          if (auto bc = dyn_cast<cir::CastOp>(op);
              bc && bc.getKind() == cir::CastKind::bitcast) {
            erasedOps.insert(op);
            cir::eraseWithDebugUses(bc);
            return;
          }
          if (isa<cir::FAbsOp, cir::CopysignOp>(op)) {
            erasedOps.insert(op);
            cir::eraseWithDebugUses(op);
            return;
          }
          if (auto c = dyn_cast<cir::CallOp>(op);
              c && !c.isIndirect() && !c.getException() &&
              c.getCleanup().empty() && c->getNumResults() == 1) {
            llvm::StringRef n = c.getCalleeAttr().getValue();
            if (n == "__nv_hiloint2double" || n == "__nv_double2hiint" ||
                n == "__nv_double2loint" || n == "__nv_brev" ||
                n == "__nv_brevll" || n == "__nv_abs" || n == "__nv_llabs") {
              auto fn = symTable.lookup<cir::FuncOp>(n);
              if (fn && fn.isDeclaration()) {
                erasedOps.insert(op);
                cir::eraseWithDebugUses(c);
              }
            }
          }
        };

        auto replaceWith = [&](Value v, bool isFold, bool isBitcast = false) {
          llvm::SmallSetVector<Operation *, 4> prevDefs;
          for (Value a : args)
            if (Operation *d = a.getDefiningOp())
              prevDefs.insert(d);
          erasedOps.insert(call.getOperation());
          call->getResult(0).replaceAllUsesWith(v);
          cir::eraseWithDebugUses(call);
          for (Operation *d : prevDefs)
            eraseDeadIfPure(d);
          if (isBitcast)
            ++numBitcastsLowered;
          else if (isFold)
            ++numConstantFolded;
          else
            ++numAlgebraicSimplified;
          changed = true;
        };

        // 1. Scalar bit-casts (`float <-> int/uint`, `double <-> longlong`).
        if (args.size() == 1) {
          Value a0 = args[0];
          Type t0 = a0.getType();
          bool matchF2I =
              (sym == "__nv_float_as_int" || sym == "__nv_float_as_uint") &&
              isa<cir::SingleType>(t0) && isIntWidth(resTy, 32);
          bool matchI2F =
              (sym == "__nv_int_as_float" || sym == "__nv_uint_as_float") &&
              isIntWidth(t0, 32) && isa<cir::SingleType>(resTy);
          bool matchD2L = sym == "__nv_double_as_longlong" &&
                          isa<cir::DoubleType>(t0) && isIntWidth(resTy, 64);
          bool matchL2D = sym == "__nv_longlong_as_double" &&
                          isIntWidth(t0, 64) && isa<cir::DoubleType>(resTy);

          if (matchF2I || matchD2L) {
            auto rIntTy = cast<cir::IntType>(resTy);
            if (auto f = getConstFloat(a0)) {
              replaceWith(
                  emitIntConst(builder, loc, rIntTy, f->bitcastToAPInt()),
                  /*isFold=*/true);
              continue;
            }
            if (auto inner = a0.getDefiningOp<cir::CastOp>();
                inner && inner.getKind() == cir::CastKind::bitcast &&
                inner.getSrc().getType() == resTy) {
              replaceWith(inner.getSrc(), /*isFold=*/false);
              continue;
            }
            auto bc = cir::CastOp::create(builder, loc, resTy,
                                          cir::CastKind::bitcast, a0);
            replaceWith(bc.getResult(), /*isFold=*/false, /*isBitcast=*/true);
            continue;
          }
          if (matchI2F || matchL2D) {
            unsigned w = matchI2F ? 32 : 64;
            if (auto iv = getConstInt(a0, w)) {
              const llvm::fltSemantics &sem = matchI2F
                                                  ? llvm::APFloat::IEEEsingle()
                                                  : llvm::APFloat::IEEEdouble();
              replaceWith(
                  emitFPConst(builder, loc, resTy, llvm::APFloat(sem, *iv)),
                  /*isFold=*/true);
              continue;
            }
            if (auto inner = a0.getDefiningOp<cir::CastOp>();
                inner && inner.getKind() == cir::CastKind::bitcast &&
                inner.getSrc().getType() == resTy) {
              replaceWith(inner.getSrc(), /*isFold=*/false);
              continue;
            }
            auto bc = cir::CastOp::create(builder, loc, resTy,
                                          cir::CastKind::bitcast, a0);
            replaceWith(bc.getResult(), /*isFold=*/false, /*isBitcast=*/true);
            continue;
          }
        }

        // 2. Double hi/lo pack & unpack (`__nv_hiloint2double`,
        //    `__nv_double2hiint`, `__nv_double2loint`).
        if (sym == "__nv_hiloint2double" && args.size() == 2 &&
            isIntWidth(args[0].getType(), 32) &&
            isIntWidth(args[1].getType(), 32) && isa<cir::DoubleType>(resTy)) {
          if (auto hi = getConstInt(args[0], 32), lo = getConstInt(args[1], 32);
              hi && lo) {
            uint64_t bits = (static_cast<uint64_t>(hi->getZExtValue()) << 32) |
                            static_cast<uint64_t>(lo->getZExtValue());
            replaceWith(emitFPConst(builder, loc, resTy,
                                    llvm::APFloat(llvm::APFloat::IEEEdouble(),
                                                  llvm::APInt(64, bits))),
                        /*isFold=*/true);
            continue;
          }
          if (auto hiC =
                  getDirectPureNvCall(args[0], "__nv_double2hiint", symTable),
              loC = getDirectPureNvCall(args[1], "__nv_double2loint", symTable);
              hiC && loC && hiC.getArgOperands().size() == 1 &&
              loC.getArgOperands().size() == 1 &&
              hiC.getArgOperands()[0] == loC.getArgOperands()[0] &&
              hiC.getArgOperands()[0].getType() == resTy) {
            replaceWith(hiC.getArgOperands()[0], /*isFold=*/false);
            continue;
          }
          continue;
        }
        if ((sym == "__nv_double2hiint" || sym == "__nv_double2loint") &&
            args.size() == 1 && isa<cir::DoubleType>(args[0].getType()) &&
            isIntWidth(resTy, 32)) {
          auto rIntTy = cast<cir::IntType>(resTy);
          bool isHi = sym == "__nv_double2hiint";
          if (auto d = getConstFloat(args[0])) {
            uint64_t bits = d->bitcastToAPInt().getZExtValue();
            uint32_t part = static_cast<uint32_t>(isHi ? (bits >> 32)
                                                       : (bits & 0xFFFFFFFFu));
            replaceWith(
                emitIntConst(builder, loc, rIntTy, llvm::APInt(32, part)),
                /*isFold=*/true);
            continue;
          }
          if (auto pack =
                  getDirectPureNvCall(args[0], "__nv_hiloint2double", symTable);
              pack && pack.getArgOperands().size() == 2) {
            Value src = pack.getArgOperands()[isHi ? 0 : 1];
            if (src.getType() == resTy) {
              replaceWith(src, /*isFold=*/false);
              continue;
            }
          }
          continue;
        }

        // 3. Unary integer/bit libdevice functions.
        if (args.size() == 1) {
          Value a0 = args[0];
          if ((sym == "__nv_clz" || sym == "__nv_popc" || sym == "__nv_ffs") &&
              isIntWidth(a0.getType(), 32) && isIntWidth(resTy, 32)) {
            auto rIntTy = cast<cir::IntType>(resTy);
            if (auto iv = getConstInt(a0, 32)) {
              uint32_t out = 0;
              if (sym == "__nv_clz")
                out = iv->countl_zero();
              else if (sym == "__nv_popc")
                out = iv->popcount();
              else
                out = iv->isZero() ? 0 : (iv->countr_zero() + 1);
              replaceWith(
                  emitIntConst(builder, loc, rIntTy, llvm::APInt(32, out)),
                  /*isFold=*/true);
              continue;
            }
            if (sym == "__nv_popc") {
              if (auto inner = getDirectPureNvCall(a0, "__nv_brev", symTable);
                  inner && inner.getArgOperands().size() == 1 &&
                  inner.getArgOperands()[0].getType() == a0.getType()) {
                call.setOperand(0, inner.getArgOperands()[0]);
                eraseDeadIfPure(inner.getOperation());
                ++numAlgebraicSimplified;
                changed = true;
                continue;
              }
            }
            continue;
          }
          if ((sym == "__nv_clzll" || sym == "__nv_popcll" ||
               sym == "__nv_ffsll") &&
              isIntWidth(a0.getType(), 64) && isIntWidth(resTy, 32)) {
            auto rIntTy = cast<cir::IntType>(resTy);
            if (auto iv = getConstInt(a0, 64)) {
              uint32_t out = 0;
              if (sym == "__nv_clzll")
                out = iv->countl_zero();
              else if (sym == "__nv_popcll")
                out = iv->popcount();
              else
                out = iv->isZero() ? 0 : (iv->countr_zero() + 1);
              replaceWith(
                  emitIntConst(builder, loc, rIntTy, llvm::APInt(32, out)),
                  /*isFold=*/true);
              continue;
            }
            if (sym == "__nv_popcll") {
              if (auto inner = getDirectPureNvCall(a0, "__nv_brevll", symTable);
                  inner && inner.getArgOperands().size() == 1 &&
                  inner.getArgOperands()[0].getType() == a0.getType()) {
                call.setOperand(0, inner.getArgOperands()[0]);
                eraseDeadIfPure(inner.getOperation());
                ++numAlgebraicSimplified;
                changed = true;
                continue;
              }
            }
            continue;
          }
          if ((sym == "__nv_brev" && isIntWidth(a0.getType(), 32) &&
               isIntWidth(resTy, 32)) ||
              (sym == "__nv_brevll" && isIntWidth(a0.getType(), 64) &&
               isIntWidth(resTy, 64))) {
            auto rIntTy = cast<cir::IntType>(resTy);
            if (auto iv = getConstInt(a0, rIntTy.getWidth())) {
              replaceWith(emitIntConst(builder, loc, rIntTy, iv->reverseBits()),
                          /*isFold=*/true);
              continue;
            }
            if (auto inner = getDirectPureNvCall(a0, sym, symTable);
                inner && inner.getArgOperands().size() == 1 &&
                inner.getArgOperands()[0].getType() == resTy) {
              replaceWith(inner.getArgOperands()[0], /*isFold=*/false);
              continue;
            }
            continue;
          }
          if ((sym == "__nv_abs" && isIntWidth(a0.getType(), 32) &&
               isIntWidth(resTy, 32)) ||
              (sym == "__nv_llabs" && isIntWidth(a0.getType(), 64) &&
               isIntWidth(resTy, 64))) {
            auto rIntTy = cast<cir::IntType>(resTy);
            if (auto iv = getConstInt(a0, rIntTy.getWidth())) {
              llvm::APInt out = iv->isNegative() ? -(*iv) : *iv;
              replaceWith(emitIntConst(builder, loc, rIntTy, out),
                          /*isFold=*/true);
              continue;
            }
            if (auto inner = getDirectPureNvCall(a0, sym, symTable);
                inner && inner.getResult().getType() == resTy) {
              replaceWith(a0, /*isFold=*/false);
              continue;
            }
            continue;
          }
        }

        // 4. Binary integer libdevice functions (`min`/`max`, `mulhi`, `mul24`,
        //    `hadd`/`rhadd`).
        if (args.size() == 2 &&
            ((isIntWidth(args[0].getType(), 32) &&
              isIntWidth(args[1].getType(), 32) && isIntWidth(resTy, 32)) ||
             (isIntWidth(args[0].getType(), 64) &&
              isIntWidth(args[1].getType(), 64) && isIntWidth(resTy, 64)))) {
          Value a0 = args[0], a1 = args[1];
          bool is32 = isIntWidth(resTy, 32);
          bool is64 = isIntWidth(resTy, 64);
          auto rIntTy = cast<cir::IntType>(resTy);
          unsigned w = rIntTy.getWidth();
          auto c0 = getConstInt(a0, w);
          auto c1 = getConstInt(a1, w);

          auto handleMinMax = [&](bool isMin, bool isSigned) {
            if (c0 && c1) {
              llvm::APInt out =
                  isMin ? (isSigned ? llvm::APIntOps::smin(*c0, *c1)
                                    : llvm::APIntOps::umin(*c0, *c1))
                        : (isSigned ? llvm::APIntOps::smax(*c0, *c1)
                                    : llvm::APIntOps::umax(*c0, *c1));
              replaceWith(emitIntConst(builder, loc, rIntTy, out),
                          /*isFold=*/true);
              return;
            }
            if (a0 == a1 && a0.getType() == resTy) {
              replaceWith(a0, /*isFold=*/false);
              return;
            }
            llvm::APInt absorb =
                isMin ? (isSigned ? llvm::APInt::getSignedMinValue(w)
                                  : llvm::APInt::getZero(w))
                      : (isSigned ? llvm::APInt::getSignedMaxValue(w)
                                  : llvm::APInt::getAllOnes(w));
            llvm::APInt ident =
                isMin ? (isSigned ? llvm::APInt::getSignedMaxValue(w)
                                  : llvm::APInt::getAllOnes(w))
                      : (isSigned ? llvm::APInt::getSignedMinValue(w)
                                  : llvm::APInt::getZero(w));
            if ((c0 && *c0 == absorb) || (c1 && *c1 == absorb)) {
              replaceWith(emitIntConst(builder, loc, rIntTy, absorb),
                          /*isFold=*/false);
              return;
            }
            if (c0 && *c0 == ident && a1.getType() == resTy) {
              replaceWith(a1, /*isFold=*/false);
              return;
            }
            if (c1 && *c1 == ident && a0.getType() == resTy) {
              replaceWith(a0, /*isFold=*/false);
              return;
            }
          };

          if ((is32 && sym == "__nv_min") || (is64 && sym == "__nv_llmin")) {
            handleMinMax(/*isMin=*/true, /*isSigned=*/true);
            continue;
          }
          if ((is32 && sym == "__nv_umin") || (is64 && sym == "__nv_ullmin")) {
            handleMinMax(/*isMin=*/true, /*isSigned=*/false);
            continue;
          }
          if ((is32 && sym == "__nv_max") || (is64 && sym == "__nv_llmax")) {
            handleMinMax(/*isMin=*/false, /*isSigned=*/true);
            continue;
          }
          if ((is32 && sym == "__nv_umax") || (is64 && sym == "__nv_ullmax")) {
            handleMinMax(/*isMin=*/false, /*isSigned=*/false);
            continue;
          }

          if ((is32 && (sym == "__nv_mulhi" || sym == "__nv_umulhi")) ||
              (is64 && (sym == "__nv_mul64hi" || sym == "__nv_umul64hi"))) {
            bool isSigned = (sym == "__nv_mulhi" || sym == "__nv_mul64hi");
            if (c0 && c1) {
              llvm::APInt e0 = isSigned ? c0->sext(2 * w) : c0->zext(2 * w);
              llvm::APInt e1 = isSigned ? c1->sext(2 * w) : c1->zext(2 * w);
              llvm::APInt prod = e0 * e1;
              llvm::APInt hi = prod.lshr(w).trunc(w);
              replaceWith(emitIntConst(builder, loc, rIntTy, hi),
                          /*isFold=*/true);
              continue;
            }
            if ((c0 && c0->isZero()) || (c1 && c1->isZero()) ||
                (!isSigned && ((c0 && c0->isOne()) || (c1 && c1->isOne())))) {
              replaceWith(
                  emitIntConst(builder, loc, rIntTy, llvm::APInt::getZero(w)),
                  /*isFold=*/false);
              continue;
            }
            continue;
          }

          if (is32 && (sym == "__nv_mul24" || sym == "__nv_umul24")) {
            bool isSigned = sym == "__nv_mul24";
            if (c0 && c1) {
              if (isSigned) {
                int64_t sx = c0->trunc(24).sext(64).getSExtValue();
                int64_t sy = c1->trunc(24).sext(64).getSExtValue();
                int64_t prod = sx * sy;
                // `libdevice.10.bc` computes `__nv_mul24` with `mul nsw i32`;
                // only constant-fold when the product does not overflow i32.
                if (prod >= std::numeric_limits<int32_t>::min() &&
                    prod <= std::numeric_limits<int32_t>::max()) {
                  replaceWith(
                      emitIntConst(builder, loc, rIntTy,
                                   llvm::APInt(32, prod, /*isSigned=*/true)),
                      /*isFold=*/true);
                  continue;
                }
              } else {
                uint32_t ux =
                    static_cast<uint32_t>(c0->getZExtValue()) & 0xFFFFFFu;
                uint32_t uy =
                    static_cast<uint32_t>(c1->getZExtValue()) & 0xFFFFFFu;
                uint32_t prod = ux * uy;
                replaceWith(
                    emitIntConst(builder, loc, rIntTy, llvm::APInt(32, prod)),
                    /*isFold=*/true);
                continue;
              }
            }
            if ((c0 && (c0->getZExtValue() & 0xFFFFFFu) == 0) ||
                (c1 && (c1->getZExtValue() & 0xFFFFFFu) == 0)) {
              replaceWith(
                  emitIntConst(builder, loc, rIntTy, llvm::APInt::getZero(32)),
                  /*isFold=*/false);
              continue;
            }
            continue;
          }

          if (is32 && (sym == "__nv_hadd" || sym == "__nv_rhadd" ||
                       sym == "__nv_uhadd" || sym == "__nv_urhadd")) {
            if (c0 && c1) {
              llvm::APInt xr = *c0 ^ *c1;
              llvm::APInt out(32, 0);
              if (sym == "__nv_hadd")
                out = (*c0 & *c1) + xr.ashr(1);
              else if (sym == "__nv_rhadd")
                out = (*c0 | *c1) - xr.ashr(1);
              else if (sym == "__nv_uhadd")
                out = (*c0 & *c1) + xr.lshr(1);
              else
                out = (*c0 | *c1) - xr.lshr(1);
              replaceWith(emitIntConst(builder, loc, rIntTy, out),
                          /*isFold=*/true);
              continue;
            }
            if (a0 == a1 && a0.getType() == resTy) {
              replaceWith(a0, /*isFold=*/false);
              continue;
            }
            continue;
          }
        }

        // 5. Ternary integer libdevice functions (`__nv_byte_perm`, `__nv_sad`,
        //    `__nv_usad`).
        if (args.size() == 3 && isIntWidth(args[0].getType(), 32) &&
            isIntWidth(args[1].getType(), 32) &&
            isIntWidth(args[2].getType(), 32) && isIntWidth(resTy, 32)) {
          auto rIntTy = cast<cir::IntType>(resTy);
          Value a0 = args[0], a1 = args[1], a2 = args[2];
          auto c0 = getConstInt(a0, 32);
          auto c1 = getConstInt(a1, 32);
          auto c2 = getConstInt(a2, 32);

          if (sym == "__nv_byte_perm") {
            if (c2) {
              uint32_t rawSel =
                  static_cast<uint32_t>(c2->getZExtValue()) & 0xFFFFu;
              if ((rawSel & 0x8888u) != 0)
                continue;
              uint32_t sel = rawSel;
              if (c0 && c1) {
                uint32_t u0 = static_cast<uint32_t>(c0->getZExtValue());
                uint32_t u1 = static_cast<uint32_t>(c1->getZExtValue());
                uint8_t bytes[8] = {
                    static_cast<uint8_t>(u0 & 0xFFu),
                    static_cast<uint8_t>((u0 >> 8) & 0xFFu),
                    static_cast<uint8_t>((u0 >> 16) & 0xFFu),
                    static_cast<uint8_t>((u0 >> 24) & 0xFFu),
                    static_cast<uint8_t>(u1 & 0xFFu),
                    static_cast<uint8_t>((u1 >> 8) & 0xFFu),
                    static_cast<uint8_t>((u1 >> 16) & 0xFFu),
                    static_cast<uint8_t>((u1 >> 24) & 0xFFu),
                };
                uint32_t out = 0;
                for (unsigned i = 0; i < 4; ++i)
                  out |= static_cast<uint32_t>(bytes[(sel >> (4 * i)) & 7u])
                         << (8 * i);
                replaceWith(
                    emitIntConst(builder, loc, rIntTy, llvm::APInt(32, out)),
                    /*isFold=*/true);
                continue;
              }
              if (sel == 0x3210u && a0.getType() == resTy) {
                replaceWith(a0, /*isFold=*/false);
                continue;
              }
              if (sel == 0x7654u && a1.getType() == resTy) {
                replaceWith(a1, /*isFold=*/false);
                continue;
              }
            }
            continue;
          }

          if (sym == "__nv_sad" || sym == "__nv_usad") {
            if (c0 && c1 && c2) {
              uint32_t diff = 0;
              if (sym == "__nv_sad") {
                int64_t d = c0->getSExtValue() - c1->getSExtValue();
                diff = static_cast<uint32_t>(d < 0 ? -d : d);
              } else {
                uint32_t u0 = static_cast<uint32_t>(c0->getZExtValue());
                uint32_t u1 = static_cast<uint32_t>(c1->getZExtValue());
                diff = u0 >= u1 ? (u0 - u1) : (u1 - u0);
              }
              uint32_t out = diff + static_cast<uint32_t>(c2->getZExtValue());
              replaceWith(
                  emitIntConst(builder, loc, rIntTy, llvm::APInt(32, out)),
                  /*isFold=*/true);
              continue;
            }
            if (a0 == a1 && a2.getType() == resTy) {
              replaceWith(a2, /*isFold=*/false);
              continue;
            }
            continue;
          }
        }

        // 6. Exact FTZ-free FP bit-level and IEEE-754 libdevice helpers
        //    (`__nv_fabs`, `__nv_copysign{,f}`, `__nv_signbit{f,d}`,
        //    `__nv_isfinited`, `__nv_isnand`, `__nv_half2float`).
        //    FTZ-invariance gate: any future f32 rule added to this pass MUST
        //    verify that `libdevice.10.bc` has zero `__nvvm_reflect("FTZ")`
        //    checks in its body so behavior is identical under both
        //    `__CUDA_FTZ=0` and `__CUDA_FTZ=1`; FTZ-dependent single-precision
        //    functions (`__nv_fabsf`, `__nv_fmaf_rn`, `__nv_saturatef`, etc.)
        //    are intentionally excluded.
        auto getConstFPBits =
            [](Value v, unsigned expectedBits) -> std::optional<llvm::APInt> {
          auto cst = v.getDefiningOp<cir::ConstantOp>();
          if (!cst)
            return std::nullopt;
          auto fa = dyn_cast<cir::FPAttr>(cst.getValue());
          if (!fa)
            return std::nullopt;
          llvm::APInt bits = fa.getValue().bitcastToAPInt();
          if (bits.getBitWidth() != expectedBits)
            return std::nullopt;
          return bits;
        };

        if (args.size() == 1 && sym == "__nv_fabs" &&
            isa<cir::DoubleType>(args[0].getType()) &&
            isa<cir::DoubleType>(resTy)) {
          Value a0 = args[0];
          if (auto bits = getConstFPBits(a0, 64)) {
            llvm::APInt cleared =
                *bits & llvm::APInt(64, 0x7FFFFFFFFFFFFFFFULL);
            llvm::APFloat fp(llvm::APFloat::IEEEdouble(), cleared);
            auto cst = cir::ConstantOp::create(builder, loc,
                                               cir::FPAttr::get(resTy, fp));
            replaceWith(cst.getResult(), /*isFold=*/true);
            continue;
          }
          if (a0.getDefiningOp<cir::FAbsOp>()) {
            replaceWith(a0, /*isFold=*/false);
            continue;
          }
          if (auto cs = a0.getDefiningOp<cir::CopysignOp>()) {
            auto fa = cir::FAbsOp::create(builder, loc, resTy, cs.getLhs());
            replaceWith(fa.getResult(), /*isFold=*/false);
            continue;
          }
          auto fa = cir::FAbsOp::create(builder, loc, resTy, a0);
          replaceWith(fa.getResult(), /*isFold=*/false);
          continue;
        }

        if (args.size() == 2 && ((sym == "__nv_copysignf" &&
                                  isa<cir::SingleType>(args[0].getType()) &&
                                  isa<cir::SingleType>(args[1].getType()) &&
                                  isa<cir::SingleType>(resTy)) ||
                                 (sym == "__nv_copysign" &&
                                  isa<cir::DoubleType>(args[0].getType()) &&
                                  isa<cir::DoubleType>(args[1].getType()) &&
                                  isa<cir::DoubleType>(resTy)))) {
          unsigned bitsW = sym == "__nv_copysignf" ? 32 : 64;
          Value a0 = args[0], a1 = args[1];
          auto b0 = getConstFPBits(a0, bitsW);
          auto b1 = getConstFPBits(a1, bitsW);
          if (b0 && b1) {
            llvm::APInt signMask = llvm::APInt::getSignMask(bitsW);
            llvm::APInt outBits = (*b0 & ~signMask) | (*b1 & signMask);
            const llvm::fltSemantics &sem = bitsW == 32
                                                ? llvm::APFloat::IEEEsingle()
                                                : llvm::APFloat::IEEEdouble();
            llvm::APFloat fp(sem, outBits);
            auto cst = cir::ConstantOp::create(builder, loc,
                                               cir::FPAttr::get(resTy, fp));
            replaceWith(cst.getResult(), /*isFold=*/true);
            continue;
          }
          if (a0 == a1) {
            replaceWith(a0, /*isFold=*/false);
            continue;
          }
          auto cs = cir::CopysignOp::create(builder, loc, resTy, a0, a1);
          replaceWith(cs.getResult(), /*isFold=*/false);
          continue;
        }

        if (args.size() == 1 && isIntWidth(resTy, 32) &&
            ((sym == "__nv_signbitf" &&
              isa<cir::SingleType>(args[0].getType())) ||
             ((sym == "__nv_signbitd" || sym == "__nv_isfinited" ||
               sym == "__nv_isnand") &&
              isa<cir::DoubleType>(args[0].getType())))) {
          auto rIntTy = cast<cir::IntType>(resTy);
          Value a0 = args[0];
          bool isF32 = sym == "__nv_signbitf";
          unsigned bitsW = isF32 ? 32 : 64;
          if (auto bits = getConstFPBits(a0, bitsW)) {
            uint32_t out = 0;
            if (sym == "__nv_signbitf" || sym == "__nv_signbitd") {
              out = bits->isSignBitSet() ? 1u : 0u;
            } else if (sym == "__nv_isfinited") {
              constexpr uint64_t kExpMask = 0x7FF0000000000000ULL;
              out = ((bits->getZExtValue() & kExpMask) != kExpMask) ? 1u : 0u;
            } else {
              constexpr uint64_t kAbsMask = 0x7FFFFFFFFFFFFFFFULL;
              constexpr uint64_t kExpMask = 0x7FF0000000000000ULL;
              out = ((bits->getZExtValue() & kAbsMask) > kExpMask) ? 1u : 0u;
            }
            replaceWith(
                emitIntConst(builder, loc, rIntTy, llvm::APInt(32, out)),
                /*isFold=*/true);
            continue;
          }
          if ((sym == "__nv_signbitf" || sym == "__nv_signbitd") &&
              a0.getDefiningOp<cir::FAbsOp>()) {
            replaceWith(emitIntConst(builder, loc, rIntTy, llvm::APInt(32, 0)),
                        /*isFold=*/false);
            continue;
          }
          auto uTy =
              cir::IntType::get(mod.getContext(), bitsW, /*isSigned=*/false);
          Value raw =
              cir::CastOp::create(builder, loc, uTy, cir::CastKind::bitcast, a0)
                  .getResult();
          if (sym == "__nv_signbitf" || sym == "__nv_signbitd") {
            Value shAmt =
                emitIntConst(builder, loc, uTy, llvm::APInt(bitsW, bitsW - 1));
            Value sb = cir::ShiftOp::create(builder, loc, uTy, raw, shAmt,
                                            /*isShiftLeft=*/false)
                           .getResult();
            Value out = sb.getType() == rIntTy
                            ? sb
                            : cir::CastOp::create(builder, loc, rIntTy,
                                                  cir::CastKind::integral, sb)
                                  .getResult();
            replaceWith(out, /*isFold=*/false);
            continue;
          }
          constexpr uint64_t kExpMask = 0x7FF0000000000000ULL;
          constexpr uint64_t kAbsMask = 0x7FFFFFFFFFFFFFFFULL;
          auto boolTy = cir::BoolType::get(mod.getContext());
          Value cmpBool;
          if (sym == "__nv_isfinited") {
            Value maskC =
                emitIntConst(builder, loc, uTy, llvm::APInt(64, kExpMask));
            Value masked =
                cir::BinOp::create(
                    builder, loc, uTy, cir::BinOpKind::And, raw, maskC,
                    /*nuw=*/false, /*nsw=*/false,
                    /*saturated=*/false, cir::FastMathFlags::none,
                    cir::FPExceptionBehaviorAttr{}, cir::RoundingModeAttr{})
                    .getResult();
            cmpBool = cir::CmpOp::create(builder, loc, boolTy,
                                         cir::CmpOpKind::ne, masked, maskC)
                          .getResult();
          } else {
            Value absMaskC =
                emitIntConst(builder, loc, uTy, llvm::APInt(64, kAbsMask));
            Value expMaskC =
                emitIntConst(builder, loc, uTy, llvm::APInt(64, kExpMask));
            Value mag =
                cir::BinOp::create(
                    builder, loc, uTy, cir::BinOpKind::And, raw, absMaskC,
                    /*nuw=*/false, /*nsw=*/false,
                    /*saturated=*/false, cir::FastMathFlags::none,
                    cir::FPExceptionBehaviorAttr{}, cir::RoundingModeAttr{})
                    .getResult();
            cmpBool = cir::CmpOp::create(builder, loc, boolTy,
                                         cir::CmpOpKind::gt, mag, expMaskC)
                          .getResult();
          }
          Value out = cir::CastOp::create(builder, loc, rIntTy,
                                          cir::CastKind::bool_to_int, cmpBool)
                          .getResult();
          replaceWith(out, /*isFold=*/false);
          continue;
        }

        if (args.size() == 1 && sym == "__nv_half2float" &&
            isIntWidth(args[0].getType(), 16) && isa<cir::SingleType>(resTy)) {
          if (auto iv = getConstInt(args[0], 16)) {
            llvm::APFloat hp(llvm::APFloat::IEEEhalf(), *iv);
            if (!hp.isNaN()) {
              bool losesInfo = false;
              hp.convert(llvm::APFloat::IEEEsingle(),
                         llvm::APFloat::rmNearestTiesToEven, &losesInfo);
              replaceWith(emitFPConst(builder, loc, resTy, hp),
                          /*isFold=*/true);
              continue;
            }
          }
          auto intr = cir::LLVMIntrinsicCallOp::create(
              builder, loc, builder.getStringAttr("convert.from.fp16.f32"),
              resTy, args);
          replaceWith(intr.getResult(), /*isFold=*/false);
          continue;
        }

        // 7. Direct 1-op FTZ-free CUDA `libdevice.10.bc` NVVM intrinsic
        //    wrappers (`__nv_fma`, `__nv_floor`, `__nv_ceil`, `__nv_trunc{,f}`,
        //    `__nv_fmin`, `__nv_fmax`, `__nv_sqrt`, `__nv_d{add,mul,div,rcp,
        //    sqrt}_*`, `__nv_fmaf_ieee_*`, and exact rounding conversions).
        enum class TyKind : uint8_t { None, F32, F64, I32, I64 };
        auto matchTy = [](Type t, TyKind k) -> bool {
          switch (k) {
          case TyKind::None:
            return false;
          case TyKind::F32:
            return isa<cir::SingleType>(t);
          case TyKind::F64:
            return isa<cir::DoubleType>(t);
          case TyKind::I32:
            return isIntWidth(t, 32);
          case TyKind::I64:
            return isIntWidth(t, 64);
          }
          return false;
        };
        struct NvvmWrapEntry {
          llvm::StringLiteral libdev;
          llvm::StringLiteral intr;
          uint8_t arity;
          TyKind retTy;
          TyKind argTy;
        };
        static constexpr NvvmWrapEntry kWraps[] = {
            // Unary f64 -> f64
            {"__nv_floor", "nvvm.floor.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_ceil", "nvvm.ceil.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_trunc", "nvvm.trunc.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_rint", "nvvm.round.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_nearbyint", "nvvm.round.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_sqrt", "nvvm.sqrt.rn.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_dsqrt_rn", "nvvm.sqrt.rn.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_dsqrt_rz", "nvvm.sqrt.rz.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_dsqrt_rd", "nvvm.sqrt.rm.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_dsqrt_ru", "nvvm.sqrt.rp.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_rsqrt", "nvvm.rsqrt.approx.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_rcp64h", "nvvm.rcp.approx.ftz.d", 1, TyKind::F64,
             TyKind::F64},
            {"__nv_drcp_rn", "nvvm.rcp.rn.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_drcp_rz", "nvvm.rcp.rz.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_drcp_rd", "nvvm.rcp.rm.d", 1, TyKind::F64, TyKind::F64},
            {"__nv_drcp_ru", "nvvm.rcp.rp.d", 1, TyKind::F64, TyKind::F64},
            // Unary f32 -> f32 (FTZ-free in libdevice.10.bc)
            {"__nv_truncf", "nvvm.trunc.f", 1, TyKind::F32, TyKind::F32},
            {"__nv_rintf", "nvvm.round.f", 1, TyKind::F32, TyKind::F32},
            {"__nv_nearbyintf", "nvvm.round.f", 1, TyKind::F32, TyKind::F32},
            // Binary f64, f64 -> f64
            {"__nv_fmin", "nvvm.fmin.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_fmax", "nvvm.fmax.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_dadd_rn", "nvvm.add.rn.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_dadd_rz", "nvvm.add.rz.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_dadd_rd", "nvvm.add.rm.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_dadd_ru", "nvvm.add.rp.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_dmul_rn", "nvvm.mul.rn.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_dmul_rz", "nvvm.mul.rz.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_dmul_rd", "nvvm.mul.rm.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_dmul_ru", "nvvm.mul.rp.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_ddiv_rn", "nvvm.div.rn.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_ddiv_rz", "nvvm.div.rz.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_ddiv_rd", "nvvm.div.rm.d", 2, TyKind::F64, TyKind::F64},
            {"__nv_ddiv_ru", "nvvm.div.rp.d", 2, TyKind::F64, TyKind::F64},
            // Ternary f64 / IEEE f32 FMA
            {"__nv_fma", "nvvm.fma.rn.d", 3, TyKind::F64, TyKind::F64},
            {"__nv_fma_rn", "nvvm.fma.rn.d", 3, TyKind::F64, TyKind::F64},
            {"__nv_fma_rz", "nvvm.fma.rz.d", 3, TyKind::F64, TyKind::F64},
            {"__nv_fma_rd", "nvvm.fma.rm.d", 3, TyKind::F64, TyKind::F64},
            {"__nv_fma_ru", "nvvm.fma.rp.d", 3, TyKind::F64, TyKind::F64},
            {"__nv_fmaf_ieee_rn", "nvvm.fma.rn.f", 3, TyKind::F32, TyKind::F32},
            {"__nv_fmaf_ieee_rz", "nvvm.fma.rz.f", 3, TyKind::F32, TyKind::F32},
            {"__nv_fmaf_ieee_rd", "nvvm.fma.rm.f", 3, TyKind::F32, TyKind::F32},
            {"__nv_fmaf_ieee_ru", "nvvm.fma.rp.f", 3, TyKind::F32, TyKind::F32},
            // Exact rounding conversions
            {"__nv_double2int_rn", "nvvm.d2i.rn", 1, TyKind::I32, TyKind::F64},
            {"__nv_double2int_rz", "nvvm.d2i.rz", 1, TyKind::I32, TyKind::F64},
            {"__nv_double2int_rd", "nvvm.d2i.rm", 1, TyKind::I32, TyKind::F64},
            {"__nv_double2int_ru", "nvvm.d2i.rp", 1, TyKind::I32, TyKind::F64},
            {"__nv_double2uint_rn", "nvvm.d2ui.rn", 1, TyKind::I32,
             TyKind::F64},
            {"__nv_double2uint_rz", "nvvm.d2ui.rz", 1, TyKind::I32,
             TyKind::F64},
            {"__nv_double2uint_rd", "nvvm.d2ui.rm", 1, TyKind::I32,
             TyKind::F64},
            {"__nv_double2uint_ru", "nvvm.d2ui.rp", 1, TyKind::I32,
             TyKind::F64},
            {"__nv_double2ll_rn", "nvvm.d2ll.rn", 1, TyKind::I64, TyKind::F64},
            {"__nv_double2ll_rz", "nvvm.d2ll.rz", 1, TyKind::I64, TyKind::F64},
            {"__nv_double2ll_rd", "nvvm.d2ll.rm", 1, TyKind::I64, TyKind::F64},
            {"__nv_double2ll_ru", "nvvm.d2ll.rp", 1, TyKind::I64, TyKind::F64},
            {"__nv_llrint", "nvvm.d2ll.rn", 1, TyKind::I64, TyKind::F64},
            {"__nv_double2ull_rn", "nvvm.d2ull.rn", 1, TyKind::I64,
             TyKind::F64},
            {"__nv_double2ull_rz", "nvvm.d2ull.rz", 1, TyKind::I64,
             TyKind::F64},
            {"__nv_double2ull_rd", "nvvm.d2ull.rm", 1, TyKind::I64,
             TyKind::F64},
            {"__nv_double2ull_ru", "nvvm.d2ull.rp", 1, TyKind::I64,
             TyKind::F64},
            {"__nv_int2double_rn", "nvvm.i2d.rn", 1, TyKind::F64, TyKind::I32},
            {"__nv_uint2double_rn", "nvvm.ui2d.rn", 1, TyKind::F64,
             TyKind::I32},
            {"__nv_int2float_rn", "nvvm.i2f.rn", 1, TyKind::F32, TyKind::I32},
            {"__nv_int2float_rz", "nvvm.i2f.rz", 1, TyKind::F32, TyKind::I32},
            {"__nv_int2float_rd", "nvvm.i2f.rm", 1, TyKind::F32, TyKind::I32},
            {"__nv_int2float_ru", "nvvm.i2f.rp", 1, TyKind::F32, TyKind::I32},
            {"__nv_uint2float_rn", "nvvm.ui2f.rn", 1, TyKind::F32, TyKind::I32},
            {"__nv_uint2float_rz", "nvvm.ui2f.rz", 1, TyKind::F32, TyKind::I32},
            {"__nv_uint2float_rd", "nvvm.ui2f.rm", 1, TyKind::F32, TyKind::I32},
            {"__nv_uint2float_ru", "nvvm.ui2f.rp", 1, TyKind::F32, TyKind::I32},
            {"__nv_ll2float_rn", "nvvm.ll2f.rn", 1, TyKind::F32, TyKind::I64},
            {"__nv_ll2float_rz", "nvvm.ll2f.rz", 1, TyKind::F32, TyKind::I64},
            {"__nv_ll2float_rd", "nvvm.ll2f.rm", 1, TyKind::F32, TyKind::I64},
            {"__nv_ll2float_ru", "nvvm.ll2f.rp", 1, TyKind::F32, TyKind::I64},
            {"__nv_ull2float_rn", "nvvm.ull2f.rn", 1, TyKind::F32, TyKind::I64},
            {"__nv_ull2float_rz", "nvvm.ull2f.rz", 1, TyKind::F32, TyKind::I64},
            {"__nv_ull2float_rd", "nvvm.ull2f.rm", 1, TyKind::F32, TyKind::I64},
            {"__nv_ull2float_ru", "nvvm.ull2f.rp", 1, TyKind::F32, TyKind::I64},
            {"__nv_ll2double_rn", "nvvm.ll2d.rn", 1, TyKind::F64, TyKind::I64},
            {"__nv_ll2double_rz", "nvvm.ll2d.rz", 1, TyKind::F64, TyKind::I64},
            {"__nv_ll2double_rd", "nvvm.ll2d.rm", 1, TyKind::F64, TyKind::I64},
            {"__nv_ll2double_ru", "nvvm.ll2d.rp", 1, TyKind::F64, TyKind::I64},
            {"__nv_ull2double_rn", "nvvm.ull2d.rn", 1, TyKind::F64,
             TyKind::I64},
            {"__nv_ull2double_rz", "nvvm.ull2d.rz", 1, TyKind::F64,
             TyKind::I64},
            {"__nv_ull2double_rd", "nvvm.ull2d.rm", 1, TyKind::F64,
             TyKind::I64},
            {"__nv_ull2double_ru", "nvvm.ull2d.rp", 1, TyKind::F64,
             TyKind::I64},
        };
        for (const NvvmWrapEntry &e : kWraps) {
          if (sym != e.libdev)
            continue;
          if (args.size() != e.arity || !matchTy(resTy, e.retTy))
            break;
          bool argsOk = true;
          for (Value a : args) {
            if (!matchTy(a.getType(), e.argTy)) {
              argsOk = false;
              break;
            }
          }
          if (!argsOk)
            break;
          auto intr = cir::LLVMIntrinsicCallOp::create(
              builder, loc, builder.getStringAttr(e.intr), resTy, args);
          replaceWith(intr.getResult(), /*isFold=*/false);
          break;
        }
      }

      if (!changed)
        break;
    }
  }
};

} // namespace

std::unique_ptr<Pass> mlir::createNvvmLibdeviceSimplifyPass() {
  return std::make_unique<NvvmLibdeviceSimplifyPass>();
}
