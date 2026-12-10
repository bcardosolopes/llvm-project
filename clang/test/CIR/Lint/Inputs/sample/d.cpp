// Sample input for debug-shape-check.test.
void f(Block &block, Operation *op, Region &region) {
  if (block.empty() || op->getNextNode())
    return;
  if (region.front().front().getNumResults()) // debug-ops: a sample note
    return;
  unsigned n = region.front().getOperations().size();
}
