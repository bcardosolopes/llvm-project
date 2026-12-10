// Per file, only a class with internal linkage is sealed: every class derived
// from it is in the unit. A class with outside linkage can have subclasses in
// other units that this unit's `cir.class_info` ops do not describe, so a call
// through it stays virtual even when the unit defines only one subclass, and
// its vtable keeps every slot.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-class-hierarchy %t/a.cpp -o %t/a.cir
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir %t/b.cpp -o %t/b.cir
// RUN: cir-opt %t/a.cir -cir-hierarchy-devirt="remarks=true vfe=true" \
// RUN:   -o %t/a.out.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --input-file=%t/a.out.cir --check-prefix=VTABLE
// RUN: cir-link %t/a.cir %t/b.cir -o %t/ab.cir
// RUN: cir-opt %t/ab.cir -cir-hierarchy-devirt="remarks=true vfe=true" \
// RUN:   -o /dev/null 2>&1 | FileCheck %s --check-prefix=REMARK

//--- shared.h
struct Base {
  virtual int f() = 0;
  virtual ~Base();
};

//--- a.cpp
#include "shared.h"
// The only subclass of `Base` in this unit.
struct Impl : Base {
  int f() override;
};
Base::~Base() {}
int Impl::f() { return 1; }
int call(Base *b) { return b->f(); }
Base *make() { return new Impl(); }

namespace {
struct Hidden {
  virtual int g() = 0;
};
struct HiddenImpl : Hidden {
  int g() override { return 2; }
};
} // namespace
int callHidden(Hidden *h) { return h->g(); }
Hidden *makeHidden() { return new HiddenImpl(); }
int useHidden() { return callHidden(makeHidden()); }

//--- b.cpp
#include "shared.h"
// Another subclass, in another unit, compiled without the table.
struct Other : Base {
  int f() override { return 3; }
};
Base *other() { return new Other(); }

// REMARK-DAG: a.cpp:8:{{[0-9]+}}: remark: hierarchy devirtualization: kept_external
// REMARK-DAG: a.cpp:19:{{[0-9]+}}: remark: hierarchy devirtualization: devirt_sealed
// VTABLE: cir.global {{.*}}@_ZTV4Impl = #cir.vtable<{{.*}}@_ZN4Impl1fEv
