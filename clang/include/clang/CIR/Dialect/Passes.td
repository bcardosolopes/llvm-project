//===----------------------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef CLANG_CIR_DIALECT_PASSES_TD
#define CLANG_CIR_DIALECT_PASSES_TD

include "mlir/Pass/PassBase.td"

def CIRCanonicalize : Pass<"cir-canonicalize"> {
  let summary = "Performs CIR canonicalization";
  let description = [{
    Perform canonicalizations on CIR and removes some redundant operations.

    This pass performs basic cleanup and canonicalization transformations that
    are not intended to affect CIR-to-source fidelity and high-level code
    analysis passes. Example transformations performed in this pass include
    empty scope cleanup, trivial `try` cleanup, redundant branch cleanup, etc.
    Those more "heavyweight" transformations and those transformations that
    could significantly affect CIR-to-source fidelity are performed in the
    `cir-simplify` pass.
  }];

  let constructor = "mlir::createCIRCanonicalizePass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRDeleteDeadLoops : Pass<"cir-delete-dead-loops", "cir::FuncOp"> {
  let summary = "Erase structured loops whose work nothing uses";
  let description = [{
    Erases a `cir.while`, `cir.do` or `cir.for` that carries the
    `mustprogress` loop hint and has no effect anyone can observe: each of
    its operations has no memory effect, or is a non-volatile, non-atomic
    load, or such a store into a local that nothing reads after the loop.
    Calls, atomics, inline assembly and throws keep the loop, and so do a
    `cir.return` or `cir.goto` in it. Functions with gotos, labels, indirect
    branches or coroutine suspension points are left alone. It is not in any
    default pipeline.
  }];
  let constructor = "mlir::createCIRDeleteDeadLoopsPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRDeadSlots : Pass<"cir-dead-slots", "cir::FuncOp"> {
  let summary = "Erase the locals that nothing reads";
  let description = [{
    Erases each `cir.alloca` whose memory nothing reads, with the stores,
    copies and memsets into it and its lifetime markers. Its address may pass
    through casts, member and element addresses, pointer strides and
    base-class addresses that only lead to such writes. A load, a copy out of
    it, a call or a store of the address keeps it. Volatile and atomic writes
    keep it.

    It erases source variables and the slots parameters are stored into, as
    LLVM's SROA does. A variable that the alloca records (`cir.debug_local`)
    or that `cir.debug.declare` declares on it gets, after each write, a
    `cir.debug.value` of the stored value, as mem2reg gives it, or of poison
    where the write is not a store of the whole slot. Debug information
    decides nothing. A fat object compiled with `-g` should also pass
    `-fclangir-fat-objects-debug-info` or `-fclangir-debug-info-at-cirgen`:
    without either, a lowering without the AST builds variables from the
    allocas that survive it, and loses those of the erased slots, as it loses
    those of the slots mem2reg promotes.

    With `keep-source-slots`, and in a coroutine, only the temporaries CIRGen
    and the lowering create go: a local that may be a source variable (`init`,
    or a name that is a source identifier), one a parameter is stored into, one
    copied from a local a parameter is stored into, and one with debug
    information stay. The lowering of a compile that describes its variables
    from the allocas that survive it sets it.
  }];
  let options = [
    Option<"keepSourceSlots", "keep-source-slots", "bool",
           /*default=*/"false",
           "Keep the locals that may be source variables or that parameters "
           "are stored into">,
  ];
  let constructor = "mlir::createCIRDeadSlotsPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIROverwrittenVPtrStores
    : Pass<"cir-overwritten-vptr-stores", "mlir::ModuleOp"> {
  let summary = "Erase the vtable pointer stores a constructor overwrites";
  let description = [{
    Erases, within a block, a store of a vtable address point into a vtable
    pointer, and a call to a constructor whose body only stores its class's
    address point into the vtable pointer of its `this`, when a later store
    into the same vtable pointer follows and nothing in between may read it:
    only address computations, operations without memory effects, and
    writes to other vtable pointers of the same object. This is the store
    a base constructor leaves before its derived class's constructor stores
    its own address point, which LLVM's pre-link pipeline erases after
    inlining the base constructor. Without it, the unit keeps naming the
    base's vtable, and the vtable's available_externally copy names the
    base's destructors and type information.

    A constructor with a VTT parameter is never such a constructor; a
    volatile or atomic store, a call with a cleanup region and a call to a
    definition another library may replace are kept. A constructor left only
    storing its own address point is one its callers drop in turn.
  }];
  let constructor = "mlir::createCIROverwrittenVPtrStoresPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRGenericCanonicalize
    : Pass<"cir-generic-canonicalize", "cir::FuncOp"> {
  let summary = "Canonicalize, keeping the blocks that only gotos or a switch "
                "reach";
  let description = [{
    Applies the canonicalization patterns and folders that `canonicalize`
    applies. MLIR's greedy driver erases every block that no block successor
    reaches. A block that only `cir.goto` reaches is such a block:
    `canonicalize` erases it with its `cir.label`. So is a block that holds a
    `cir.case` below the top level of its switch, which the switch enters past
    the ops before it, as in Duff's device: after a `break` or a `return`,
    CIRGen puts such a case in a block of its own. On a function without a
    `cir.label` or such a case this pass runs the same driver as
    `canonicalize`, with its default configuration. On a function with one it
    runs one round of the op-list driver, which erases no blocks, simplifies
    no regions and deduplicates no constants. There it roots nothing at an op
    whose regions hold a label or such a case, and folds nothing in a block
    that no block successor reaches: the verifier does not check dominance
    there, so a folder may never stop on such a block.
  }];
  let constructor = "mlir::createCIRGenericCanonicalizePass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRRecordCopies : Pass<"cir-record-copies", "cir::FuncOp"> {
  let summary = "Give whole-record loads and stores the forms clang emits";
  let description = [{
    On flat ClangIR, just before the conversion to the LLVM dialect, rewrites
    whole-record values so that none reaches the LLVM dialect as a
    first-class aggregate. A record-typed block argument becomes a local that
    each predecessor stores into. A load or store of an empty record goes. A
    store of a loaded record becomes `cir.copy`, where nothing between the
    load and the store may write the source, or, for a load used only there,
    may touch the destination. A store of `#cir.zero` becomes a memset, and a
    store of an undefined record goes. A
    member read of a loaded record becomes a load of the member, and a load
    that nothing uses goes.
  }];
  let constructor = "mlir::createCIRRecordCopiesPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRSimplify : Pass<"cir-simplify"> {
  let summary = "Performs CIR simplification and code optimization";
  let description = [{
    The pass performs semantics-preserving code simplifications and optimizations
    on CIR while maintaining strict program correctness.

    Unlike the `cir-canonicalize` pass, these transformations may reduce the IR's
    structural similarity to the original source code as a trade-off for improved
    code quality. This can affect debugging fidelity by altering intermediate
    representations of folded expressions, hoisted operations, and other
    optimized constructs.

    Example transformations include ternary expression folding and code hoisting
    while preserving program semantics.
  }];
  let constructor = "mlir::createCIRSimplifyPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"enableSelectAlgebra", "enable-select-algebra", "bool",
           /*default=*/"false",
           "Enable opt-in cir.select algebra (const-cond, same-arm, negated-"
           "cond swap, nested same-cond flattening, and integer min/max/clamp)">,
    Option<"enableCmpChainSimplify", "enable-cmp-chain-simplify", "bool",
           /*default=*/"false",
           "Enable opt-in integer comparison-chain simplification (reflexive/"
           "tautological folds, negated cmp inversion, and pairwise "
           "ConstantRange &&/|| merging)">,
  ];
}

def HierarchyDevirt : Pass<"cir-hierarchy-devirt", "mlir::ModuleOp"> {
  let summary = "Devirtualization and virtual function elimination from the "
                "class hierarchy table";
  let description = [{
    Reads the module's `cir.class_info` table and its
    `cir.vtable.load_virtual_fn` call sites, and needs no closed world.

    Devirtualization replaces a call site's slot load with its target's
    address when every possible dynamic type of the object puts the same
    function in the slot. The possible types come from the object pointer: a
    local object or a new-expression's result is its own complete class; a
    global, member or array element is its class, or one of the classes
    between the call's static class and it while its constructor or
    destructor runs. A static class with internal linkage is sealed: every
    class derived from it is in this module, so the candidates are those
    classes whose vtable the module can install. Pure virtual targets are
    ignored (calling one is undefined). A target that the module neither
    defines nor may reference without defining is not taken.

    Virtual function elimination nulls the slots of a local class's vtable
    that no call site, and no virtual member function pointer, can load:
    the slots its local classes introduce beyond those of any class with
    linkage outside the module.
  }];
  let constructor = "mlir::createHierarchyDevirtPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"devirt", "devirt", "bool", /*default=*/"true",
           "Devirtualize call sites">,
    Option<"vfe", "vfe", "bool", /*default=*/"false",
           "Null the dead slots of local classes' vtables">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark at each call site decided">,
    Option<"statsFile", "stats-file", "std::string", /*default=*/"\"\"",
           "Append one JSON line of counts per module to this file">,
    Option<"closedWorld", "closed-world", "bool", /*default=*/"false",
           "Assume no classes outside this module derive from classes in it">,
  ];
}

def HoistAllocas : Pass<"cir-hoist-allocas"> {
  let summary = "Hoist allocas to the entry of the function";
  let description = [{
    This pass hoist all non-dynamic allocas to the entry of the function.
    This is helpful for later code generation.
  }];
  let constructor = "mlir::createHoistAllocasPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRAddressCSE : Pass<"cir-address-cse", "cir::FuncOp"> {
  let summary = "Reuse identical address computations and plain casts";
  let description = [{
    CIRGen computes an address for every access, so a function repeats
    identical `cir.get_member`, `cir.get_element`, `cir.ptr_stride`,
    `cir.base_class_addr`, `cir.derived_class_addr`, `cir.vtable.get_vptr`
    and non-thread-local `cir.get_global` ops and identical plain casts
    (integral, bitcast, boolean, pointer and integer, array decay, address
    space; not floating-point ones). Lowered, they become identical
    getelementptrs and casts that LLVM's EarlyCSE removes. This pass
    replaces each such op with an identical one (same operands, attributes
    and result type; locations do not count) that dominates it: one earlier
    in its block or in a block of an op that holds it. Blocks of one region
    share nothing. Coroutines are left alone. Debug ops are not candidates
    and follow the value they describe.
  }];
  let constructor = "mlir::createCIRAddressCSEPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numReused", "ops-reused",
              "Ops replaced by an identical op that dominates them">,
  ];
}

def CIRPeephole : Pass<"cir-peephole", "cir::FuncOp"> {
  let summary = "Local simplifications on structured ClangIR";
  let description = [{
    Simplifications of the kinds LLVM's InstCombine makes after the
    conversion, for the link-time compile after `cir-structured-sccp` and
    before `cir-gvn`:

    - A constant, cast, member or stride address, or non-thread-local global
      address whose operands are defined outside the structured regions
      around it moves out of them (not out of handlers or cleanups), so
      that `cir-gvn` finds the equal one before it.
    - Casts its dialect folder folds; an integral cast of an integral cast
      that is one cast or none; a bitcast of a bitcast.
    - A pointer stride by zero.
    - A compare of an integer, boolean or pointer with itself; a compare of
      `bool_to_int(b)` with 0 or 1. A constant on the left of a commutative
      compare or binop moves to the right.
    - Selects their folder folds, and `select(c, true, false)`.
    - A result of `cir.if`, `cir.ternary` or `cir.scope` that every yield
      gives the same value from outside the op.
    - A `cir.ternary` of an integer, boolean, pointer or floating-point
      value whose regions only compute constants, casts, compares, selects,
      boolean nots and addresses becomes a `cir.select`.
    - An op without memory effects, regions or calls that nothing uses
      goes, with the ops only it used.

    With `fold-nots`, a boolean not of an integer, boolean or pointer
    compare that has no other use becomes the inverse compare, and a
    `cir.if`, `cir.ternary` or `cir.select` on a not takes the not's operand
    and swaps its regions or values (a `cir.if` without an else gets an
    empty then). With `narrow-compares`, a compare of two integral
    extensions from one type, or of one with a constant that type holds, is
    made on that type when the extension keeps the compare's order (a zero
    extension always; a sign extension for a signed result type or for
    equality), and an equality compare of two `bool_to_int` casts is made
    on the booleans.

    Nothing that has memory effects or may trap moves or goes. A function
    with control flow the regions do not describe (goto, labels, indirect
    branches, setjmp, a non-flat switch, coroutines) is left alone.
  }];
  let constructor = "mlir::createCIRPeepholePass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"maxIterations", "max-iterations", "unsigned", /*default=*/"4",
           "Most rounds of rewrites per function">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark for each function left alone, with why">,
    Option<"foldNots", "fold-nots", "bool", /*default=*/"false",
           "Fold boolean nots into the compares, ifs, ternaries and selects "
           "that use them">,
    Option<"narrowCompares", "narrow-compares", "bool", /*default=*/"false",
           "Compare values widened from one type on that type">,
  ];
  let statistics = [
    Statistic<"numHoisted", "values-moved-out",
              "Values moved out of the regions around them">,
    Statistic<"numCasts", "casts-folded", "Casts folded">,
    Statistic<"numStrides", "strides-folded", "Pointer strides by zero">,
    Statistic<"numCompares", "compares-folded", "Compares folded">,
    Statistic<"numSelects", "selects-folded", "Selects folded">,
    Statistic<"numSwapped", "operands-swapped",
              "Constants moved to the right of a commutative op">,
    Statistic<"numResults", "region-results-replaced",
              "Region results every yield gives the same value for">,
    Statistic<"numTernaries", "ternaries-to-selects",
              "cir.ternary made a cir.select">,
    Statistic<"numDeadOps", "dead-ops-erased",
              "Unused ops without memory effects erased">,
    Statistic<"numSkippedFunctions", "skipped-functions",
              "Functions left alone for their control flow">,
    Statistic<"numNots", "nots-folded",
              "Boolean nots folded into compares, ifs, ternaries and selects">,
    Statistic<"numNarrowed", "compares-narrowed",
              "Compares made on the narrow type of their operands">,
  ];
}

