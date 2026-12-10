// A relink through cir-link-wrapper keeps defining a typeinfo that its version
// script exports by name, even when a shared library on the link owns it.
//
// The bug: a library's own -fno-rtti unit holds a linkonce copy of the
// typeinfo, its other units declare the typeinfo external, and a shared
// library on the link line (libc++_shared.so for std::bad_function_call)
// defines it. The merge link keeps the copy and exports it, so a library that
// links against the merge-link library binds the typeinfo there, and the
// version script of the library's relink names the typeinfo. cir-link then
// turned the copy back into a declaration (deferDiscardableDataToOwners), the
// relink stopped exporting the name, and the importer's binding pointed at a
// library that no longer defined it.
//
// REQUIRES: system-linux, aarch64-registered-target, lld
//
// RUN: rm -rf %t && split-file %s %t && mkdir -p %t/merge %t/relink
//
// The owner defines the class's key function, so its typeinfo is a strong
// definition there.
// RUN: %clang --target=aarch64-linux-android -fPIC -O1 -c %t/owner.cpp \
// RUN:     -o %t/owner.o
// RUN: ld.lld -shared %t/owner.o -soname libowner.so -o %t/libowner.so
//
// The provider's units: one built with RTTI declares the typeinfo external,
// one built without RTTI holds a linkonce copy of it.
// RUN: %clang --target=aarch64-linux-android -fPIC -O1 -fclangir \
// RUN:     -fclangir-fat-objects -c %t/rtti.cpp -o %t/rtti.o
// RUN: %clang --target=aarch64-linux-android -fPIC -O1 -fclangir \
// RUN:     -fclangir-fat-objects -fno-rtti -c %t/nortti.cpp -o %t/nortti.o
//
// The merge link, from the objects' native code: the copy is the provider's
// only definition, and the provider exports it.
// RUN: ld.lld -shared %t/rtti.o %t/nortti.o %t/libowner.so \
// RUN:     -soname libprovider.so -o %t/merge/libprovider.so
// RUN: llvm-readelf --dyn-syms %t/merge/libprovider.so \
// RUN:   | FileCheck %s --check-prefix=DEFINED
// DEFINED: OBJECT WEAK DEFAULT {{[0-9]+}} _ZTI1E
//
// So the provider's relink names the typeinfo in its version script, and
// must define and export it, in either spelling of the option. The relink
// allows a version script to name a symbol it does not define, as the app's
// relinks do, so the check below and not the link is what fails.
// RUN: printf '#!/bin/sh\nexec ld.lld "$@"\n' > %t/ld.sh && chmod +x %t/ld.sh
// RUN: cir-link-wrapper --linker-path=%t/ld.sh \
// RUN:     --cir-triple=aarch64-linux-android %t/rtti.o %t/nortti.o \
// RUN:     %t/libowner.so --version-script=%t/exports.map -shared \
// RUN:     --undefined-version -soname libprovider.so \
// RUN:     -o %t/relink/libprovider.so
// RUN: llvm-readelf --dyn-syms %t/relink/libprovider.so \
// RUN:   | FileCheck %s --check-prefix=DEFINED
// RUN: cir-link-wrapper --linker-path=%t/ld.sh \
// RUN:     --cir-triple=aarch64-linux-android %t/rtti.o %t/nortti.o \
// RUN:     %t/libowner.so --version-script %t/exports.map -shared \
// RUN:     --undefined-version -soname libprovider.so -o %t/relink/separate.so
// RUN: llvm-readelf --dyn-syms %t/relink/separate.so \
// RUN:   | FileCheck %s --check-prefix=DEFINED
//
// A hand-written script names it too, through the one-dash spellings: in an
// `extern "C"` block, after a version tag, `local:` before `global:`, a
// comment and a demangled `extern "C++"` pattern; or as a quoted name.
// RUN: cir-link-wrapper --linker-path=%t/ld.sh \
// RUN:     --cir-triple=aarch64-linux-android %t/rtti.o %t/nortti.o \
// RUN:     %t/libowner.so -version-script=%t/hand.map -shared \
// RUN:     --undefined-version -soname libprovider.so -o %t/relink/hand.so
// RUN: llvm-readelf --dyn-syms %t/relink/hand.so \
// RUN:   | FileCheck %s --check-prefix=DEFINED
// RUN: cir-link-wrapper --linker-path=%t/ld.sh \
// RUN:     --cir-triple=aarch64-linux-android %t/rtti.o %t/nortti.o \
// RUN:     %t/libowner.so -version-script %t/quoted.map -shared \
// RUN:     --undefined-version -soname libprovider.so -o %t/relink/quoted.so
// RUN: llvm-readelf --dyn-syms %t/relink/quoted.so \
// RUN:   | FileCheck %s --check-prefix=DEFINED
//
// The value of a separate spelling is the script, never an input, even when
// it names a fat object.
// RUN: cp %t/nortti.o %t/script-slot.o
// RUN: cir-link-wrapper --linker-path=/bin/echo --cir-link-path=/bin/echo \
// RUN:     %t/rtti.o -version-script %t/script-slot.o -shared -o %t/slot.so \
// RUN:   | FileCheck %s --check-prefix=SCRIPT-SLOT
// SCRIPT-SLOT: -version-script {{[^ ]*}}script-slot.o -shared
//
// A version script that does not name the typeinfo leaves the copy to the
// owner, as before: the relink imports the owner's typeinfo. A wildcard does
// not name it either.
// RUN: cir-link-wrapper --linker-path=%t/ld.sh \
// RUN:     --cir-triple=aarch64-linux-android %t/rtti.o %t/nortti.o \
// RUN:     %t/libowner.so --version-script=%t/functions.map -shared \
// RUN:     --undefined-version -soname libprovider.so -o %t/relink/deferred.so
// RUN: llvm-readelf --dyn-syms %t/relink/deferred.so \
// RUN:   | FileCheck %s --check-prefix=DEFERRED
// RUN: cir-link-wrapper --linker-path=%t/ld.sh \
// RUN:     --cir-triple=aarch64-linux-android %t/rtti.o %t/nortti.o \
// RUN:     %t/libowner.so --version-script=%t/wildcard.map -shared \
// RUN:     --undefined-version -soname libprovider.so -o %t/relink/wildcard.so
// RUN: llvm-readelf --dyn-syms %t/relink/wildcard.so \
// RUN:   | FileCheck %s --check-prefix=DEFERRED
//
// Nor does a demangled `extern "C++"` pattern, or a `local:` list.
// RUN: cir-link-wrapper --linker-path=%t/ld.sh \
// RUN:     --cir-triple=aarch64-linux-android %t/rtti.o %t/nortti.o \
// RUN:     %t/libowner.so --version-script=%t/unnamed.map -shared \
// RUN:     --undefined-version -soname libprovider.so -o %t/relink/unnamed.so
// RUN: llvm-readelf --dyn-syms %t/relink/unnamed.so \
// RUN:   | FileCheck %s --check-prefix=DEFERRED
// DEFERRED: {{NOTYPE|OBJECT}} GLOBAL DEFAULT UND _ZTI1E

