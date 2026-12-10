// -fclangir-force-instantiation is the generic permission for CIRGen to emit an
// implicit/template instantiation that a ClangIR optimization needs but that the
// program never asked for.
//
// Why it exists: a pass can only rewrite a call to a function the module
// actually contains. cir-move-opt turns a copy construction into a move
// construction, but it builds its lookup by walking the emitted cir::FuncOps --
// so a translation unit that only ever COPIES a type never emits that type's
// move constructor, the pass finds nothing, and it rejects the site as if the
// type were unmovable. That is a chicken-and-egg between the transform and
// emission, not a property of the code: `Buf` below has a move constructor
// written inline in the class body in every RUN line here.
//
// TWO flags gate the emission, and this test pins both. The generic flag says
// "you may emit extra instantiations"; the consumer's own flag says "the pass
// that would use them is actually running". Emitting move constructors no pass
// will look at is pure bloat, so neither flag alone may do it.

struct Buf {
  int *p;
  explicit Buf(int *q) : p(q) {}
  Buf(const Buf &o) : p(new int(*o.p)) {}      // COPY
  Buf(Buf &&o) : p(o.p) { o.p = nullptr; }     // MOVE -- present in every arm
  ~Buf() { delete p; }
};

void sink(Buf);
Buf make();

// The candidate: `b` is dead after the call, so the copy into sink's by-value
// parameter is a copy-to-move candidate.
void candidate() {
  Buf b = make();
  sink(b);
}

// ---------------------------------------------------------------------------
// (1) Consumer enabled, generic flag absent: the move constructor is NOT
//     emitted, and copy-to-move is stuck for the reason above.
// ---------------------------------------------------------------------------
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O1 -fclangir \
// RUN:   -fclangir-move-opt -emit-cir %s -o - \
// RUN: | FileCheck %s --check-prefix=NOFORCE
// The copy constructor is emitted because the program calls it...
// NOFORCE: cir.func{{.*}}@_ZN3BufC2ERKS_
// ...but nothing pulls the move constructor in.
// NOFORCE-NOT: @_ZN3BufC2EOS_

// ---------------------------------------------------------------------------
// (2) Both flags: the move constructor is emitted, so the pass has something to
//     rewrite to. This is the whole point of the flag.
// ---------------------------------------------------------------------------
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O1 -fclangir \
// RUN:   -fclangir-move-opt -fclangir-force-instantiation -emit-cir %s -o - \
// RUN: | FileCheck %s --check-prefix=FORCE
// FORCE: cir.func{{.*}}@_ZN3BufC2EOS_

// ---------------------------------------------------------------------------
// (3) The negative form works, and it is last-wins. This is not a given: the
//     sibling optimization flags are bare `Flag`s forwarded with a plain hasArg push
//     and have no working `-fno-` at all, so `-fno-clangir` late on a command
//     line does not disable CIR. This flag is a BoolFOption forwarded with
//     addOptInFlag precisely so the negation behaves.
// ---------------------------------------------------------------------------
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O1 -fclangir \
// RUN:   -fclangir-move-opt -fclangir-force-instantiation \
// RUN:   -fno-clangir-force-instantiation -emit-cir %s -o - \
// RUN: | FileCheck %s --check-prefix=NOFORCE

// ---------------------------------------------------------------------------
// (4) Generic flag WITHOUT the consumer: still nothing. The extra instantiation
//     is only worth its bytes if the pass that consumes it is running.
// ---------------------------------------------------------------------------
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -O1 -fclangir \
// RUN:   -fclangir-force-instantiation -emit-cir %s -o - \
// RUN: | FileCheck %s --check-prefix=NOFORCE