def StructuredMem2Reg : Pass<"cir-structured-mem2reg", "cir::FuncOp"> {
  let summary = "Promote locals to SSA values on structured ClangIR";
  let description = [{
    Promotes the locals of a function to SSA values while its control flow is
    still structured: loads and stores of a slot may sit anywhere under
    `cir.scope`, `cir.if`, `cir.ternary`, the loops, a flat `cir.switch`,
    `cir.try` and `cir.cleanup.scope`. MLIR's mem2reg gives a value only to
    the loads in the slot's own region.

    A value that leaves a `cir.if`, `cir.scope` or `cir.ternary` becomes a
    new result of the op (with `op-results`, the default). A slot is left in
    memory when promoting it needs a value that leaves another structured op
    through its results, or a loop-carried value. A function
    with goto, labels, indirect branches, asm goto, block addresses, a case
    label nested in a statement, or a coroutine is left alone.

    With `abi-safe-types` (the default), only bool, pointer, float, double
    and 8- to 64-bit integer locals are promoted, and none that
    CallConvLowering coerces an argument or result through: the rule for a
    function before CallConvLowering.
  }];
  let constructor = "mlir::createStructuredMem2RegPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"abiSafeTypesOnly", "abi-safe-types", "bool", /*default=*/"true",
           "Promote only the types and slots safe before CallConvLowering">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark for each slot left in memory, with why">,
    Option<"opResults", "op-results", "bool", /*default=*/"true",
           "Give cir.if, cir.scope and cir.ternary results for values that "
           "leave them">,
    Option<"forwardRecords", "forward-records", "bool", /*default=*/"false",
           "Before promoting, forward the one whole store into a record "
           "local to the whole loads, member loads and copies out of it that "
           "run after the store, and drop the local">,
    Option<"forwardRecordsAutoVarInit", "forward-records-auto-var-init",
           "bool", /*default=*/"false",
           "With forward-records, read a zero fill of "
           "-ftrivial-auto-var-init as the local's initial value: a read "
           "after the fill and before the store reads zero">,
    Option<"forwardMembers", "forward-members", "bool", /*default=*/"false",
           "After promoting, replace a scalar load of a member of a record "
           "local whose address does not escape with the value of the last "
           "store to that member, when the store runs before the load on "
           "every path and nothing between them writes the member">,
    Option<"forwardCopies", "forward-copies", "bool", /*default=*/"false",
           "With forward-members, also forward a cir.copy into such a "
           "local: a member load the copy reaches reads the same member of "
           "the copy's source right after the copy, and a local left with "
           "no reads is erased">,
    Option<"forwardCopiesWhole", "forward-copies-whole", "bool",
           /*default=*/"false",
           "With forward-copies, also give a whole read of such a local (a "
           "record load or a copy out of a struct of at most 16 bytes that "
           "calls pass by value) the value of the copy's source where the "
           "read runs, when nothing between the copy and the read may write "
           "memory, and repeat the forwarding until nothing changes, at most "
           "4 times">,
    Option<"splitCopies", "split-copies", "bool", /*default=*/"false",
           "After forwarding, split a cir.copy of a struct of at most 16 "
           "bytes whose scalar members cover every byte, from an argument "
           "into a local whose address goes to a call, into loads of the "
           "members and stores of them where the copy runs">,
  ];
  let statistics = [
    Statistic<"numPromoted", "promoted", "Slots promoted">,
    Statistic<"numForwardedRecords", "forwarded-records",
              "Record locals forwarded and dropped (forward-records)">,
    Statistic<"numForwardedRecordsWithFill", "forwarded-records-with-fill",
              "Of those, locals whose auto-init fill went with them "
              "(forward-records-auto-var-init)">,
    Statistic<"numForwardedMembers", "forwarded-members",
              "Member loads replaced with a stored value (forward-members)">,
    Statistic<"numAutoVarInitFills", "auto-var-init-fills",
              "Zero fills of -ftrivial-auto-var-init read as stores">,
    Statistic<"numForwardedCopies", "forwarded-copies",
              "Member loads replaced with a load of a copy's source "
              "(forward-copies)">,
    Statistic<"numErasedLocals", "erased-locals",
              "Record locals erased once nothing read them (forward-copies)">,
    Statistic<"numForwardedWhole", "forwarded-whole",
              "Whole reads replaced with a read of a copy's source "
              "(forward-copies-whole)">,
    Statistic<"numRetypedUnionPuns", "retyped-union-puns",
              "Union locals given an integer type of their size "
              "(-cir-structured-mem2reg-union-puns)">,
    Statistic<"numSplitCopies", "split-copies",
              "Copies from an argument split into member loads and stores "
              "(split-copies)">,
    Statistic<"numNewBlockArguments", "new-block-arguments",
              "Block arguments added">,
    Statistic<"numNewOpResults", "new-op-results",
              "Results added to cir.if, cir.scope and cir.ternary">,
    Statistic<"numRefusedType", "refused-type",
              "Slots left for their type or placement">,
    Statistic<"numRefusedUse", "refused-use",
              "Slots left for a use other than loads, stores and copies">,
    Statistic<"numRefusedRegionOp", "refused-region-op",
              "Slots left for an op whose control flow is not modeled">,
    Statistic<"numRefusedFunction", "refused-function",
              "Slots left in functions with unmodeled control flow">,
    Statistic<"numRefusedExitValue", "refused-exit-value",
              "Slots whose value would leave a structured op">,
    Statistic<"numRefusedLoopCarried", "refused-loop-carried",
              "Slots with a loop-carried value">,
    Statistic<"numRefusedCaseEntry", "refused-case-entry",
              "Slots whose value falls through between switch cases">,
    Statistic<"numRefusedMultiLevelExit", "refused-multi-level-exit",
              "Slots whose value leaves through a multi-level break">,
    Statistic<"numRefusedException", "refused-exception",
              "Slots a handler reads after its protected region changed it">,
    Statistic<"numRefusedDepth", "refused-depth",
              "Slots whose value is too many joins away">,
  ];
}

def StructuredIPSCCP : Pass<"cir-structured-ipsccp", "mlir::ModuleOp"> {
  let summary = "cir-structured-sccp on every function, with constants "
                "carried across calls";
  let description = [{
    Runs `cir-structured-sccp`, with the same options, on every function of
    the module, then carries constants across direct calls, and repeats on
    the functions that changed, at most `max-rounds` times.

    Only local functions take part: for any other linkage, the body in this
    unit may not be the one a call runs. A local function that is used only
    as the callee of direct calls, and whose every call passes the same
    constant for an argument, gets that constant for the argument. A local
    function whose every `cir.return` returns the same constant gives it to
    the result of each direct call in a function. Signatures do not change:
    the argument stays, unused, and the call stays.

    Functions with optnone and coroutines take part in neither direction,
    and no constant that names a thread-local variable crosses a call: a
    coroutine resumed on another thread would read that thread's variable.
  }];
  let constructor = "mlir::createStructuredIPSCCPPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"maxRounds", "max-rounds", "unsigned", /*default=*/"4",
           "Most rounds of carrying constants across calls">,
    Option<"maxIterations", "max-iterations", "unsigned", /*default=*/"4",
           "Most rounds of analysis and rewrite per function and round">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark for each function left alone, with why">,
    Option<"eraseDeadTailsOption", "erase-dead-tails", "bool",
           /*default=*/"false",
           "As cir-structured-sccp's erase-dead-tails">,
    Option<"evaluateCastsOption", "evaluate-casts", "bool",
           /*default=*/"false",
           "As cir-structured-sccp's evaluate-casts">,
    Option<"solverOnly", "solver-only", "bool", /*default=*/"false",
           "As cir-structured-sccp's solver-only">,
  ];
  let statistics = [
    Statistic<"numArguments", "arguments-replaced",
              "Arguments replaced with the constant every call passes">,
    Statistic<"numResults", "results-replaced",
              "Call results replaced with the constant the callee returns">,
    Statistic<"numRounds", "rounds", "Rounds across calls">,
    Statistic<"numValues", "values-replaced",
              "Values replaced with a constant">,
    Statistic<"numIfs", "ifs-folded",
              "cir.if replaced by the region it takes">,
    Statistic<"numTernaries", "ternaries-folded",
              "cir.ternary replaced by the region it takes">,
    Statistic<"numLoopsErased", "loops-erased",
              "cir.while and cir.for whose condition is false, erased">,
    Statistic<"numLoopsUnwrapped", "loops-unwrapped",
              "cir.do whose condition is false, replaced by its body">,
    Statistic<"numBranches", "branches-folded",
              "cir.brcond and cir.switch.flat made a cir.br">,
    Statistic<"numBlocks", "blocks-erased", "Blocks erased as unreachable">,
    Statistic<"numDeadOps", "dead-ops-erased",
              "Unused ops without memory effects erased">,
    Statistic<"numSkippedFunctions", "skipped-functions",
              "Functions left alone for their control flow">,
    Statistic<"numIterations", "iterations",
              "Rounds of analysis and rewrite">,
    Statistic<"numDeadTails", "dead-tails-erased",
              "Blocks whose ops after an op that cannot complete were erased">,
    Statistic<"numDeadTailOps", "dead-tail-ops-erased",
              "Ops erased after an op that cannot complete">,
    Statistic<"numSolverFree", "solver-free-rounds",
              "Rounds whose constants came from one forward pass">,
  ];
}

def FunctionAttrs : Pass<"cir-function-attrs", "mlir::ModuleOp"> {
  let summary = "Infer function and argument attributes from bodies";
  let description = [{
    What LLVM's pre-link infers with inferattrs, function-attrs and
    GlobalOpt, as ClangIR attributes that the lowering turns into LLVM's:

    - on a definition whose body is the code every call runs (LLVM's
      `isDefinitionExact`: not linkonce, weak, linkonce_odr, weak_odr,
      available_externally, or a preemptible external; not optnone or a
      coroutine): the memory effects (`memory` in the extra attributes:
      other, argument, inaccessible and errno memory, as LLVM's ModRefInfo
      codes) from each access's underlying object and each call's callee;
      `nofree`, `nosync`, `norecurse` and `willreturn` from the callees; all
      bottom-up over the components of the call graph, as LLVM's
      function-attrs computes them; and on pointer arguments `cir.noescape`
      (captures(none)),
      `cir.readonly`, `cir.writeonly` and `cir.readnone`, following every
      pointer based on the argument by LLVM's capture rules;
      `cir.initializes` (byte ranges as [lo, hi) pairs) for what the
      straight-line start of the body writes before reading it; and
      `cir.returned` where every return returns the argument;
    - the fast calling convention on a local, non-variadic function that only
      direct calls reach, and on those calls (`fast-cc`);
    - on a C library declaration LLVM knows, the attributes LLVM's
      inferattrs gives it (`lib-funcs`).

    A caller uses a callee's body only when it is exact; otherwise only the
    attributes the callee is declared with. Nothing is removed: an attribute
    already present stays, and memory effects narrow any already given.
  }];
  let constructor = "mlir::createFunctionAttrsPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"libFuncs", "lib-funcs", "bool", /*default=*/"true",
           "Give C library declarations the attributes LLVM's inferattrs "
           "gives them">,
    Option<"fastCC", "fast-cc", "bool", /*default=*/"true",
           "Use the fast calling convention for local functions that only "
           "direct calls reach">,
  ];
  let statistics = [
    Statistic<"numMemory", "memory", "Definitions given memory effects">,
    Statistic<"numNoFree", "nofree", "Definitions given nofree">,
    Statistic<"numNoSync", "nosync", "Definitions given nosync">,
    Statistic<"numNoRecurse", "norecurse", "Definitions given norecurse">,
    Statistic<"numWillReturn", "willreturn", "Definitions given willreturn">,
    Statistic<"numNoCapture", "noescape", "Arguments given captures(none)">,
    Statistic<"numReadOnly", "readonly", "Arguments given readonly">,
    Statistic<"numWriteOnly", "writeonly", "Arguments given writeonly">,
    Statistic<"numReadNone", "readnone", "Arguments given readnone">,
    Statistic<"numReturned", "returned", "Arguments given returned">,
    Statistic<"numInitializes", "initializes",
              "Arguments given initializes">,
    Statistic<"numFastCC", "fastcc", "Functions changed to fastcc">,
    Statistic<"numLibFuncs", "lib-funcs",
              "Library declarations given LLVM's attributes">,
  ];
}

