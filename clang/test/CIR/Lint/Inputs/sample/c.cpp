// Symbol-use walks over strings. A walk counts unless the function (or
// class) it is in names DINodeAttr, as a walk that skips debug information
// does, or its line carries the annotation.
#include "mlir/IR/AttrTypeWalker.h"

// Skips debug information: does not count.
void skips(mlir::ModuleOp module) {
  AttrTypeWalker walker;
  walker.addWalk([](mlir::LLVM::DINodeAttr) { return WalkResult::skip(); });
  walker.addWalk([&](StringAttr name) { uses.insert(name); });
}

// Does not skip it: the walker and its walk count (2).
void noSkip(mlir::ModuleOp module) {
  AttrTypeWalker walker;
  walker.addWalk([&](StringAttr name) { uses.insert(name); });
}

// A walk with template arguments counts (1).
void templateWalk(mlir::Attribute attr) {
  attr.walk<WalkOrder::PreOrder>([&](StringAttr name) { uses.insert(name); });
}

// A lambda on the next line counts (1).
void nextLine(AttrTypeWalker &walker) {
  walker.addWalk(
      [&](StringAttr name) { uses.insert(name); });
}

// A walk over every attribute that tests for strings counts (1).
void anyAttribute(mlir::Attribute attr) {
  attr.walk([&](mlir::Attribute a) {
    if (auto name = mlir::dyn_cast<StringAttr>(a))
      uses.insert(name);
  });
}

// Annotated: does not count.
void annotated(mlir::Attribute attr) {
  attr.walk([&](StringAttr name) { uses.insert(name); }); // debug-uses: no debug attributes here
}

// In a comment: attr.walk([&](StringAttr name) {}); does not count.
