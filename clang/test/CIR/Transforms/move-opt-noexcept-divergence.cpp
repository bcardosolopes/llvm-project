// Audit hypothesis C: the copy assignment is noexcept but the move assignment
// is not. Rewriting the copy into a move inside a noexcept function turns a
// path that provably could not throw into one that calls std::terminate — the
// program aborts instead of returning 0.
//
// Execution test. Gated in phase 2: isApplicable() rejects the rewrite when
// the copy callee carries `nothrow` and the move callee does not, reporting
// MoCopyNoexceptDivergence. Under -fno-exceptions both carry it, so the check
// costs nothing there.

// REQUIRES: x86-registered-target
// REQUIRES: system-linux
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-move-opt \
// RUN:   -fcxx-exceptions -fexceptions -emit-llvm %s -o %t.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu %t.ll -lstdc++ -o %t.exe
// RUN: %t.exe

struct N {
  int v = 0;
  N() = default;
  N &operator=(const N &o) noexcept;
  N &operator=(N &&o);
};
N &N::operator=(const N &o) noexcept {
  v = o.v;
  return *this;
}
N &N::operator=(N &&o) {
  v = o.v;
  throw 1; // not noexcept, and actually throws
}

static int make() noexcept { // a throw escaping here means std::terminate
  N a, b;
  a.v = 5;
  b = a; // the source says: noexcept copy assignment
  return b.v;
}

int main() { return make() == 5 ? 0 : 1; }