def StructuredSCCP : Pass<"cir-structured-sccp", "cir::FuncOp"> {
  let summary = "Propagate constants through structured ClangIR and fold the "
                "control flow they decide";
  let description = [{
    Sparse conditional constant propagation while control flow is still
    structured, for the link-time compile after the inliner. MLIR's dataflow
    solver follows the region successors of `cir.if`, `cir.scope`,
    `cir.ternary`, the loops, a flat `cir.switch` and `cir.try`; integer
    `cir.binop`, `cir.shift` and `cir.cmp` are evaluated by the pass. Each
    value proven constant, region results included, becomes a `cir.const`.

    A `cir.if` or `cir.ternary` whose condition is constant is replaced by the
    region it takes: inlined when that region is one block ending in
    `cir.yield` with no stack slot, otherwise moved into a `cir.scope`. A
    `cir.while` or `cir.for` whose condition region only computes false is
    erased; such a `cir.do` is replaced by its body when no break or continue
    leaves that body. A `cir.brcond` or `cir.switch.flat` with a constant
    condition becomes a `cir.br`, and blocks nothing reaches are erased, as
    are unused ops without memory effects. The pass repeats until nothing
    changes, at most `max-iterations` times.

    With `erase-dead-tails`, the ops after an op that cannot complete go,
    and `cir.unreachable` ends their block: a `cir.scope`, `cir.if`,
    `cir.ternary` or `cir.do` none of whose regions reaches its end, because
    every path ends in `cir.unreachable` or `cir.trap` (as CIRGen emits after
    a noreturn call, a throw or `std::terminate`) or leaves by return, break
    or continue. This happens in the blocks of a function, a scope's body,
    an if, a ternary, a case, a loop's body and a try's body, inner blocks
    first, so that the region ops around them lose their ends in turn; never
    in a switch's body, whose cases the dispatch reaches. The op that cannot
    complete stays whole, with the cleanups and handlers in it, except that a
    `cir.do` whose body cannot complete is replaced by its body.

    With `evaluate-casts`, the analysis also evaluates `integral`,
    `int_to_bool`, `bool_to_int` and `ptr_to_bool` casts of constants
    before the folder of `cir.cast` sees them. A folder that folds
    only `integral` casts of a `cir.const`, so a `do { } while (0)` whose `0`
    reaches the condition through `int_to_bool` kept its loop; where a
    folder folds these casts, its cast-chain rule can still turn
    `int_to_bool(bool_to_int(c))` into a value that is not an operand.

    In a function whose regions each hold one block without arguments, no
    value flows around a loop except through memory, so one forward pass
    over the live regions in order computes what the dataflow solver would:
    the same live regions and the same constants, at a fraction of the cost.
    Such functions take that pass; others, and every function under
    `solver-only`, run the solver.

    A function with goto, labels, indirect branches, asm goto, block
    addresses, setjmp, a case label nested in a statement, or a coroutine is
    left alone: its blocks reachable only through a goto are not reachable
    for the region successors. So is a function with an op that names a
    region without blocks as a successor, which the dead-code analysis
    cannot enter.
  }];
  let constructor = "mlir::createStructuredSCCPPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"maxIterations", "max-iterations", "unsigned", /*default=*/"4",
           "Most rounds of analysis and rewrite per function">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark for each function left alone, with why">,
    Option<"eraseDeadTailsOption", "erase-dead-tails", "bool",
           /*default=*/"false",
           "Erase the ops after an op that cannot complete, such as a scope "
           "that ends in a noreturn call, and end the block with "
           "cir.unreachable">,
    Option<"evaluateCastsOption", "evaluate-casts", "bool",
           /*default=*/"false",
           "Evaluate integral, int_to_bool, bool_to_int and ptr_to_bool "
           "casts of constants in the analysis, before the cast folder">,
    Option<"solverOnly", "solver-only", "bool", /*default=*/"false",
           "Run the dataflow solver on every function, also where one "
           "forward pass computes the same">,
  ];
  let statistics = [
    Statistic<"numValues", "values-replaced",
              "Values replaced with a constant">,
    Statistic<"numIfs", "ifs-folded",
              "cir.if replaced by the region it takes">,
    Statistic<"numTernaries", "ternaries-folded",
              "cir.ternary replaced by the region it takes">,
    Statistic<"numLoopsErased", "loops-erased",
              "cir.while and cir.for whose condition is false, erased">,
    Statistic<"numLoopsUnwrapped", "loops-unwrapped",
              "cir.do whose condition is false, replaced by its body">,
    Statistic<"numBranches", "branches-folded",
              "cir.brcond and cir.switch.flat made a cir.br">,
    Statistic<"numBlocks", "blocks-erased", "Blocks erased as unreachable">,
    Statistic<"numDeadOps", "dead-ops-erased",
              "Unused ops without memory effects erased">,
    Statistic<"numSkippedFunctions", "skipped-functions",
              "Functions left alone for their control flow">,
    Statistic<"numIterations", "iterations",
              "Rounds of analysis and rewrite">,
    Statistic<"numDeadTails", "dead-tails-erased",
              "Blocks whose ops after an op that cannot complete were erased">,
    Statistic<"numDeadTailOps", "dead-tail-ops-erased",
              "Ops erased after an op that cannot complete">,
    Statistic<"numSolverFree", "solver-free-rounds",
              "Rounds whose constants came from one forward pass">,
  ];
}

def CIRSROA : Pass<"cir-sroa", "cir::FuncOp"> {
  let summary = "Split record and array locals into one local per member";
  let description = [{
    Splits each record or array alloca into one alloca per member that the
    function reaches, with MLIR's SROA and the CIR destructuring interfaces.
    A slot splits when each use names a member at a constant index:
    `cir.get_member`, `cir.get_element` with a constant index, a `cir.copy`
    of the whole slot, a `cir.libc.memset` of the whole slot to zero, and
    the lifetime and debug markers. A whole load whose value only goes to
    stores into other memory or to `cir.extract_member`, and a whole store
    of a loaded value or a constant, split too. Any other use of the slot's
    address keeps it whole, so the pass is safe before CallConvLowering.

    A split memset stores zero in each member, or sets the storage of a
    member that a typed store would not cover byte for byte (a union, a
    record with padding, a 3-element vector, a floating-point type narrower
    than its storage) with a memset of its own. A copy out of the slot keeps
    it whole unless a typed store of the whole slot writes every byte, at
    every depth: one copy per member would not write the destination's gap
    bytes, and mem2reg could turn a member's copy into a typed store that
    skips its padding. A record with explicit padding members counts as one
    with padding: a constant leaves those members undefined. Unions,
    incomplete records and arrays of more than 16 elements stay whole.

    A variable that the alloca records (`cir.debug_local`) or that
    `cir.debug.declare` declares describes each member's slot with a
    DW_OP_LLVM_fragment. Run a mem2reg after it to promote the new slots.

    With `max-slot-bytes=N`, a local larger than N bytes stays whole, so that
    the copies and memsets of a large record stay single copies and memsets
    rather than one per member.

    Two rules keep whole the locals whose split would only add copies. Both
    are on by default; the lowering's call of the pass after member-wise
    coercion turns them off.

    - `refuse-unsplit-copies`: a local with a `cir.copy` whose other side is
      neither a local that splits too nor memory an argument reaches stays
      whole, and so, in turn, does every local copied to or from it. Such a
      copy would become one load and store per member into memory that stays
      whole. A copy from or to an argument's memory splits, because mem2reg
      can then take the argument's members out of memory.
    - `whole-copy-slices`: a local, or a member's local after a split, that
      no member access reaches and that a `cir.copy` uses stays whole, so a
      byte array that only moves whole stays one copy. It splits anyway when
      argument data reaches it, in it or in a local that a chain of copies
      joins to it: a member store of a value an argument reaches, as when
      libc++ moves an `_AllocatorDestroyRangeReverse` through a temporary into
      an exception guard, or a copy from memory an argument reaches.

    Memory an argument reaches is the argument, or an address that member,
    base-class, cast, stride and pointer-load steps derive from it, at most
    16 steps from it. A parameter still held in its own local slot is not
    followed, such as a pointer parameter whose slot mem2reg keeps because
    the loaded pointer feeds a copy.
  }];
  let constructor = "mlir::createCIRSROAPass()";
  let dependentDialects = ["cir::CIRDialect", "mlir::LLVM::LLVMDialect"];
  let options = [
    Option<"maxSlotBytes", "max-slot-bytes", "uint64_t", /*default=*/"0",
           "Leave whole each local larger than this many bytes (0: no "
           "limit)">,
    Option<"refuseUnsplitCopies", "refuse-unsplit-copies", "bool",
           /*default=*/"true",
           "Leave whole a local with a cir.copy whose other side is not a "
           "local that splits too">,
    Option<"wholeCopySlices", "whole-copy-slices", "bool",
           /*default=*/"true",
           "Leave whole a local that only whole copies reach, unless argument "
           "data reaches it">,
  ];
  let statistics = [
    Statistic<"numDestructured", "destructured", "Slots split">,
    Statistic<"numWithMemoryBenefit", "with-memory-benefit",
              "Slots split that had members no one used">,
    Statistic<"maxSubelements", "max-subelements",
              "Most members of a slot that was split">,
    Statistic<"numRefusedCopies", "refused-unsplit-copies",
              "Slots left whole for a copy to or from memory that stays "
              "whole">,
  ];
}

def CIRFlatCFGCleanup : Pass<"cir-flat-cfg-cleanup", "cir::FuncOp"> {
  let summary = "Remove the blocks flattening leaves in flat ClangIR";
  let description = [{
    For flat ClangIR after `cir-goto-solver`. A `cir.brcond` on a constant
    becomes a `cir.br`, blocks that no edge reaches go, a block joins its
    single predecessor when that ends in a `cir.br` to it, and the
    predecessors of an argument-less block that holds only a `cir.br` branch
    to its destination. These are the blocks LLVM's SimplifyCFG removes after
    the conversion: scope continuations, the continuation chains of nested
    constructs, and `do {} while (0)`.

    It leaves alone a block holding a `cir.label`, a landing pad, the edges of
    `cir.try_call`, `cir.indirect_br` and `cir.asm.goto`, a branch with
    attributes, and a function that still holds a `cir.goto`. The conversion
    runs it first under `-cir-lower-flat-cfg-cleanup`.
  }];
  let options = [
    Option<"nothrowCalls", "nothrow-calls", "bool", /*default=*/"false",
           "Turn a cir.try_call that cannot unwind into a cir.call, as "
           "-cir-lower-flat-cfg-cleanup-nothrow-calls does">
  ];
  let constructor = "mlir::createCIRFlatCFGCleanupPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRFlattenCFG : Pass<"cir-flatten-cfg"> {
  let summary = "Produces flatten CFG";
  let description = [{
    This pass transforms CIR by inlining all the nested regions. Thus,
    the following conditions are true after the pass applied:
    - there are no nested regions in any function body
    - all the blocks in a function belong to the parent region
    In other words, this pass removes such CIR operations like IfOp, LoopOp,
    ScopeOp and etc. and produces a flat CIR.
  }];
  let constructor = "mlir::createCIRFlattenCFGPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def GotoSolver : Pass<"cir-goto-solver"> {
  let summary = "Replaces goto operations with branches";
  let description = [{
    This pass transforms CIR and replaces goto-s with branch
    operations to the proper blocks.
  }];
  let constructor = "mlir::createGotoSolverPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRGVN : Pass<"cir-gvn", "cir::FuncOp"> {
  let summary = "Value numbering and redundant load elimination on structured "
                "ClangIR";
  let description = [{
    Numbers the values of one function while its control flow is still
    structured, walking the dominance tree of every region: an op in a
    `cir.if`, `cir.scope`, `cir.ternary`, loop, `cir.switch`, `cir.try` or
    `cir.cleanup.scope` region reuses an equal value computed before it.
    Beyond CSE, it removes loads whose memory is unchanged since an earlier
    load or store of the same address and type, using only what the unit
    itself says: the ops' memory effects, a call's `side_effect`, and which
    locals never escape. A loop's or a case's region starts from what holds
    before the op minus everything the op may write. Handlers and cleanups
    are left as they are. Nothing moves: a later op only takes an earlier
    value, so no op crosses a `cir.try` or a cleanup. Volatile and atomic
    accesses are kept and stop forwarding.

    With `abi-safe-types` (the default), only loads of bool, pointer, float,
    double and 8- to 64-bit integers are replaced, a pointer load by a stored
    value only when no coerced access is reached through it, and no load in
    a function with _BitInt arguments or results: structured mem2reg's rule
    for a function before CallConvLowering.

    A function with goto, labels, indirect branches, asm goto, block
    addresses, setjmp, a case label nested in a statement, or a coroutine is
    left alone.
  }];
  let constructor = "mlir::createCIRGVNPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"memory", "memory", "bool", /*default=*/"true",
           "Remove redundant loads and forward stores to loads">,
    Option<"abiSafeTypes", "abi-safe-types", "bool", /*default=*/"true",
           "Replace only loads of the types and addresses safe before "
           "CallConvLowering">,
    Option<"maxClobberScan", "max-clobber-scan", "unsigned",
           /*default=*/"256",
           "Writes to scan between an access and a later load before giving "
           "up">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark at each op whose memory effects are not modeled">,
  ];
  let statistics = [
    Statistic<"numPure", "pure", "Ops without memory effects replaced">,
    Statistic<"numLoads", "loads", "Loads replaced by an earlier load">,
    Statistic<"numForwarded", "forwarded",
              "Loads replaced by the value an earlier store wrote">,
    Statistic<"numReadOnly", "read-only",
              "Read-only ops and pure calls replaced">,
    Statistic<"numRefusedFunction", "functions-refused",
              "Functions left for unmodeled control flow">,
  ];
}

