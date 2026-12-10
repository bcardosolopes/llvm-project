// A -fno-exceptions TU's hidden inline functions get their own name in the
// merge (.cirlink.noexcept), and the module's per-TU lists have to follow:
// they name their symbols with plain strings, not symbol references. An
// __attribute__((annotate)) on such a function kept the original name, which
// nothing in the merged module defined, and lowering the annotation asserted
// on an address-of an undefined function (libwebrtcLatest.so).
//
// RUN: rm -rf %t && split-file %s %t
// The marker that a TU was built without exceptions travels in fat objects.
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -fno-exceptions -O1 -c %t/a.cpp -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O1 -c %t/b.cpp -o %t/b.o
//
// With only the -fno-exceptions copy defined, it takes the name back after the
// merge, and the annotation follows it there too.
// RUN: cir-link %t/a.o -o %t/a.merged.cir --emit-bytecode=false
// RUN: FileCheck --input-file=%t/a.merged.cir %s --check-prefix=CIR
// RUN: cir-link %t/a.o --emit-llvm --emit-llvm-text -o %t/a.ll
// RUN: FileCheck --input-file=%t/a.ll %s
//
// CIR: cir.global_annotations = #cir<global_annotations [
// CIR-SAME: ["_Z7inlinevv", #cir.annotation<name = "inline-me"
//
// CHECK: @llvm.global.annotations = appending global
// CHECK-SAME: ptr @_Z7inlinevv,
//
// With an exception-enabled definition too, the -fno-exceptions copy keeps its
// own name, and each annotation names its own copy.
// RUN: cir-link %t/a.o %t/b.o --emit-llvm --emit-llvm-text -o %t/ab.ll
// RUN: FileCheck --input-file=%t/ab.ll %s --check-prefix=BOTH
//
// BOTH: @llvm.global.annotations = appending global
// BOTH-SAME: ptr @_Z7inlinevv.cirlink.noexcept,
// BOTH-SAME: ptr @_Z7inlinevv,
// BOTH-DAG: define linkonce_odr hidden {{.*}}@_Z7inlinevv.cirlink.noexcept()
// BOTH-DAG: define linkonce_odr hidden {{.*}}@_Z7inlinevv()
//
// With --merge-no-exceptions-inlines the copy goes, and both annotations name
// the one definition left.
// RUN: cir-link --merge-no-exceptions-inlines %t/a.o %t/b.o --emit-llvm \
// RUN:     --emit-llvm-text -o %t/ab-one.ll
// RUN: FileCheck --input-file=%t/ab-one.ll %s --check-prefix=ONE \
// RUN:     --implicit-check-not=cirlink.noexcept
//
// ONE: @llvm.global.annotations = appending global
// ONE-SAME: ptr @_Z7inlinevv,
// ONE-SAME: ptr @_Z7inlinevv,
// ONE: define linkonce_odr hidden {{.*}}@_Z7inlinevv()

//--- a.cpp
__attribute__((visibility("hidden"), annotate("inline-me"))) inline int
inlinev() {
  return 42;
}
int use() { return inlinev(); }

//--- b.cpp
__attribute__((visibility("hidden"), annotate("inline-me"))) inline int
inlinev() {
  return 42;
}
int use_eh() { return inlinev(); }
