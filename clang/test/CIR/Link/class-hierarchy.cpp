// cir-link merges class hierarchy tables: a class with linkage outside its
// unit is described once, two units' local classes of one name stay two
// classes (renamed apart with the references to them), and the merged module
// says its table is complete only if every input had one.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-class-hierarchy %t/a.cpp -o %t/a.cir
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-class-hierarchy %t/b.cpp -o %t/b.cir
// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -emit-cir %t/c.cpp -o %t/c.cir
// RUN: cir-link %t/a.cir %t/b.cir -o %t/ab.cir
// RUN: FileCheck %s --input-file=%t/ab.cir
// RUN: cir-link %t/a.cir %t/b.cir %t/c.cir -o %t/abc.cir
// RUN: FileCheck %s --input-file=%t/abc.cir --check-prefix=PARTIAL
// RUN: cir-opt %t/ab.cir -cir-hierarchy-devirt="stats-file=%t/ab.json" \
// RUN:   -o %t/ab.devirt.cir
// RUN: FileCheck %s --input-file=%t/ab.json --check-prefix=STATS
// RUN: FileCheck %s --input-file=%t/ab.devirt.cir --check-prefix=DEVIRT

// CHECK: module {{.*}}attributes {cir.class_hierarchy,
// CHECK-DAG: cir.class_info linkonce_odr @"class:_ZTS6Shared" {
// CHECK-DAG: cir.class_info internal @"class:_ZTSN12_GLOBAL__N_16HiddenE" {{{.*}}vtable = @_ZTVN12_GLOBAL__N_16HiddenE}
// CHECK-DAG: cir.class_info internal @"class:_ZTSN12_GLOBAL__N_16HiddenE.cirlink.1" {{{.*}}vtable = @_ZTVN12_GLOBAL__N_16HiddenE.cirlink.1}
// CHECK-NOT: cir.class_info linkonce_odr @"class:_ZTS6Shared"
// PARTIAL-NOT: cir.class_hierarchy

// Each unit's local class is sealed in the merged module: its only candidate
// is its own unit's function. The functions' addresses are taken, so their
// callers are not all known and the sealed class decides.
// STATS: "devirt_sealed":4,
// DEVIRT-DAG: cir.get_global @_ZNK12_GLOBAL__N_16Hidden3getEv :
// DEVIRT-DAG: cir.get_global @_ZNK12_GLOBAL__N_16Hidden3getEv.cirlink.1 :
// DEVIRT-DAG: cir.get_global @_ZNK12_GLOBAL__N_16Hidden3ownEv :
// DEVIRT-DAG: cir.get_global @_ZNK12_GLOBAL__N_16Hidden3ownEv.cirlink.1 :

//--- shared.h
struct Shared { virtual int get() const; virtual ~Shared(); };

//--- a.cpp
#include "shared.h"
namespace { struct Hidden : Shared { int get() const override { return 1; } virtual int own() const { return 10; } }; }
static int callOwn(const Hidden *h) { return h->own() + h->get(); }
static int (*ownFn)(const Hidden *) = callOwn;
int a() { Hidden h; return ownFn(&h); }
Shared *makeA() { return new Hidden(); }

//--- b.cpp
#include "shared.h"
namespace { struct Hidden : Shared { int get() const override { return 2; } virtual int own() const { return 20; } }; }
static int callOwn(const Hidden *h) { return h->own() + h->get(); }
static int (*ownFn)(const Hidden *) = callOwn;
int b() { Hidden h; return ownFn(&h); }
Shared *makeB() { return new Hidden(); }

//--- c.cpp
#include "shared.h"
int c(Shared *s) { return s->get(); }