//--- owner.cpp
struct E {
  virtual ~E();
};
E::~E() {}

//--- rtti.cpp
struct E {
  virtual ~E(); // key function, defined in libowner.so
};
void throw_with_rtti() { throw E(); }

//--- nortti.cpp
struct E {
  virtual ~E();
};
void throw_without_rtti() { throw E(); }

//--- exports.map
# The names another library binds here.
{
  global:
    _ZTI1E;
    _Z15throw_with_rttiv;
    _Z18throw_without_rttiv;
  local:
    *;
};

//--- functions.map
{
  global:
    _Z15throw_with_rttiv;
    _Z18throw_without_rttiv;
  local:
    *;
};

//--- wildcard.map
{
  global:
    _ZTI*;
    _Z15throw_with_rttiv;
    _Z18throw_without_rttiv;
  local:
    *;
};

//--- hand.map
VERS_1 {
  local:
    _ZTV*; # before global
  global:
    extern "C++" {
      "E::~E()";
    };
    extern "C" {
      _ZTI1E;
    };
    _Z15throw_with_rttiv;
    _Z18throw_without_rttiv;
};

//--- quoted.map
/* The same names, quoted. */
{
  global:
    "_ZTI1E";
    _Z15throw_with_rttiv;
    _Z18throw_without_rttiv;
  local:
    *;
};

//--- unnamed.map
VERS_1 {
  global:
    extern "C++" {
      "typeinfo for E";
    };
    _Z15throw_with_rttiv;
    _Z18throw_without_rttiv;
  local:
    _ZTI1E;
    *;
};
