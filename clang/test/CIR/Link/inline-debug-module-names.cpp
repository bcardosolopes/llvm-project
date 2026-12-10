// cir-link --inline keeps public, while it inlines, a private function that
// a module attribute names (a global constructor, llvm.used). Debug
// information is not such a name: a subprogram's linkage name is the
// function's own name, and with -g the method below, inlined into its only
// caller, stayed out of line too.
//
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -c %s -o %t.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -g -fclangir-debug-info-at-cirgen \
// RUN:     -c %s -o %t.g.o
// RUN: cir-link %t.o --inline --emit-llvm --emit-llvm-text -o %t.ll
// RUN: cir-link %t.g.o --inline --emit-llvm --emit-llvm-text -o %t.g.ll
// RUN: FileCheck --input-file=%t.ll %s
// RUN: FileCheck --input-file=%t.g.ll %s
//
// CHECK-NOT: define {{.*}}@_ZNK12_GLOBAL__N_11S3getEv(
// CHECK:     define {{.*}}i32 @_Z3usei(
// CHECK-NOT: define {{.*}}@_ZNK12_GLOBAL__N_11S3getEv(

namespace {
struct S {
  int v;
  int get() const { return v * 3 + 1; }
};
} // namespace

int use(int x) {
  S s{x};
  return s.get();
}
