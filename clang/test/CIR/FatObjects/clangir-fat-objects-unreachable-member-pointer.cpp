// The C++ ABI lowering converts the code of blocks that cannot be reached.
//
// The dialect conversion visits a function's blocks in dominance order and so
// skips the blocks that cannot be reached from the entry. The call to `use`
// below follows an `if constexpr` branch that returns, so it is in such a
// block. Its load of `pm` kept the member-pointer type while the alloca it
// reads was lowered to the ABI record, which does not verify: the fat object's
// ClangIR could not be read back, and the text was printed in generic form.
// The code is converted now, and the object is the same as before.
//
// RUN: %clang -target x86_64-unknown-linux-gnu -std=c++20 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -c %s -o %t.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: cir-opt %t.cir | FileCheck %s --check-prefix=FAT
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fclangir \
// RUN:   -emit-cir %s -o %t.text.cir
// RUN: FileCheck --input-file=%t.text.cir %s --check-prefix=CIR
// RUN: cir-opt %t.text.cir -o /dev/null
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -fclangir \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

struct S {
  int x;
  bool f() const { return x > 0; }
};
using PM = bool (S::*)() const;

bool use(PM &pm, const S &s) { return (s.*pm)(); }

template <bool B> bool h(PM &pm, const S &s) {
  if constexpr (B) {
    return true;
  }
  return use(pm, s);
}
template bool h<true>(PM &, const S &);

// FAT: cir.func {{.*}} @_Z1hILb1EEbRM1SKFbvERKS0_
// FAT: cir.call @_Z3useRM1SKFbvERKS_

// CIR:      cir.func {{.*}} @_Z1hILb1EEbRM1SKFbvERKS0_
// CIR:        %[[PM:.*]] = cir.alloca !cir.ptr<!rec_anon_struct>, !cir.ptr<!cir.ptr<!rec_anon_struct>>, ["pm", init, const]
// CIR:      ^bb2:  // no predecessors
// CIR-NEXT:   %[[V:.*]] = cir.load %[[PM]] : !cir.ptr<!cir.ptr<!rec_anon_struct>>, !cir.ptr<!rec_anon_struct>
// CIR:        cir.call @_Z3useRM1SKFbvERKS_(%[[V]], %{{.*}}) : (!cir.ptr<!rec_anon_struct>, !cir.ptr<!rec_S>) -> !cir.bool

// The flattening erases the block that cannot be reached, so its call to
// `use` does not reach LLVM IR.
// LLVM:      define weak_odr {{.*}} i1 @_Z1hILb1EEbRM1SKFbvERKS0_(ptr
// LLVM-NOT:    call {{.*}} @_Z3useRM1SKFbvERKS_
// LLVM:        ret i1
// LLVM-NEXT: }
