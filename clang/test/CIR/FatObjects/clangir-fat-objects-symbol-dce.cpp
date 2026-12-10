// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -fexperimental-relative-c++-abi-vtables \
// RUN:   -c %s -o %t.o
// RUN: %clang -target aarch64-none-linux-android21 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -fexperimental-relative-c++-abi-vtables \
// RUN:   -mllvm -cir-fat-objects-symbol-dce -c %s -o %t.d.o
// RUN: llvm-objcopy --dump-section=.cir=%t.cir %t.o /dev/null
// RUN: llvm-objcopy --dump-section=.cir=%t.d.cir %t.d.o /dev/null
//
// Only the object's ClangIR may change: its native code is the same.
// RUN: llvm-objcopy --remove-section=.cir --remove-section=.llvm.cir.bitcode \
// RUN:   %t.o %t.native.o
// RUN: llvm-objcopy --remove-section=.cir --remove-section=.llvm.cir.bitcode \
// RUN:   %t.d.o %t.d.native.o
// RUN: cmp %t.native.o %t.d.native.o
//
// The object's symbol table is written from the compile's own module, so the
// fat path keeps linkonce definitions: here nothing else is dead, and the
// ClangIR is the same with the option and without.
// RUN: cmp %t.cir %t.d.cir
// RUN: cir-opt %t.d.cir | FileCheck %s --check-prefix=FAT
//
// cir-symbol-dce with linkonce definitions, as a pipeline whose symbol table
// is written after it runs would use it, keeps Iface's vtable alias on real
// ClangIR: nothing in this unit names the alias, but it is in the comdat of
// Iface's .local vtable, which the constructor uses, and the linker may keep
// this object's copy of that group for an object that names the alias.
// RUN: cir-opt %t.cir --cir-symbol-dce | FileCheck %s --check-prefix=DCE
//
// Before CXXABI lowering a member function pointer constant names its
// function in a `#cir.method`: with the fat object's passes disabled, an
// internal function reached only that way is kept, and the compile lowers.
// RUN: %clang -target aarch64-none-linux-android21 -std=c++20 -fclangir \
// RUN:   -fclangir-fat-objects -Xclang -clangir-disable-passes -O2 \
// RUN:   -mllvm -cir-fat-objects-symbol-dce -DPMF -c %s -o %t.pmf.o
// RUN: llvm-objcopy --dump-section=.cir=%t.pmf.cir %t.pmf.o /dev/null
// RUN: cir-opt %t.pmf.cir | FileCheck %s --check-prefix=PMF

struct Iface {
  Iface() = default;
  virtual ~Iface() = default;
  virtual bool isType(int t) const noexcept = 0;
};
struct Impl : Iface {
  explicit Impl(bool b);
  bool isType(int t) const noexcept override;
  bool b_;
};
Impl::Impl(bool b) : b_(b) {}
bool Impl::isType(int) const noexcept { return b_; }

// FAT: cir.global {{.*}}external {{.*}}@_ZTV4Impl =
// FAT: cir.alias linkonce_odr @_ZTV5Iface = @_ZTV5Iface.local

// DCE: cir.global {{.*}}external {{.*}}@_ZTV4Impl =
// DCE: @_ZTV5Iface.local =
// DCE: cir.alias linkonce_odr @_ZTV5Iface = @_ZTV5Iface.local
// DCE: cir.func {{.*}}@_ZN5IfaceC2Ev(

#ifdef PMF
namespace {
struct M {
  int mf() { return v + 1; }
  int v;
};
} // namespace
int call(int x) {
  M m{x};
  int (M::*p)() = &M::mf;
  return (m.*p)();
}
// PMF: cir.func {{.*}}@_ZN12_GLOBAL__N_11M2mfEv(
#endif