def CIRTailMerge : Pass<"cir-tail-merge"> {
  let summary = "Merge duplicated cleanup tails on a flat CFG";
  let description = [{
    CIRGen emits a scope's cleanups inline at every exit edge, because at
    CIRGen time each early exit sits in its own region and cannot branch to a
    shared block. Classic codegen chains one shared cleanup block per scope
    depth instead. Once FlattenCFG has removed the regions, those copies are
    identical tails of blocks that share a successor, and this pass merges
    them back into one block.

    Only tails containing a call are merged: the payoff is dropping a cleanup
    handler back to a single call site, which is what decides whether the
    inliner takes it at -Oz. Tails made up entirely of lifetime markers are
    merged too, for the opposite reason: they cost nothing themselves, but one
    left on each exit edge blocks SimplifyCFG from folding exits that share a
    destination.
  }];
  let constructor = "mlir::createCIRTailMergePass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CIRSCCP : Pass<"cir-sccp"> {
  let summary = "Sparse conditional constant propagation on each function";
  let description = [{
    Runs MLIR's sparse conditional constant propagation on every `cir.func`:
    replaces each value proven constant with a `cir.const`, turns a
    `cir.brcond` or `cir.switch.flat` whose condition is proven constant into
    a `cir.br`, and erases the blocks that are then unreachable.

    It is intraprocedural and expects a flat CFG. Its value is after inlining,
    when a constant argument has been substituted into a callee; the CIR
    lowering of a merged library runs it there.
  }];
  let constructor = "mlir::createCIRSCCPPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def PointsToDiagnostic : Pass<"cir-points-to-diagnostics"> {
  let summary = "Dump points-to information";
  let description = [{
    This pass emits remarks for load and store operations containing the set
    of pointers that are potentially accessed by the operation. This is useful
    for debugging and understanding the points-to analysis.
    This pass relies on an intraprocedural, flow-insensitive points-to analysis.
    It only tracks function local state, i.e., stack objects.
    In the future, the analysis will support heap-allocated objects,
    flow-sensitivity, and interprocedural analysis.
  }];
  let constructor = "mlir::createPointsToDiagnosticPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def LiveObjectDiagnostic : Pass<"cir-live-object-diagnostics"> {
  let summary = "Dump live-object information";
  let description = [{
    Dump live-object information for all reads/writes in the function.
  }];
  let constructor = "mlir::createLiveObjectDiagnosticPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def CXXABILowering : Pass<"cir-cxxabi-lowering", "mlir::ModuleOp"> {
  let summary = "Lower abstract C++ operations to target-specific ABI form";
  let description = [{
    This pass lowers high-level operations that represent C++ constructs in a
    target-independent way to concrete, target specific operations.
  }];
  let constructor = "mlir::createCXXABILoweringPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def SregRangeSimplify : Pass<"cir-sreg-range-simplify", "mlir::ModuleOp"> {
  let summary = "Simplify integer ops using NVPTX sreg and launch-bound ranges";
  let description = [{
    Tracks sound `llvm::ConstantRange` bounds seeded by NVPTX special-register
    intrinsics (`tid`, `ntid`, `ctaid`, `nctaid`, `laneid`, `warpsize`,
    `lanemask.lt`), optional `nvvm.maxntid` kernel launch bounds, and
    dominating `cir.if` integer comparisons. Folds `warpsize` to 32,
    strength-reduces non-negative signed/unsigned `div`/`rem` by powers of two
    (or folds `0 <= lhs < C`), and constant-folds proven `cir.cmp` operations.
  }];
  let constructor = "mlir::createSregRangeSimplifyPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numWarpsizeFolded", "warpsize-folded",
              "nvvm.read.ptx.sreg.warpsize intrinsics folded to 32">,
    Statistic<"numDivRemSimplified", "div-rem-simplified",
              "Integer div/rem ops simplified from proven operand ranges">,
    Statistic<"numCmpsFolded", "cmps-folded",
              "Integer comparisons constant-folded from proven operand ranges">,
  ];
}

def RangePrefetch : Pass<"cir-range-prefetch", "mlir::ModuleOp"> {
  let summary = "Prefetch what members of later vector elements point to";
  let description = [{
    In a range-for over a `std::vector` of records whose body reads the
    buffer of a vector or string member, or the target of a pointer member,
    of the current element, prefetches the same memory for the element a
    few iterations ahead.
  }];
  let constructor = "mlir::createRangePrefetchPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numLoopsChanged", "loops-changed",
              "Range-for loops that got prefetches">,
    Statistic<"numPrefetches", "prefetches", "Prefetches inserted">,
  ];
}

def BranchlessBisect : Pass<"cir-branchless-bisect", "mlir::ModuleOp"> {
  let summary = "Search sorted integer ranges with selects, not branches";
  let description = [{
    Redirects calls to the standard library's `std::lower_bound`,
    `std::upper_bound` and `std::binary_search` on a contiguous range of an
    integer type, with the default comparison or `std::less`, to an
    internal function whose loop picks the next half with an unpredictable
    select. Both versions return the partition point that the standard
    requires the range to have.
  }];
  let constructor = "mlir::createBranchlessBisectPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numCallsRewritten", "calls-rewritten",
              "Binary search calls redirected to the select form">,
  ];
}

def MapLookupOpt : Pass<"cir-map-lookup-opt", "mlir::ModuleOp"> {
  let summary = "Fuse dominated hash-map contains/count and at/operator[] lookups";
  let description = [{
    Fuses dominated `contains(k)` / `count(k)` + `at(k)` / `operator[](k)`
    double lookups on vetted `folly::F14BasicMap` specializations into a single
    `F14Table::find` probe plus direct iterator value extraction when no
    intervening mutation or aliasing store occurs.
  }];
  let constructor = "mlir::createMapLookupOptPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numGuardsRewritten", "guards-rewritten",
              "Map contains/count guards rewritten to direct find+atEnd">,
    Statistic<"numAccessesFused", "accesses-fused",
              "Dominated map at/operator[] calls fused onto the guard lookup">,
  ];
}

def InferAddressSpaces : Pass<"cir-infer-address-spaces", "mlir::ModuleOp"> {
  let summary = "Propagate known specific pointer address spaces through CIR";
  let description = [{
    Propagates known specific pointer address spaces (`offload_local`,
    `offload_global`, `offload_constant`, `offload_private`, or non-zero
    `target_address_space`) across structured pointer operations, private
    non-escaping pointer slots, and direct calls to locally-bound helpers.
    Rewrites memory accesses and same-AS pointer comparisons to specific-AS
    pointers, eliminates round-trip `cir.cast address_space` ops, and folds
    NVPTX `nvvm.isspacep.*` predicates when sound.
  }];
  let constructor = "mlir::createInferAddressSpacesPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"specializeCalls", "specialize-calls", "bool", /*default=*/"true",
           "Clone and specialize locally-bound helpers whose direct calls "
           "pass specific-AS pointers">,
    Option<"maxClonesPerFunc", "max-clones-per-func", "unsigned",
           /*default=*/"4",
           "Maximum number of address-space specializations per function">,
    Option<"maxIterations", "max-iterations", "unsigned",
           /*default=*/"64",
           "Maximum intra-procedural dataflow iterations before bailing out "
           "conservatively">,
  ];
  let statistics = [
    Statistic<"numMemOpsRewritten", "mem-ops-rewritten",
              "Memory operations rewritten to specific address spaces">,
    Statistic<"numCastsFolded", "casts-folded",
              "Address-space casts and pointer comparisons simplified">,
    Statistic<"numPredicatesFolded", "predicates-folded",
              "NVPTX isspacep predicates constant-folded">,
    Statistic<"numFuncsSpecialized", "funcs-specialized",
              "Locally-bound helpers cloned for specific address spaces">,
    Statistic<"numCallsSpecialized", "calls-specialized",
              "Direct call sites rewritten to specialized clones">,
  ];
}


def LoweringPrepare : Pass<"cir-lowering-prepare"> {
  let summary = "Lower to more fine-grained CIR operations before lowering to "
    "other dialects";
  let description = [{
    This pass does preparation work for lowering to other dialects. For example,
    it may expand the global variable initialziation in a more ABI-friendly form.
  }];
  let constructor = "mlir::createLoweringPreparePass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def ABILowering : Pass<"cir-abi-lowering"> {
  let summary = "Expands ABI-dependent types and operations";
  let description = [{
    This pass expands ABI-dependent CIR types and operations to more "primitive"
    ABI-independent CIR types and operations according to the target ABI
    specification.

    Some CIR types, such as pointers to members, may have different layouts and
    representations under different target ABIs. This pass expands these types
    to their underlying representations as specified by the target ABI. For
    example, when targeting Itanium ABI, this pass will replace pointers to
    member functions with a struct with two ptrdiff_t fields.

    Similarly, some CIR operations may also behave differently under different
    target ABIs. This pass also expands these operations to more "primitive"
    CIR operations as specified by the target ABI.
  }];
  let constructor = "mlir::createABILoweringPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def FunctionDevirt : Pass<"cir-function-devirt"> {
  let summary = "Devirtualize std::function calls with known callables";
  let description = [{
    When a local std::function variable is constructed with a known callable
    (e.g., a lambda) and invoked in the same function, this pass replaces
    the indirect call through the type-erasure invoker with a direct call
    to the callable's operator(). This eliminates the null check, indirect
    call overhead, and enables inlining of the callable body.

    With interprocedural mode enabled, the pass also devirtualizes
    std::function parameters when the callee only invokes the parameter
    (never stores, returns, or passes it to another function). The caller's
    known callable type is propagated across the call boundary via function
    cloning and specialization.
  }];
  let constructor = "mlir::createFunctionDevirtPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [Option<"enableIPA", "ipa", "bool",
                        /*default=*/"false",
                        "Enable interprocedural function devirtualization">,
                 Option<"maxClonesPerFunction", "max-clones-per-function",
                        "unsigned", /*default=*/"4",
                        "Maximum number of IPA-specialized clones to create "
                        "per original callee function. Additional call sites "
                        "fall back to the indirect call.">,
                 Option<"maxClonesPerModule", "max-clones-per-module",
                        "unsigned", /*default=*/"100",
                        "Maximum number of IPA-specialized clones to create "
                        "across the entire module. Additional call sites "
                        "fall back to the indirect call.">,
                 Option<"emitMissedRemarks", "emit-missed-remarks", "bool",
                        /*default=*/"false",
                        "Emit a remark at every IPA rejection (useful for "
                        "diagnosing why the pass did not fire)">];
}

def MoveOpt : Pass<"cir-move-opt"> {
  let summary = "Optimize C/C++ move semantics";
  let description = [{
    When a local variable is being copied and is no longer used,
    the copy is replaced with a move, which may be more efficient.

    This analysis is done at the CIR level, which has sufficient
    structural information for this analysis. Roughly, the analysis is:
    1. Run a points-to analysis to find the set of objects that may be
       accessed by each pointer;
    2. Run a live-object analysis, using the results of (1), to determine
       at what point each object is last used;
    3. For each copy, check if the source object's last use is the copy
       itself, and if so, replace the copy with a move.

    Destructors of the moved-from object are elided by a separate pass,
    cir-dead-moved-from-dtor, which runs after this one.
  }];
  let constructor = "mlir::createMoveOptPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [Option<"enableCopyToMove", "copy-to-move", "bool",
                        /*default=*/"true",
                        "Enable copy-to-move transformation">];
}

def DeadMovedFromDtor : Pass<"cir-dead-moved-from-dtor"> {
  let summary = "Eliminate destructors of moved-from objects";
  let description = [{
    When the only operations on an object after it is moved from are
    destructor calls, those destructors are dead: a moved-from object of a
    standard library type holds no resource, so destroying it is a no-op.

    Unlike cir-move-opt this needs neither a points-to nor a live-object
    analysis -- it reasons about the use list of the moved-from pointer
    directly -- which is why the two are separate passes and why this one is
    cheap enough to enable on its own. It applies equally to moves the source
    already spelled with std::move and to moves cir-move-opt introduced, so
    the pipeline runs copy->move first.
  }];
  let constructor = "mlir::createDeadMovedFromDtorPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [Option<"enableIntra", "intra", "bool", /*default=*/"true",
                        "Enable intraprocedural dead moved-from destructor "
                        "elimination">,
                 Option<"enableIPA", "ipa", "bool", /*default=*/"false",
                        "Enable interprocedural dead moved-from destructor "
                        "elimination (callee-always-moves-param)">];
}

