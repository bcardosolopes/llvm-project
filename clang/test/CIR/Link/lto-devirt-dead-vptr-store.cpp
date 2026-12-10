// Whole-program devirtualization of a library whose relink goes through
// cir-link.
//
// The full LTO pipeline runs WholeProgramDevirt before it inlines anything or
// eliminates a store, so it sees the module as written. The objects clang
// writes went through its pre-link pipeline, which inlines Base's
// base-subobject constructor into Impl's and deletes Base's vtable pointer
// store, overwritten by Impl's; nothing then refers to Base's vtable, and
// GlobalDCE drops it before WPD runs. The module cir-link writes had no
// pipeline: the CIR inliner inlines the constructor but leaves both stores, so
// Base's vtable stays alive and WPD takes its slots as call targets. Base::f
// is pure, and under the relative vtable ABI a pure virtual slot is zero,
// which WPD cannot resolve to a function, so it gives up on `b->f()`; Base is
// abstract, so its deleting destructor is a trap, which WPD counts as a second
// implementation of `delete b`. Neither call was devirtualized.
//
// cir-link now removes dead stores from the module it writes for an LTO link,
// and both calls go to Impl, as they do from the objects clang writes. The
// Itanium layout gives up on `delete b` alone: its pure virtual slot holds
// __cxa_pure_virtual, which WPD ignores.
//
// The opt pipeline is the part of the link that decides: lld internalizes what
// the library does not export, GlobalDCE drops what nothing refers to, and WPD
// runs on what is left.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android29 -O2 -flto=full \
// RUN:     -ffat-lto-objects -fwhole-program-vtables -fvisibility=hidden \
// RUN:     -fno-exceptions -fexperimental-relative-c++-abi-vtables \
// RUN:     -fclangir -fclangir-fat-objects -c %t/use.cpp -o %t/use.o
// RUN: %clang --target=aarch64-unknown-linux-android29 -O2 -flto=full \
// RUN:     -ffat-lto-objects -fwhole-program-vtables -fvisibility=hidden \
// RUN:     -fno-exceptions -fexperimental-relative-c++-abi-vtables \
// RUN:     -fclangir -fclangir-fat-objects -c %t/impl.cpp -o %t/impl.o
// RUN: cir-link %t/use.o %t/impl.o --emit-llvm -lto=full -split-lto-unit \
// RUN:     -inline --target=aarch64-unknown-linux-android29 -o %t/merged.bc
// RUN: llvm-dis %t/merged.bc -o - | FileCheck %s --check-prefix=IR
// RUN: llvm-dis %t/merged.bc -o - | FileCheck %s --check-prefix=OPTNONE
// RUN: opt -passes='internalize,globaldce,wholeprogramdevirt' \
// RUN:     -internalize-public-api-list=_Z4callP4Base,_Z3delP4Base,_Z4makev \
// RUN:     -pass-remarks=wholeprogramdevirt %t/merged.bc -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=WPD
//
// Lowered in pieces, the constructor is inlined before the module is split,
// so each piece is cleaned the same way.
// RUN: cir-link %t/use.o %t/impl.o --emit-llvm -lto=full -split-lto-unit \
// RUN:     -inline -partitions=2 --target=aarch64-unknown-linux-android29 \
// RUN:     -o %t/piece.bc
// RUN: llvm-link %t/piece.bc %t/piece.bc.1 -o %t/pieces.bc
// RUN: opt -passes='internalize,globaldce,wholeprogramdevirt' \
// RUN:     -internalize-public-api-list=_Z4callP4Base,_Z3delP4Base,_Z4makev \
// RUN:     -pass-remarks=wholeprogramdevirt %t/pieces.bc -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=WPD
//
// The same with the Itanium layout.
// RUN: %clang --target=aarch64-unknown-linux-android29 -O2 -flto=full \
// RUN:     -ffat-lto-objects -fwhole-program-vtables -fvisibility=hidden \
// RUN:     -fno-exceptions -fclangir -fclangir-fat-objects \
// RUN:     -c %t/use.cpp -o %t/use-itanium.o
// RUN: %clang --target=aarch64-unknown-linux-android29 -O2 -flto=full \
// RUN:     -ffat-lto-objects -fwhole-program-vtables -fvisibility=hidden \
// RUN:     -fno-exceptions -fclangir -fclangir-fat-objects \
// RUN:     -c %t/impl.cpp -o %t/impl-itanium.o
// RUN: cir-link %t/use-itanium.o %t/impl-itanium.o --emit-llvm -lto=full \
// RUN:     -split-lto-unit -inline --target=aarch64-unknown-linux-android29 \
// RUN:     -o %t/merged-itanium.bc
// RUN: opt -passes='internalize,globaldce,wholeprogramdevirt' \
// RUN:     -internalize-public-api-list=_Z4callP4Base,_Z3delP4Base,_Z4makev \
// RUN:     -pass-remarks=wholeprogramdevirt %t/merged-itanium.bc \
// RUN:     -o /dev/null 2>&1 | FileCheck %s --check-prefix=WPD

// Only Impl's vtable pointer is stored; Base's vtable is still defined, but
// no code refers to it.
// IR-LABEL: define {{.*}} @_Z4makev(
// IR-NOT:     @_ZTV4Base
// IR:         store ptr {{.*}}@_ZTV4Impl
// IR-NOT:     @_ZTV4Base
// IR:       ret ptr

// An `optnone` function keeps its stores.
// OPTNONE-LABEL: define {{.*}} @_Z4keepPi(
// OPTNONE:         store i32 1
// OPTNONE:         store i32 2

// `delete b` goes to Impl's deleting destructor and `b->f()` to Impl::f.
// WPD-DAG: single-impl: devirtualized a call to _ZN4ImplD0Ev
// WPD-DAG: single-impl: devirtualized a call to _ZN4Impl1fEv

//--- use.cpp
struct Base {
  virtual ~Base();
  virtual int f() = 0;
};

__attribute__((visibility("default"))) int call(Base *b) { return b->f(); }
__attribute__((visibility("default"))) void del(Base *b) { delete b; }

__attribute__((visibility("default"), optnone, noinline)) void keep(int *p) {
  *p = 1;
  *p = 2;
}

//--- impl.cpp
struct Base {
  virtual ~Base();
  virtual int f() = 0;
};
struct Impl final : Base {
  ~Impl() override;
  int f() override;
};

Base::~Base() {}
Impl::~Impl() {}
int Impl::f() { return 2; }
__attribute__((visibility("default"))) Base *make() { return new Impl; }
