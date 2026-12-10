// The calling convention of C++ records survives ClangIR printed as text.
//
// A record with a non-trivial copy constructor or destructor is returned
// through sret and passed by a pointer to a temporary the caller owns. Target
// lowering reads that off the record's clang AST, which CIR text does not
// carry, so cir-translate lowered `-emit-cir` output as if such a record were
// plain data: get() and make() returned it in registers, and take() took a
// bit copy. Against code clang compiled, caller and callee then disagreed on
// where the result goes. clang now writes the facts as cir.record_abi before it
// prints the CIR, as it does for a fat object, and cir-translate lowers from
// them as clang lowers from the AST. A trivially copyable record is not in the
// table and stays in registers.
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s \
// RUN:   -o %t-x64.cir
// RUN: FileCheck --input-file=%t-x64.cir %s --check-prefix=CIR
// RUN: cir-translate -cir-record-layout-facts-check=off -cir-to-llvmir %t-x64.cir -o %t-x64.translated.ll
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -emit-llvm %s \
// RUN:   -o %t-x64.ll
// RUN: FileCheck --input-file=%t-x64.translated.ll %s --check-prefixes=ALL,X64
// RUN: FileCheck --input-file=%t-x64.ll %s --check-prefixes=ALL,X64
//
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -fclangir -emit-cir \
// RUN:   %s -o %t-a64.cir
// RUN: FileCheck --input-file=%t-a64.cir %s --check-prefix=CIR
// RUN: cir-translate -cir-to-llvmir %t-a64.cir -o %t-a64.translated.ll
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -fclangir -emit-llvm \
// RUN:   %s -o %t-a64.ll
// RUN: FileCheck --input-file=%t-a64.translated.ll %s --check-prefixes=ALL,A64
// RUN: FileCheck --input-file=%t-a64.ll %s --check-prefixes=ALL,A64
//
// -emit-mlir=cir-prepare prints the same CIR, and so the same table.
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-mlir=cir-prepare %s -o - | FileCheck %s --check-prefix=CIR

// CIR: module {{.*}}cir.record_abi = {Loc = 3 : i32}

struct Loc {
  void *self;
  Loc();
  Loc(const Loc &);
  ~Loc();
};
struct Holder {
  Loc loc;
  Loc get() const;
};
struct Plain {
  void *p;
  long n;
};
Loc make();
int take(Loc l);
Plain plain(Plain p);

int use(const Holder &h) {
  Loc l = h.get();
  Plain q = plain(Plain{l.self, 1});
  return take(make()) + (l.self == &l) + (q.n == 1);
}
// ALL-LABEL: define {{.*}}@_Z3useRK6Holder(
// ALL: call void @_ZNK6Holder3getEv(ptr {{.*}}sret(%struct.Loc) align 8 %{{[0-9]+}}, ptr
// X64: call { ptr, i64 } @_Z5plain5Plain(ptr %{{[0-9]+}}, i64 %{{[0-9]+}})
// A64: call [2 x i64] @_Z5plain5Plain([2 x i64] %{{[0-9]+}})
// ALL: call void @_Z4makev(ptr {{.*}}sret(%struct.Loc) align 8 %[[TMP:[0-9]+]])
// ALL: call noundef i32 @_Z4take3Loc(ptr noundef %[[TMP]])
// ALL-DAG: declare {{.*}}void @_Z4makev(ptr dead_on_unwind writable sret(%struct.Loc) align 8)
// ALL-DAG: declare {{.*}}i32 @_Z4take3Loc(ptr noundef)
// ALL-DAG: declare {{.*}}void @_ZNK6Holder3getEv(ptr dead_on_unwind writable sret(%struct.Loc) align 8, ptr