def RefcountOpt : Pass<"cir-refcount-opt"> {
  let summary = "Eliminate redundant shared_ptr refcount pairs";
  let description = [{
    When a shared_ptr is copy-constructed and then destroyed within the
    same scope with no aliasing escape in between, the atomic refcount
    increment (from copy) and decrement (from destruction) cancel out
    and can both be eliminated.

    This analysis reuses the points-to analysis and live-object analysis
    from the move optimization pass. The key checks are:
    1. The copy destination does not escape;
    2. No operation between copy and destruction observes the copy;
    3. The original shared_ptr remains alive throughout the copy's lifetime.

    Optionally, this pass can clone functions with guaranteed-safe
    parameters when some but not all callers can be optimized
    (multi-caller function cloning, Phase 2 cross-function elimination).
  }];
  let constructor = "mlir::createRefcountOptPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [Option<"enableXfuncClone", "xfunc-clone", "bool",
                        /*default=*/"false",
                        "Enable multi-caller function cloning for "
                        "cross-function refcount elimination">,
                 Option<"emitMissedRemarks", "emit-missed-remarks", "bool",
                        /*default=*/"false",
                        "Emit a remark at every safety-check rejection "
                        "(useful for diagnosing why the pass did not fire)">,
                 Option<"aggregates", "aggregates", "bool",
                        /*default=*/"false",
                        "Also make shared_ptr members of local aggregates "
                        "borrow their source on the paths that discard the "
                        "aggregate (see RefcountOptAggregates.cpp)">];
}

def CallConvLowering : Pass<"cir-call-conv-lowering"> {
  let summary = "Handle calling conventions for CIR functions";
  let description = [{
    This pass lowers CIR function definitions and calls according to the
    calling conventions for the target architecture. This pass is necessary
    to properly lower CIR functions to LLVM IR.
  }];
  let constructor = "mlir::createCallConvLoweringPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def SCFPrepare : Pass<"cir-mlir-scf-prepare"> {
  let summary = "Preparation work for SCF dialect lowering";
  let description = [{
    This pass prepares CIR for lowering to SCF dialect by canonicalizing
    loop induction variables and hoisting loop-invariant operations.
  }];
  let constructor = "mlir::createSCFPreparePass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def StructuredInliner : Pass<"cir-structured-inline", "mlir::ModuleOp"> {
  let summary = "Inline small callees on structured CIR";
  let description = [{
    Inlines small callees into their callers on structured CIR, before the
    passes that read structured loops and containers. The callee's body is
    cloned into a `cir.scope` that yields the returned value. A local of the
    callee that is stored once before every read and whose address is not
    taken, such as a parameter slot, is replaced by the stored value, and a
    scope left without locals merges into the enclosing block.

    A callee qualifies when its body is in the module and cannot be replaced
    at load time, it has one `cir.return`, at the end of its body, it does
    not call itself, and it weighs at most `threshold`: a call counts three,
    and constants, locals, their loads and stores, and lifetime markers
    count nothing. It must have no exception handling, cleanups, varargs,
    stack manipulation, function-local static initialization or vtable ops.
    A noexcept callee must not contain a call that may throw, and a callee
    with such a call is not inlined into a `try`. Functions of namespace std
    stay calls, except the comparisons, `max`, `min`, `abs`, `clamp` and the
    `unique_ptr` accessors. Calls the loop and container passes recognize
    stay calls. Inlining repeats `rounds` times, so a callee that shrinks
    below the threshold once its own callees are inlined is inlined too.

    The pass inlines the calls inside loops, or with `loops-only=false`
    every call. In the clang pipeline, `-mllvm -clangir-structured-inline`
    takes a policy, `-clangir-structured-inline-policy`: `fires`, the
    default, leaves the inlining to `cir-loop-opt`'s `inline` entry, which
    inlines a loop's calls only where the loop transforms then change the
    loop's code, and inlines nothing without `-clangir-loop-opt`; `loops`
    and `all` run this pass.

    With `policy=slot-a` the pass is the per-unit inliner of a link-time
    compile, run on the structured CIR the compile writes. It walks the call
    graph bottom-up and inlines every direct call to an `always_inline`
    callee, to a callee of at most `threshold` weighted size, and to a callee
    with one use that the unit may delete once unused: a local one, or a
    hidden linkonce_odr or available_externally one, as `cir-inline` does
    (`single-use`). It also inlines every call to such a callee whose uses
    are all direct calls when the inlined copies weigh no more than the
    callee and its calls, n * (size - 3) <= size for n calls, a call
    weighing 3 (`dead-callee`). An `optsize`
    or `minsize` caller takes only callees up to `optsize-threshold` or
    `minsize-threshold` weighted size, about the size of the call they
    replace. A caller past `max-caller-size` takes no more inlined code
    (with `no-growth-past-cap`, none but callees no bigger than their call),
    and calls within one strongly connected component stay calls. This policy
    also takes:

    - Records passed or returned by value. A record the module's
      `cir.record_abi` facts say is passed by address (not trivial for the
      purposes of calls) has the caller's temporary become the callee's
      parameter, and a returned one is constructed in place in the object
      the call's result initializes; other records are copied as values.
    - Returns from nested regions, in `always_inline` callees and callees
      with one use (`nested-returns`): each return sets a flag and leaves
      its region, and the code after a region that holds one runs only when
      the flag is clear.
    - Exception handling. A callee's `cir.try` and `cir.cleanup.scope` nest
      in the caller as they would in the callee. At a call that may unwind
      to a handler of the caller, each call of the inlined body that may
      throw unwinds there too; when the call has a cleanup, the inlined
      body runs in a synthetic `cir.try` whose unwind handler runs that
      cleanup once and resumes, as CIRGen emits code under active cleanups.
      A callee with a `cir.try` or a `cir.throw` stays a call in a cleanup
      scope, which FlattenCFG does not route through.
    - Debug locations: inlined code is located in its callee's frame,
      inlined at the call, as the flat-CIR inliner (`cir-inline`) does.

    By default (`keep-std-calls`) the calls to functions the std-library
    layer stamped (`cir.std`, which `-cir-std-tags-fat` writes on a fat
    object) stay calls, for the whole-app std-library passes; without
    whole-app passes, `keep-std-calls=false` inlines them like any other. Callees with vtable operations,
    `cir.dynamic_cast` or class information stay calls unless
    `inline-class-ops` is set. With `drop-unused`, discardable functions
    left without a reference are erased.
  }];
  let constructor = "mlir::createStructuredInlinerPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"threshold", "threshold", "unsigned", /*default=*/"10",
           "Largest weighted callee size to inline">,
    Option<"loopsOnly", "loops-only", "bool", /*default=*/"true",
           "Inline only calls inside a loop, whose bodies the loop pass "
           "then sees">,
    Option<"rounds", "rounds", "unsigned", /*default=*/"3",
           "Times to repeat inlining over the module">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark for each inlined call">,
    Option<"policy", "policy", "std::string", /*default=*/"",
           "Which calls to inline: `loops`, `all`, or `slot-a` (the "
           "compile's inliner of a link-time compile); empty follows "
           "`loops-only`">,
    Option<"optSizeThreshold", "optsize-threshold", "unsigned",
           /*default=*/"6",
           "With `policy=slot-a`, the largest callee the size rule inlines "
           "into an `optsize` caller">,
    Option<"minSizeThreshold", "minsize-threshold", "unsigned",
           /*default=*/"4",
           "With `policy=slot-a`, the largest callee the size rule inlines "
           "into a `minsize` caller: about the size of the call it replaces">,
    Option<"maxCallerSize", "max-caller-size", "unsigned",
           /*default=*/"20000",
           "With `policy=slot-a`, the weighted size past which a caller "
           "takes no more inlined code">,
    Option<"noGrowthPastCap", "no-growth-past-cap", "bool",
           /*default=*/"false",
           "With `policy=slot-a`, a caller past `max-caller-size` still "
           "takes a callee whose weighted size is not above its call's: "
           "inlining it does not grow the caller">,
    Option<"simplifyPipeline", "simplify-pipeline", "std::string",
           /*default=*/"\"\"",
           "With `policy=slot-a`, a `cir.func` pass pipeline run on the "
           "functions of each strongly connected component once the calls "
           "in them are inlined, before their callers size them, as LLVM's "
           "CGSCC pipeline simplifies a callee before its callers' inline "
           "cost; empty runs nothing">,
    Option<"keepStdCalls", "keep-std-calls", "bool", /*default=*/"true",
           "With `policy=slot-a`, keep the calls to functions the "
           "std-library layer stamped (`cir.std`), for the whole-app "
           "std-library passes">,
    Option<"keepStdCallsByName", "keep-std-calls-by-name", "bool",
           /*default=*/"false",
           "With `policy=slot-a`, keep every call to a function of namespace "
           "std, by its mangled name, for modules without the std-library "
           "stamps">,
    Option<"inlineClassOps", "inline-class-ops", "bool", /*default=*/"false",
           "With `policy=slot-a`, also inline callees that hold vtable "
           "operations or `cir.dynamic_cast`, or carry class information">,
    Option<"freeAddressing", "free-addressing", "bool", /*default=*/"true",
           "With `policy=slot-a`, count member and element addresses with "
           "constant indices, non-null base-class addresses and casts that "
           "change no bits as free in a callee's weighted size, as LLVM's "
           "inline cost does">,
    Option<"singleUse", "single-use", "std::string", /*default=*/"\"local\"",
           "With `policy=slot-a`, which callees with one use inline whatever "
           "their size: `local` (internal and private ones, as LLVM's "
           "inliner), `hidden` (also hidden linkonce_odr and "
           "available_externally ones, as `cir-inline`), `discardable` "
           "(every function a unit may delete once unused), or `none`">,
    Option<"dropUnused", "drop-unused", "bool", /*default=*/"false",
           "With `policy=slot-a`, erase the discardable functions left "
           "without a reference">,
    Option<"nestedReturns", "nested-returns", "std::string",
           /*default=*/"\"only-use\"",
           "With `policy=slot-a`, which callees with returns in nested "
           "regions inline: `always-inline` ones, also `only-use` ones (the "
           "single-use rule), or `all` that a rule takes">,
    Option<"deadCallee", "dead-callee", "bool", /*default=*/"false",
           "With `policy=slot-a`, also inline a callee the single-use rule "
           "could delete whose every use is a direct call, when inlining all "
           "of them and deleting it adds no weighted size">,
    Option<"castPointerArgs", "cast-pointer-args", "bool",
           /*default=*/"false",
           "With `policy=slot-a`, inline a call that passes a pointer to "
           "another pointee type than the callee's parameter, such as a "
           "derived object to a base destructor that a structor alias names, "
           "with a bitcast to the parameter's type">,
    Option<"callAccounting", "call-accounting", "std::string",
           /*default=*/"\"flat\"",
           "With `policy=slot-a`, how the size rule weighs calls: `flat` "
           "(a call in a callee weighs 3, and the call inlining removes is "
           "not credited) or `llvm` (as LLVM's inline cost: a call weighs "
           "one per argument plus 6, the removed call is credited the same, "
           "and a `minsize` caller takes callees up to 1), or "
           "`llvm-minsize` (`llvm` for `minsize` callers, `flat` for the "
           "others)">,
    Option<"alwaysInlineCleanups", "always-inline-cleanups", "bool",
           /*default=*/"false",
           "With `policy=slot-a`, also inline an always_inline callee called "
           "in a cleanup, as clang's AlwaysInliner does, unless its body may "
           "throw or has a `cir.try` or a cleanup scope">,
    Option<"cleanupCalls", "cleanup-calls", "bool", /*default=*/"false",
           "With `policy=slot-a`, also inline a destructor called in a "
           "cleanup when its body is straight-line code that cannot unwind: "
           "one block, no nested regions, no locals">,
    Option<"sccCalls", "scc-calls", "bool", /*default=*/"false",
           "With `policy=slot-a`, also inline a call to another function of "
           "the caller's call-graph SCC, as LLVM's CGSCC inliner does; a call "
           "to the caller itself stays a call, and calls the inlined bodies "
           "bring are not considered again">,
    Option<"constArgs", "const-args", "bool", /*default=*/"false",
           "With `policy=slot-a`, size a callee under the call's integer, "
           "bool and null pointer constant arguments, as LLVM's inline cost "
           "does: an op that folds to a constant, and the arm of a `cir.if` "
           "or `cir.ternary` whose condition folds, are not counted. A call "
           "an inlined body brings that takes such a constant from the call "
           "site is considered again, by that rule only">,
  ];

  let statistics = [
    Statistic<"numCallsSeen", "calls-seen",
              "Direct calls to defined functions that slot-a considered">,
    Statistic<"numAlwaysInline", "inlined-always-inline",
              "Calls to always_inline callees inlined">,
    Statistic<"numTrivial", "inlined-small",
              "Calls inlined because the callee is small">,
    Statistic<"numOnlyUse", "inlined-only-use",
              "Calls inlined because they are the callee's only use">,
    Statistic<"numDeadCallee", "inlined-dead-callee",
              "Calls inlined because inlining every call deletes the callee">,
    Statistic<"numAlwaysInlineKept", "always-inline-kept",
              "Calls to always_inline callees left as calls">,
    Statistic<"numRecordArgsForwarded", "record-args-forwarded",
              "Record arguments whose temporary became the parameter">,
    Statistic<"numResultsInPlace", "results-in-place",
              "Record results constructed in their destination">,
    Statistic<"numNestedReturnBodies", "nested-return-bodies",
              "Inlined bodies whose nested returns became exits">,
    Statistic<"numInvokeSites", "invoke-sites",
              "Inlined calls that may unwind to a handler of the caller">,
    Statistic<"numDropped", "functions-dropped",
              "Discardable functions erased once unreferenced">,
    Statistic<"numDefinitionsBefore", "definitions-before",
              "Function definitions before slot-a">,
    Statistic<"numDefinitionsAfter", "definitions-after",
              "Function definitions after slot-a">,
    Statistic<"numConstArgSized", "inlined-constant-args",
              "Calls the size rule took only under their constant arguments">,
    Statistic<"numConstArgBrought", "inlined-brought-constant-args",
              "Calls an inlined body brought that were inlined under the "
              "call site's constant arguments">,
  ];
}

