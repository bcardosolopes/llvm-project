void f(mlir::Value v, mlir::Operation *op) {
  if (v.use_empty() || op->getResult(0).hasOneUse())
    return;
  for (auto *user : v.getUsers()) // debug-uses: slots before mem2reg
    (void)user;
}
