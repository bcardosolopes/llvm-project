// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-only-objects -flto=full \
// RUN:   -ffat-lto-objects -O2 -g -c %s -o %t.o
// RUN: llvm-readelf -S %t.o | FileCheck %s --check-prefix=SECTIONS
// RUN: llvm-readelf -s %t.o | FileCheck %s --check-prefix=SYMBOLS
// RUN: llvm-objcopy --dump-section=.llvm.lto=%t.bc %t.o /dev/null
// RUN: llvm-dis %t.bc -o - | FileCheck %s --check-prefix=BITCODE
// RUN: llvm-nm %t.bc | FileCheck %s --check-prefix=SYMTAB
// RUN: not %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-only-objects -c %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NOFAT
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -fclangir-only-objects -flto=full \
// RUN:   -ffat-lto-objects -femulated-tls -DTLS -O2 -c %s -o %t.tls.o
// RUN: llvm-readelf -s %t.tls.o | FileCheck %s --check-prefix=EMUTLS

// -fclangir-only-objects: the object a ClangIR fat object would be, without
// the native code. It carries
//
//   1. the ClangIR in .cir, as a fat object does;
//   2. in .llvm.lto, the unoptimized LLVM IR the ClangIR lowers to, without
//      debug information, so a link resolves symbols from it as it does from a
//      fat object's bitcode; nothing inlined S::get or dropped it;
//   3. no code, no symbols, and no .llvm.cir.bitcode, whose reader (a
//      cross-library optimizer) runs on native code;
//   4. with emulated TLS, code that uses a thread-local variable calls
//      __emutls_get_address, which the IR does not name: the object keeps
//      that reference, as a fat object's native code has it.

// SECTIONS-DAG: .llvm.lto
// SECTIONS-DAG: .cir
// SECTIONS-NOT: .llvm.cir.bitcode

// SYMBOLS-NOT: FUNC
// SYMBOLS-NOT: OBJECT

// BITCODE-DAG: define {{.*}}i32 @_Z5entryv()
// BITCODE-DAG: define linkonce_odr {{.*}}i32 @_ZN1S3getEv(
// BITCODE-DAG: declare {{.*}}i32 @_Z8providerv()
// BITCODE-DAG: !{i32 1, !"ThinLTO", i32 0}
// BITCODE-NOT: !DICompileUnit

// SYMTAB-DAG: T _Z5entryv
// SYMTAB-DAG: W _ZN1S3getEv
// SYMTAB-DAG: U _Z8providerv
// SYMTAB-DAG: D counter

// NOFAT: error: invalid argument '-fclangir-only-objects' only allowed with '-fclangir-fat-objects'

// EMUTLS: UND __emutls_get_address

int provider();
int counter = 1;
struct S {
  int get() { return provider() + counter; }
};
int entry() {
  S s;
  return s.get();
}

#ifdef TLS
thread_local int perThread;
int bump() { return ++perThread; }
#endif