def LoopOpt : Pass<"cir-loop-opt", "mlir::ModuleOp"> {
  let summary = "Transform structured C++ loops with C++ facts";
  let description = [{
    Recognizes the iteration space of structured `cir.for` loops from C++
    semantics, raises the loops a transform changes into `scf.for` with
    their CIR body kept, runs MLIR's loop utilities on them, and lowers them
    back to `cir.for` in the form CIRGen emits. Loops that no transform
    changes are left as they are.

    A loop qualifies when it is a counted loop over a local integer whose
    address is not taken, or a range-for or iterator loop whose iterators
    are pointers or libc++'s pointer wrapper iterator, with no break,
    continue, return or goto out of the body.

    Transforms (the `transforms` option lists them; `all` means every one):
    - `bounds`: hoist a bound that the loop cannot change (a container's
      `size()` or `end()`, a local that is not written) out of the condition,
      and replace a hardened `operator[](i)` call by an unchecked element
      address when `0 <= i < size()` holds by the loop's own bounds.
    - `licm`: move out of the loop a load that runs in every iteration,
      reads memory the loop cannot write, and is always readable (a member
      of `*this`, a reference, a global).
    - `object-model`, not part of `all`: also use that a vector of scalars
      wider than a byte holds no record object, so a store into it changes
      no other vector's header and no member of `*this`. C++ guarantees
      this, but code built without strict aliasing may use such a vector
      as raw storage.
    - `unroll`: fully unroll a loop with a constant trip count when the
      unrolled body is no larger than the loop under a size estimate.
    - `fuse`: fuse adjacent loops over the same iteration space when every
      dependence between them is at the same or an earlier iteration.
    - `interchange`: swap the loops of a perfect two-deep nest when no
      dependence changes order and the inner loop strides further through
      memory than the outer one. Trip counts may be symbolic; the inner
      bounds must not change in the nest. The dependence test solves each
      pair of accesses exactly over the distances the loops allow: up to
      the trip count when it is constant, any distance otherwise.
    - `array-bounds`, not part of `all`: also bound a loop's distances by
      the extent of an array that its accesses subscript, as C++ requires
      a subscript to stay inside its array. Code that runs past a row of a
      multi-dimensional array breaks this rule.
    - `parallel`: mark loops whose iterations touch disjoint memory with the
      `parallel` loop hint, which lowers to LLVM's parallel-accesses
      metadata.
    - `inline`, not part of `all`: inline small callees into a loop where
      that lets the transforms change the loop's code. Each outermost loop
      that holds a direct call is tried alone: its calls are inlined as
      `cir-structured-inline` would, the transforms run on a scratch copy,
      and the inlined loop is kept only if more fusions, interchanges or
      full unrolls fire than without it. A full unroll counts only if its
      unrolled estimate exceeds neither the loop as written nor the inlined
      loop, without `unroll-slack`. The transforms then run once on the
      result. `-mllvm -clangir-structured-inline` adds this entry, as its
      default policy, when the loop pass runs.
    - `callee-facts`, not part of `all`: read the bodies of small callees
      instead of treating their calls as opaque. A callee that loads and
      stores only its own locals, none of them volatile or atomic, makes no
      call and cannot trap touches nothing of the caller's; the pointer such a callee returns, computed
      from its arguments by member, element and pointer steps, decomposes
      like that address. The callee must run the body the module holds:
      weak, linkonce_any, extern_weak and common definitions are not read,
      and an external one must be dso_local or hidden.
    - `census`: emit one analysis remark per loop, before any change.
    - `remarks`: emit a remark for each change and each missed change.
  }];
  let constructor = "mlir::createLoopOptPass()";
  let dependentDialects = ["cir::CIRDialect", "mlir::scf::SCFDialect",
                           "mlir::arith::ArithDialect"];

  let options = [
    ListOption<"transforms", "transforms", "std::string",
               "Transforms to run: bounds, interchange, licm, unroll, fuse, "
               "parallel, inline, census, remarks, object-model, array-bounds, "
               "callee-facts or all">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark for each loop: what changed, or why not">,
    Option<"unrollMaxTrip", "unroll-max-trip", "unsigned", /*default=*/"8",
           "Largest trip count the unroll transform considers">,
    Option<"unrollSlack", "unroll-slack", "unsigned", /*default=*/"2",
           "Units the unrolled body may exceed the rolled loop by">,
    Option<"inlineThreshold", "inline-threshold", "unsigned",
           /*default=*/"10",
           "Largest weighted callee size `inline` inlines">,
  ];
}

def StdRaise : Pass<"cir-std-raise", "mlir::ModuleOp"> {
  let summary = "Stamp the semantic identity of libc++ functions";
  let description = [{
    Classifies every libc++ function of the module from its AST declaration
    and stamps the result as the discardable attribute cir.std (for example
    "basic_string.size"), and records the container records the module uses
    in the module attribute cir.std_records (family, short-string capacity).
    The stamps are plain attributes: they survive serialization, and passes
    that run without the AST classify calls through them. cir-std-strip
    removes them.
  }];
  let constructor = "mlir::createStdRaisePass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def TestSpecializeContext
    : Pass<"cir-test-specialize-context", "mlir::ModuleOp"> {
  let summary = "Write what the specialization context computes (tests)";
  let description = [{
    A test pass: treats the function named by `function` as a clone whose
    parameter `param` carries a fact, and writes the writers of that
    parameter's object, the values derived from it, and on each call
    whether no writer runs before it, as `cir.test.*` attributes.
  }];
  let constructor = "mlir::createTestSpecializeContextPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"function", "function", "std::string", /*default=*/"\"\"",
           "The function to read as a clone">,
    Option<"param", "param", "unsigned", /*default=*/"0",
           "The parameter that carries the fact">,
    Option<"escaped", "escaped", "bool", /*default=*/"false",
           "Whether the fact's object may have escaped">,
  ];
}

def TestSpecialize : Pass<"cir-test-specialize", "mlir::ModuleOp"> {
  let summary = "Clone callees under a given fact (tests)";
  let description = [{
    A test pass: for each direct call to the function named by `callee`,
    asks the specialization engine for a clone under one fact of kind `kind`
    about parameter `param`, taken as given, and points the call at it.
  }];
  let constructor = "mlir::createTestSpecializePass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"callee", "callee", "std::string", /*default=*/"\"\"",
           "The callee whose calls are specialized">,
    Option<"param", "param", "unsigned", /*default=*/"0",
           "The parameter the fact is about">,
    Option<"kind", "kind", "std::string", /*default=*/"\"short\"",
           "The fact's kind">,
    Option<"escaped", "escaped", "bool", /*default=*/"false",
           "Whether the fact's object may have escaped">,
  ];
}

def TestRegionSuccessors
    : Pass<"cir-test-region-successors", "mlir::ModuleOp"> {
  let summary = "Print the region successors of every region-branch op";
  let description = [{
    A test pass: for every function, prints whether
    `cir::hasUnmodeledControlFlow` holds; for every region-branch op, the
    successors named from its parent and from each terminator of its
    regions; and whether MLIR's dead code analysis finds the point after the
    op executable.
  }];
  let constructor = "mlir::createTestRegionSuccessorsPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def TestContainerState : Pass<"cir-test-container-state", "mlir::ModuleOp"> {
  let summary = "Write the container state analysis' facts on library calls";
  let description = [{
    A test pass: writes, on each classified library call on a tracked local
    std::string or std::vector, the facts the container state analysis
    holds before the call, as a `cir.test.container_facts` string. Runs in
    the pipeline only with `-mllvm -cir-test-container-state`.
  }];
  let constructor = "mlir::createTestContainerStatePass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def StdContainerOpt : Pass<"cir-std-container-opt", "mlir::ModuleOp"> {
  let summary = "Optimize std::string and std::vector calls from proven facts";
  let description = [{
    Runs a dataflow analysis of local std::string and std::vector objects
    over structured CIR (size intervals, capacity bounds, short-string
    representation, known contents, escape) and rewrites the calls the facts make
    redundant: size and comparison folds, short-string destructor
    elision, and clones of const members and copies of short strings. Calls to verified observers are marked
    side_effect(pure).
    Covered or dead reserve calls are deleted, and push_back calls a clone
    without the growth path where the capacity has room.
    That includes push_back in a loop whose trip count the reserved capacity
    covers.
    So does a vector that is not a local, such as a parameter or a member,
    when nothing but the loop's append writes outside the function's locals
    from the reserve to the end of the loop.
    A function defined in the module that receives a string known to be
    short or to hold a literal is replaced by a clone under those facts when
    the call is its only use.
  }];
  let constructor = "mlir::createStdContainerOptPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"trustConstRef", "trust-const-ref", "bool", /*default=*/"false",
           "Assume callees taking an object by const reference neither "
           "modify it nor keep its address">,
    Option<"markObserversPure", "mark-observers-pure", "bool",
           /*default=*/"true",
           "Mark calls to verified observers side_effect(pure)">,
    ListOption<"rewrites", "rewrites", "std::string",
           "The rewrite kinds to apply: pure, fold, short, reserve-covered, "
           "reserve-dead, push, push-loop, callee; all when empty">,
  ];
}

def TestStdClassify : Pass<"cir-test-std-classify", "mlir::ModuleOp"> {
  let summary = "Write the std-library layer's classification (tests)";
  let description = [{
    A test pass: writes on each cir.func the identity classifyFunction gives
    it (`cir.test.std_tag`), and on each cir.global the family of the record
    it holds, looking through arrays, as classifyStdRecord gives it from the
    module's cir.std_records (`cir.test.std_record`, with `:sso=<n>` when the
    short-string capacity is known).
  }];
  let constructor = "mlir::createTestStdClassifyPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def StdStrip : Pass<"cir-std-strip", "mlir::ModuleOp"> {
  let summary = "Remove the cir.std stamps";
  let constructor = "mlir::createStdStripPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def LifetimeCheck : Pass<"cir-lifetime-check"> {
  let summary = "Check lifetime safety and generate diagnostics";
  let description = [{
    This pass relies on a lifetime analysis pass and uses the diagnostics
    mechanism to report to the user. It does not change any code.

    A default ctor is specified but is solely in order to make
    tablegen happy, since this pass requires the presence of an ASTContext,
    one can set that up using `mlir::createLifetimeCheckPass(clang::ASTContext &)`
    instead.
  }];
  let constructor = "mlir::createLifetimeCheckPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    ListOption<"historyList", "history", "std::string",
               "List of history styles to emit as part of diagnostics."
               " Supported styles: {all|null|invalid}", "llvm::cl::ZeroOrMore">,
    ListOption<"remarksList", "remarks", "std::string",
               "List of remark styles to enable as part of diagnostics."
               " Supported styles: {all|pset}", "llvm::cl::ZeroOrMore">,
    Option<"historyLimit", "history_limit", "unsigned", /*default=*/"1",
           "Max amount of diagnostics to emit on pointer history">
  ];
}

def IdiomRecognizer : Pass<"cir-idiom-recognizer"> {
  let summary = "Raise calls to C/C++ libraries to CIR operations";
  let description = [{
    This pass recognize idiomatic C++ usage and incorporate C++ standard
    containers, library functions calls, and types into CIR operation,
    attributes and types.

    Detections done by this pass can be inspected by users by using
    remarks. Currently supported are `all` and `found-calls`.
  }];
  let constructor = "mlir::createIdiomRecognizerPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    ListOption<"remarksList", "remarks", "std::string",
               "Diagnostic remarks to enable"
               " Supported styles: {all|found-calls}", "llvm::cl::ZeroOrMore">,
  ];
}

def MakeSharedStackPromo : Pass<"cir-make-shared-stack-promo"> {
  let summary = "Promote non-escaping make_shared calls to stack allocation";
  let description = [{
    When a std::make_shared<T>() call produces a shared_ptr that never escapes
    the current function and no weak references exist, this pass replaces the
    heap allocation with a stack alloca, eliminates refcount operations, and
    replaces vtable-dispatched destruction with a direct destructor call.

    This optimization eliminates:
    - Heap allocation (operator new) and deallocation (operator delete)
    - Refcount initialization (strong=1, weak=1)
    - Atomic refcount decrements
    - Virtual dispatch for _M_dispose and _M_destroy
    - __libc_single_threaded checks

    Safety: The pass is conservative. It will not promote if it cannot prove
    the shared_ptr does not escape, if weak_ptr references exist, or if T
    inherits from enable_shared_from_this.

    This pass depends on IdiomRecognizer having annotated shared_ptr member
    functions with correct side-effect attributes (Pure/Const) so that escape
    analysis does not conservatively reject every make_shared call.
  }];
  let constructor = "mlir::createMakeSharedStackPromoPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"maxPromotionSize", "max-promotion-size", "unsigned",
           /*default=*/"128",
           "Largest managed object, in bytes, to promote to the stack (a "
           "promoted object has no control block). Larger objects keep "
           "make_shared.">
  ];
}

def LibOpt : Pass<"cir-lib-opt"> {
  let summary = "Optimize C/C++ library calls";
  let description = [{
    By using higher level information from `cir-idiom-recognize`, this pass
    apply transformations to CIR based on specific C/C++ library semantics.

    Transformations done by this pass can be inspected by users by using
    remarks. Currently supported are `all` and `transforms`.
  }];
  let constructor = "mlir::createLibOptPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    ListOption<"remarksList", "remarks", "std::string",
               "Diagnostic remarks to enable"
               " Supported styles: {all|transforms}", "llvm::cl::ZeroOrMore">,
  ];
}

def VectorReserveOpt : Pass<"cir-vector-reserve-opt"> {
  let summary = "Eliminate redundant capacity checks after vector::reserve";
  let description = [{
    When a std::vector's reserve() is followed by push_back/emplace_back calls
    that are provably within the reserved capacity, this pass eliminates the
    redundant capacity checks and dead reallocation paths from each push_back.

    The pass performs a forward intraprocedural analysis to track vector capacity
    state through reserve() calls, and verifies that subsequent push_back calls
    cannot exceed the reserved capacity. It operates on structured CIR (before
    CFG flattening) to leverage loop structure for trip count analysis.
  }];
  let constructor = "mlir::createVectorReserveOptPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def LibcxxRedundantChecks
    : Pass<"cir-libcxx-redundant-checks", "mlir::ModuleOp"> {
  let summary = "Remove libc++ hardening checks that the compiler proves";
  let description = [{
    Removes the traps of libc++ hardening checks whose condition follows from
    a libc++ guarantee or from what the caller knows, and keeps every other
    check:

    - the "would read out of bounds" guards of the unguarded scans in
      std::sort and std::nth_element, in a function whose comparator is a
      key comparison, which is a strict weak order: `key(a) < key(b)` or
      `>`, the same field path on both sides (fields read directly or through
      getters that return a field), and a key that is an integer or a
      pointer, an enumeration under the built-in operator, a std string, or
      a std pair, tuple or `std::tie` of integers, pointers and strings;
    - the `len <= PTRDIFF_MAX` check of `basic_string_view(const C *, size_t)`
      at call sites whose length is the size() of a std::basic_string,
      basic_string_view, vector or array, a constant, or a zero-extended
      narrower unsigned value; those calls go to a private copy of the
      constructor without the check;
    - the `index < size()` check of operator[] and the `!empty()` check of
      front() and back() of a std::vector, basic_string, basic_string_view,
      array or span, where the caller proves it: in the body of a counted
      loop `for (i = lb; i < c.size(); ++i)` that does not change c's size,
      `c[i]`, `c[i - k]` and `c[k]` for constants k <= lb, and c.front() and
      c.back(); and where the container layer's size facts give c more than
      k elements for `c[k]`, or one for front() and back(). Those calls go
      to a private copy of the accessor without the check.

    A check is recognized from the AST of the function that holds it: the
    `__builtin_verbose_trap` call, the outermost `_LIBCPP_ASSERT_*` macro it
    was expanded from, and its message. The pass needs the AST and does
    nothing without it.
  }];
  let constructor = "mlir::createLibcxxRedundantChecksPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let statistics = [
    Statistic<"numSortGuards", "sort-guards",
              "Sort and nth_element guards removed">,
    Statistic<"numStringViewLengthChecks", "string-view-length-checks",
              "string_view length checks removed from private copies">,
    Statistic<"numStringViewLengthCalls", "string-view-length-calls",
              "string_view constructor calls sent to a copy without the check">,
    Statistic<"numAccessorChecks", "accessor-checks",
              "Element-access checks removed from private accessor copies">,
    Statistic<"numIndexCalls", "index-calls",
              "operator[] calls sent to a copy without the check">,
    Statistic<"numNonEmptyCalls", "non-empty-calls",
              "front() and back() calls sent to a copy without the check">,
  ];
}

def CIRSymbolDCE : Pass<"cir-symbol-dce", "mlir::ModuleOp"> {
  let summary = "Erase the functions and variables nothing live references";
  let description = [{
    Erases the module's definitions with local, linkonce or
    available_externally linkage, its aliases with such linkage and its
    declarations when nothing live references them, as LLVM's GlobalDCE
    erases them from LLVM IR. The roots are GlobalDCE's: definitions with any
    other linkage, the module attributes that become appending globals (the
    used and compiler-used lists, the constructor and destructor lists, the
    annotations), constructors and destructors, and variables whose dynamic
    initializer or destructor is still in their regions. A live member of a
    comdat keeps the whole comdat (`comdat`, named by `comdat_name` or by the
    symbol). Top-level operations other than functions, variables and aliases
    keep what they name and are never erased. A string attribute that spells
    a symbol's name counts as a reference to it, since ClangIR names some
    symbols by string (the constructor list, the annotations). Debug
    information does not count: the LLVM dialect's debug information
    attributes, the `cir.debug*` attributes and the module's `llvm.di_*`
    and `llvm.dbg.*` lists name functions by their linkage names, and a
    function only they name goes, as without debug information. No virtual
    function elimination is done.

    With `linkonce=false`, linkonce definitions stay: an object whose symbol
    table the linker reads was written from another module may offer them,
    and the linker may pick that copy.
  }];
  let constructor = "mlir::createCIRSymbolDCEPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"linkonce", "linkonce", "bool", /*default=*/"true",
           "Erase linkonce definitions nothing live references">,
  ];
  let statistics = [
    Statistic<"numErasedFunctions", "erased-functions",
              "Function definitions erased">,
    Statistic<"numErasedVariables", "erased-variables",
              "Variable definitions erased">,
    Statistic<"numErasedAliases", "erased-aliases", "Aliases erased">,
    Statistic<"numErasedDeclarations", "erased-declarations",
              "Declarations erased">,
  ];
}

def CIRGlobalOpt : Pass<"cir-global-opt", "mlir::ModuleOp"> {
  let summary = "Fold variables of local linkage that only loads and stores use";
  let description = [{
    Three of LLVM GlobalOpt's rules, for a variable of internal or private
    linkage with an integer, boolean or pointer type, no thread-local model,
    section, comdat, annotations, address space or constructor or destructor
    region, whose name only `cir.get_global` ops reference, and whose
    addresses only plain (not volatile, not atomic) loads and stores of its
    own type use:

    - When nothing loads it, its stores go, then the variable.
    - When every store stores its initializer, every load gives the
      initializer; then the stores and the variable go.
    - When it starts null, every store stores one other constant (a
      `cir.const` or the address of a function or variable) and every
      loaded value is only called as the callee of a `cir.call` that does
      not also pass it, every load gives that constant, since calling null
      is undefined; then the stores and the variable go.

    A CPU dispatch pointer (`static fn *p = NULL;` set by a function that
    picks the one implementation compiled for the target) is the common
    case. Debug ops do not count as uses, and lose the values that go.

    With `static-ctors=true`, the pass first evaluates the unit's static
    constructors as LLVM's GlobalOpt does in the pre-link pipeline (see
    StaticCtors.h). `rules=none` leaves out the three rules above, which
    `rules=all`, the default, runs. Each constructor's evaluation runs at
    most `static-ctors-loop-budget` loop iterations and
    `static-ctors-op-budget` operations; past either it fails, and the
    constructor stays. A fold that ran a loop may make at most
    `static-ctors-loop-nonzero-bytes` bytes non-zero (no limit by default). A fold that wrote a
    record into a variable, copied through an alloca or ran a loop must
    write only the variable whose initializer ran ([basic.start.static]p3).

    With `aliases=true`, the pass then does LLVM GlobalOpt's
    OptimizeGlobalAliases until it changes nothing: the uses of a
    module-local alias of a module-local object name the object, a local
    alias that nothing else references goes, and a local object that only
    its alias names takes the alias's name and linkage. With
    `canonicalize-aliases=true`, it then does LLVM's CanonicalizeAliasesPass,
    which classic runs at the end of the pre-link pipeline: an alias of an
    alias names the object at the end of the chain. An alias that something
    else names, or whose uses would need more than pointer bitcasts to name
    the object, stays (see GlobalOptAliases.cpp).
  }];
  let constructor = "mlir::createCIRGlobalOptPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"rules", "rules", "std::string", /*default=*/"\"all\"",
           "The variable rules to run: all or none">,
    Option<"staticCtors", "static-ctors", "bool", /*default=*/"false",
           "Evaluate the unit's static constructors">,
    Option<"loopBudget", "static-ctors-loop-budget", "unsigned",
           /*default=*/"4096",
           "Loop iterations one constructor's evaluation may run">,
    Option<"opBudget", "static-ctors-op-budget", "unsigned",
           /*default=*/"1000000",
           "Operations one constructor's evaluation may run">,
    Option<"loopNonZeroBytes", "static-ctors-loop-nonzero-bytes", "unsigned",
           /*default=*/"~0u",
           "Bytes a fold that ran a loop may make non-zero (default: no "
           "limit; size rule v3.3 and the slot judge the trade)">,
    Option<"aliases", "aliases", "bool", /*default=*/"false",
           "Replace the uses of module-local aliases, as GlobalOpt's "
           "OptimizeGlobalAliases">,
    Option<"canonicalizeAliases", "canonicalize-aliases", "bool",
           /*default=*/"false",
           "Point every alias at the end of its chain, as "
           "CanonicalizeAliasesPass">,
  ];
  let statistics = [
    Statistic<"numErasedVariables", "erased-variables", "Variables erased">,
    Statistic<"numFoldedLoads", "folded-loads",
              "Loads replaced by the constant they give">,
    Statistic<"numErasedStores", "erased-stores", "Stores erased">,
    Statistic<"numCtorsEvaluated", "ctors-evaluated",
              "Static constructors evaluated">,
    Statistic<"numAtExitRemoved", "atexit-removed",
              "Registrations of empty destructors removed">,
    Statistic<"numLoopBudgetRefused", "ctors-loop-budget",
              "Constructors refused at the loop budget">,
    Statistic<"numOpBudgetRefused", "ctors-op-budget",
              "Constructors refused at the operation budget">,
    Statistic<"numNonZeroRefused", "ctors-loop-nonzero",
              "Constructors refused for a loop's non-zero bytes">,
    Statistic<"numP3Refused", "ctors-p3",
              "Constructors a shape class decided that write another variable">,
    Statistic<"numLoopNonZeroBytes", "ctors-loop-nonzero-bytes",
              "Non-zero bytes the evaluated loop folds created">,
    Statistic<"numAliasesResolved", "aliases-resolved",
              "Aliases whose uses now name their object">,
    Statistic<"numAliasesRemoved", "aliases-removed", "Aliases erased">,
    Statistic<"numAliasesKeptUnknownUse", "aliases-kept-unknown-use",
              "Aliases kept for a reference the pass does not rewrite">,
    Statistic<"numAliasesKeptType", "aliases-kept-type",
              "Aliases kept for a use of another type">,
    Statistic<"numAliasesCanonicalized", "aliases-canonicalized",
              "Aliases pointed at the end of their chain">,
  ];
}

def CIRJumpTableToSwitch : Pass<"cir-jump-table-to-switch", "cir::FuncOp"> {
  let summary = "Turn a call through a small constant function table into a "
                "switch of direct calls, as LLVM's JumpTableToSwitch does";
  let description = [{
    Does on structured ClangIR what LLVM's JumpTableToSwitch does in the
    pre-link function simplification pipeline, which some Android builds
    enable (`-enable-jump-table-to-switch`): a call through a function
    pointer loaded from a small constant table, as libc++'s `std::variant`
    visitation emits, becomes a `cir.switch` on the index whose cases call
    each entry directly, so the inliner can inline them.

    LLVM's rules: the call is an indirect, non-musttail `cir.call` that does
    not unwind to a handler or cleanup of the function; its callee is a
    simple load of an element of a table at one variable index and no
    constant offset; the table is a constant global with a definitive
    initializer and is the whole global, at most `size-threshold` entries;
    every entry is a function defined in the module (not an alias), of the
    call's type, of at most `function-size-threshold` operations. An index outside the table
    reaches `cir.unreachable`. A result goes through a local that mem2reg
    promotes.

    A `const` local written only by one `cir.copy` of a constant global, as
    CIRGen and classic codegen both emit for a `constexpr` local, is read as
    that global, as LLVM's InstCombine sees through the memcpy before the
    pass.

    In a link-time compile it runs in the slot (a) inliner's per-SCC
    simplification (`simplify-pipeline`), where classic runs it: on a
    function once its callees are inlined, before its callers inline it.
  }];
  let constructor = "mlir::createCIRJumpTableToSwitchPass()";
  let dependentDialects = ["cir::CIRDialect"];

  let options = [
    Option<"sizeThreshold", "size-threshold", "unsigned", /*default=*/"10",
           "The largest table, in entries, the pass expands "
           "(LLVM's -jump-table-to-switch-size-threshold)">,
    Option<"functionSizeThreshold", "function-size-threshold", "unsigned",
           /*default=*/"50",
           "The largest table entry, in operations, the pass calls directly "
           "(LLVM's -jump-table-to-switch-function-size-threshold)">,
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Emit a remark for each expanded call">,
  ];

  let statistics = [
    Statistic<"numSwitches", "switches",
              "Calls through a constant table expanded into a switch">,
    Statistic<"numThroughCopy", "through-copy",
              "Expanded calls whose table was read through a local copy">,
  ];
}

def CIRLowerObjSize : Pass<"cir-lower-objsize", "mlir::ModuleOp"> {
  let summary = "Fold object sizes as LLVM's pre-link does";
  let description = [{
    LLVM's pre-link pipeline ends with LowerConstantIntrinsics, which folds
    each `llvm.objectsize` and `llvm.is.constant` before the bitcode is
    written, so that link-time IPSCCP can propagate the constants and
    InstCombine can turn a fortified call of unknown object size into the
    unchecked call. This pass folds `cir.objsize` and `cir.is_constant` where
    the answer is LLVM's:

    - an exact size where the object and a constant offset into it are
      proven: an alloca, or a variable that is a definition no other
      definition can replace, reached through casts, member and element
      addresses, base and derived class addresses and pointer strides with
      constant indices (zero bytes before the start or past the end);
    - unknown (-1 in max mode, 0 in min mode) only where LLVM computes
      nothing either: an address whose index is a loop's induction variable
      (stored as its own value plus or minus a constant inside the loop),
      used inside that loop, a thread-local variable, or a variable that is
      a declaration or a definition another may replace (weak, linkonce,
      common); inlining the function into a caller does not change these
      answers;
    - `true` for `cir.is_constant` of an integer, floating-point or boolean
      constant.

    Every other `cir.objsize` and `cir.is_constant` stays for the lowering:
    a wrong unknown size would drop a FORTIFY check that classic code keeps.
    An address based on a pointer argument stays too: classic pre-link may
    inline the function into a caller that passes a sized object, and a
    link-time optimizer may inline it there later.
    With `remarks`, each `cir.objsize` reports what the pass decided.
  }];
  let constructor = "mlir::createCIRLowerObjSizePass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"remarks", "remarks", "bool", /*default=*/"false",
           "Report the decision for each cir.objsize as a remark">,
  ];
  let statistics = [
    Statistic<"numExact", "exact", "Object sizes folded to an exact size">,
    Statistic<"numUnknown", "unknown",
              "Object sizes folded to unknown (-1 or 0)">,
    Statistic<"numLeft", "left", "Object sizes left for the lowering">,
    Statistic<"numIsConstant", "is-constant",
              "cir.is_constant of a constant folded to true">,
  ];
}

def CIRInliner : Pass<"cir-inline", "mlir::ModuleOp"> {
  let summary = "Inline small and single-use functions on flat CIR";
  let description = [{
    Runs MLIR's inliner over a flat, ABI-lowered CIR module, after mem2reg.
    A call is inlined when the callee is small -- a weighted count of its ops
    of at most `threshold`, which covers the getters, `operator[]` and
    forwarding wrappers behind most C++ calls -- or when the call is the
    callee's only use and the callee can then be dropped -- except around a
    recursive cycle, where only the size rule applies, and into a caller
    grown past `max-caller-size`, where nothing is inlined. Afterwards it drops
    the functions left without a use that nothing outside the module can
    still reference.

    The legality rules are conservative: no invoke-style call sites, and no
    callee that has EH, varargs, dynamic allocas or by-value arguments.
  }];
  let constructor = "mlir::createCIRInlinerPass()";
  let dependentDialects = ["cir::CIRDialect"];

  // 4: on a large library's relink, 4 cut link time by 17% with .text
  // unchanged; 8 and 16 bought no more time and grew .text by 2.4 and 4.7
  // points.
  let options = [
    Option<"threshold", "threshold", "unsigned", /*default=*/"4",
           "Largest weighted callee size inlined at any call site">,
    // A caller past this weighted size takes no more inlined code, whatever
    // the rule: a bound on growth, which recursive cycles otherwise made
    // exponential (generated serializers in one library reached 12 M instructions).
    Option<"maxCallerSize", "max-caller-size", "unsigned",
           /*default=*/"20000",
           "Weighted size past which a caller takes no more inlined code">,
  ];
}

def ExpandObjectOps : Pass<"cir-expand-object-ops"> {
  let summary = "Replace object lifetime operations with their bodies";
  let description = [{
    Replaces each `cir.obj.destroy` with the code in its body, which is the
    code CIRGen emits without `-mllvm -cir-object-ops`. The CIR pipeline runs
    this pass before the first pass that does not understand the operations.
  }];
  let constructor = "mlir::createExpandObjectOpsPass()";
  let dependentDialects = ["cir::CIRDialect"];
}

def VerifyObjectLifetimes : Pass<"cir-verify-object-lifetimes",
                                 "mlir::ModuleOp"> {
  let summary = "Check the lifetimes of C++ objects in stack slots";
  let description = [{
    For every stack slot that holds a C++ object with a destructor, checks on
    every path, including exception paths, that the object is initialized
    before it is used, destroyed exactly once before the function returns or
    unwinds, and not used after it is destroyed. A moved-from object stays
    alive. The check runs on a flattened copy of the module and does not
    change the module. It reads `cir.obj.destroy` and plain calls to
    constructors, destructors and assignment operators. Violations are
    errors; `-cir-object-lifetime-check-stats=<dir>` records the results.
  }];
  let constructor = "mlir::createVerifyObjectLifetimesPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let options = [
    Option<"point", "point", "std::string", /*default=*/"\"pass\"",
           "Name of the pipeline point recorded with the results">,
  ];
}

def KnownBitsSimplify : Pass<"cir-known-bits-simplify", "mlir::ModuleOp"> {
  let summary = "Simplify integer bit operations and comparisons via llvm::KnownBits";
  let description = [{
    Propagates bit-level known-zero and known-one facts (`llvm::KnownBits`)
    across integer constants, integral casts, bitwise/arithmetic `cir.binop`,
    shifts, bitwise-not, and `cir.select`/`cir.ternary` to collapse fully known
    values, remove redundant masks (`and`/`or`/`xor`), and fold proven `cir.cmp`
    and `int_to_bool` casts. Skips `optnone` functions and never folds
    potentially UB operations.
  }];
  let constructor = "mlir::createKnownBitsSimplifyPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numConstsFolded", "consts-folded",
              "Integer ops collapsed to exact constants via KnownBits">,
    Statistic<"numBitOpsSimplified", "bitops-simplified",
              "Redundant bitwise ops simplified via KnownBits">,
    Statistic<"numCmpsFolded", "cmps-folded",
              "Integer comparisons and int_to_bool casts folded via KnownBits">,
  ];
}

def NvvmLibdeviceSimplify : Pass<"cir-nvvm-libdevice-simplify", "mlir::ModuleOp"> {
  let summary = "Simplify and constant-fold pure NVPTX libdevice calls in CIR";
  let description = [{
    On NVPTX targets, replaces pure scalar bit-cast libdevice calls
    (`__nv_float_as_int`, `__nv_int_as_float`, `__nv_float_as_uint`,
    `__nv_uint_as_float`, `__nv_double_as_longlong`, `__nv_longlong_as_double`)
    with `cir.cast bitcast`, applies exact algebraic identities, and folds
    constant-operand pure integer/bit/double-pack libdevice calls (`__nv_clz`,
    `__nv_popc`, `__nv_ffs`, `__nv_brev`, `__nv_byte_perm`, `__nv_min`/`max`,
    `__nv_abs`, `__nv_mulhi`/`umulhi`/`mul64hi`/`umul64hi`/`mul24`/`umul24`,
    `__nv_hadd`/`rhadd`/`uhadd`/`urhadd`, `__nv_sad`/`usad`,
    `__nv_hiloint2double`/`double2hiint`/`double2loint`). Inert on non-NVPTX
    targets.
  }];
  let constructor = "mlir::createNvvmLibdeviceSimplifyPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numBitcastsLowered", "bitcasts-lowered",
              "Scalar bit-cast libdevice calls lowered to cir.cast bitcast">,
    Statistic<"numAlgebraicSimplified", "algebraic-simplified",
              "Libdevice calls simplified by exact algebraic identities">,
    Statistic<"numConstantFolded", "constant-folded",
              "Libdevice calls constant-folded in CIR">,
  ];
}

def NvvmSyncSimplify : Pass<"cir-nvvm-sync-simplify", "mlir::ModuleOp"> {
  let summary = "Simplify redundant NVPTX barriers, fences, votes, and shuffles in CIR";
  let description = [{
    On NVPTX targets, demotes constant-predicate aligned CTA reduction barriers
    (`nvvm.barrier0.{and,or,popc}`,
    `nvvm.barrier.cta.red.{and,or,popc}.aligned.all`), simplifies legacy
    non-sync constant-predicate warp votes and zero-offset warp shuffles
    (`nvvm.vote.{all,any,uni,ballot}`, `nvvm.shfl.{bfly,up,down}.{i32,f32}`),
    and removes back-to-back redundant full-CTA barriers following an aligned
    full-CTA barrier, dominated `nvvm.membar.{cta,gl,sys}` fences separated
    only by pure thread-local or read-only `cir.noalias` loads, and dead
    `ptx_kernel` entry/exit CTA barriers. Kernels must honor `__restrict__`
    across threads (CUDA Programming Guide 5.4.1.4). Leaves sm_70+ `.sync`
    warp ops, non-aligned reductions, consecutive non-aligned barriers, and
    `nvvm.bar.warp.sync` untouched. Inert on non-NVPTX targets.
  }];
  let constructor = "mlir::createNvvmSyncSimplifyPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numBarriersDemoted", "barriers-demoted",
              "Constant-predicate CTA reduction barriers demoted to sync">,
    Statistic<"numWarpOpsSimplified", "warp-ops-simplified",
              "Constant-predicate votes and zero-offset shuffles simplified">,
    Statistic<"numRedundantSyncsRemoved", "redundant-syncs-removed",
              "Back-to-back redundant barriers and fences removed">,
  ];
}

def DeadArgElim : Pass<"cir-dead-arg-elim", "mlir::ModuleOp"> {
  let summary = "Eliminate dead parameters and dead return values of internal CIR functions";
  let description = [{
    Interprocedurally eliminates unused parameters and unread return values from
    non-address-taken internal/private CIR function definitions (skipping
    `optnone`, varargs, non-C calling conventions such as GPU kernels, and
    functions with any non-direct-call symbol use). Iterates to a bounded
    fixpoint so removing a dead return value also drops parameters that only fed
    that return.
  }];
  let constructor = "mlir::createDeadArgElimPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numDeadParamsRemoved", "dead-params-removed",
              "Dead parameters removed from internal functions">,
    Statistic<"numDeadReturnsRemoved", "dead-returns-removed",
              "Dead return values converted to void on internal functions">,
  ];
}

def MemOpSimplify : Pass<"cir-mem-op-simplify", "mlir::ModuleOp"> {
  let summary = "Alias and live-slot overwrite CIR memory optimizations";
  let description = [{
    Converts provably disjoint `cir.libc.memmove` (distinct allocas / defined
    globals) to `cir.libc.memcpy` and removes immediately overwritten live-slot
    `cir.libc.memset` and same-type non-volatile `cir.copy` ops in the same
    basic block (complementing `cir-dead-slots`, which handles unread stack
    slots). Skips `optnone` functions and functions with unmodeled control flow.
  }];
  let constructor = "mlir::createMemOpSimplifyPass()";
  let dependentDialects = ["cir::CIRDialect"];
  let statistics = [
    Statistic<"numMemmoveToMemcpy", "memmove-to-memcpy",
              "Provably disjoint memmove ops lowered to memcpy">,
    Statistic<"numDeadOverwritesElim", "dead-overwrites-eliminated",
              "Immediately overwritten live-slot memset/copy ops eliminated">,
  ];
}

#endif // CLANG_CIR_DIALECT_PASSES_TD
