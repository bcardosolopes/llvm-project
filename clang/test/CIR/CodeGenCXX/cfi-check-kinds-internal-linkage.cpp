// The type ids of every CFI check kind, for internal and external types:
// ClangIR must emit the same ids as classic codegen. An internal type is a
// distinct node shared by its checks and by the vtables and functions that
// declare it, and has no cross-DSO id.

// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall,cfi-nvcall,cfi-mfcall \
// RUN:   -fsanitize=cfi-derived-cast,cfi-unrelated-cast,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-nvcall,cfi-mfcall \
// RUN:   -fsanitize-trap=cfi-derived-cast,cfi-unrelated-cast,cfi-icall \
// RUN:   -emit-llvm -o %t.one.ll %s
// RUN: FileCheck %s --check-prefixes=CHECK,ONE < %t.one.ll
// RUN: FileCheck %s --check-prefixes=DEFS,DEFS-ONE < %t.one.ll
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -flto -flto-unit \
// RUN:   -fvisibility=hidden -fsanitize=cfi-vcall,cfi-nvcall,cfi-mfcall \
// RUN:   -fsanitize=cfi-derived-cast,cfi-unrelated-cast,cfi-icall \
// RUN:   -fsanitize-trap=cfi-vcall,cfi-nvcall,cfi-mfcall \
// RUN:   -fsanitize-trap=cfi-derived-cast,cfi-unrelated-cast,cfi-icall \
// RUN:   -fclangir -emit-llvm -o %t.one.cir.ll %s
// RUN: FileCheck %s --check-prefixes=CHECK,ONE < %t.one.cir.ll
// RUN: FileCheck %s --check-prefixes=DEFS,DEFS-ONE < %t.one.cir.ll

namespace {
struct Anon {
  virtual int v() const;
  int nv() const;
  int x;
};
int Anon::v() const { return 1; }
int Anon::nv() const { return x; }
struct AnonDerived : Anon {
  int v() const override;
};
int AnonDerived::v() const { return 2; }
typedef int (Anon::*AnonMFP)() const;
} // namespace

struct Ext {
  virtual int f() const;
  int y;
};
struct ExtDerived : Ext {
  int z;
};
struct VDtor {
  virtual ~VDtor();
};
struct VDtorSame : VDtor {};
struct ParamAnon {
  virtual int g(Anon *) const;
};
int ParamAnon::g(Anon *a) const { return a->x; }

Anon *gAnon;
AnonMFP gMFP = &Anon::nv;
static int (*gAnonFn)(Anon *);

// The external class's vtable keeps its string id; the member pointer type
// naming an internal class is distinct.
// ONE: @_ZTV9ParamAnon = {{.*}}, !type [[PA_AP:![0-9]+]], !type [[PA_VMP:![0-9]+]]{{$}}
// The internal class's vtable: distinct nodes only, no cross-DSO id.
// CHECK: @_ZTVN12_GLOBAL__N_14AnonE = internal {{.*}}, !type [[ANON_AP:![0-9]+]], !type [[ANON_VV:![0-9]+]]{{$}}

// CHECK-LABEL: define {{.*}}@_Z5vcallv(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata [[ANON:![0-9]+]])
// CHECK-NOT: __cfi_slowpath
// CHECK: call void @llvm.ubsantrap(i8 2)
int vcall() { return gAnon->v(); }

// CHECK-LABEL: define {{.*}}@_Z6nvcallv(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata [[ANON]])
// CHECK-NOT: __cfi_slowpath
// CHECK: call void @llvm.ubsantrap(i8 2)
int nvcall() { return gAnon->nv(); }

// The virtual member function pointer test uses the node at the vtable's
// slot; the non-virtual one is checked in DEFS below.
// CHECK-LABEL: define {{.*}}@_Z6mfcallv(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata [[ANON_VV_ID:![0-9]+]])
// CHECK-NOT: __cfi_slowpath
// CHECK: ret i32
int mfcall() { return (gAnon->*gMFP)(); }

// CHECK-LABEL: define {{.*}}@_Z11derivedCastv(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata [[ANON_DERIVED:![0-9]+]])
// CHECK-NOT: __cfi_slowpath
// CHECK: call void @llvm.ubsantrap(i8 2)
int derivedCast() { return static_cast<AnonDerived *>(gAnon)->x; }

// CHECK-LABEL: define {{.*}}@_Z14derivedCastExtP3Ext(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata !"_ZTS10ExtDerived")
// ONE: call void @llvm.ubsantrap(i8 2)
int derivedCastExt(Ext *e) { return static_cast<ExtDerived *>(e)->z; }

// CHECK-LABEL: define {{.*}}@_Z13unrelatedCastPv(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata !"_ZTS3Ext")
// ONE: call void @llvm.ubsantrap(i8 2)
int unrelatedCast(void *p) { return static_cast<Ext *>(p)->y; }

// CHECK-LABEL: define {{.*}}@_Z17unrelatedCastAnonPv(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata [[ANON]])
// CHECK-NOT: __cfi_slowpath
// CHECK: call void @llvm.ubsantrap(i8 2)
int unrelatedCastAnon(void *p) { return static_cast<Anon *>(p)->x; }

// A function type naming an internal class is distinct.
// CHECK-LABEL: define {{.*}}@_Z5icallv(
// ONE: call i1 @llvm.type.test(ptr %{{.*}}, metadata !{{[0-9]+}})
// ONE: call void @llvm.ubsantrap(i8 2)
int icall() { return gAnonFn(gAnon); }

// Deleting through a class that only adds an implicit destructor tests the
// least derived class with the same layout.
// CHECK-LABEL: define {{.*}}@_Z16deleteSameLayoutP9VDtorSame(
// CHECK: call i1 @llvm.type.test(ptr %{{.*}}, metadata !"_ZTS5VDtor")
void deleteSameLayout(VDtorSame *p) { delete p; }

static int anonFn(Anon *a) { return a->x; }
void make() {
  gAnon = new AnonDerived;
  gAnonFn = anonFn;
}

// CHECK-DAG: [[ANON_AP]] = !{i64 16, [[ANON]]}
// CHECK-DAG: [[ANON]] = distinct !{}
// CHECK-DAG: [[ANON_VV]] = !{i64 16, [[ANON_VV_ID]]}
// CHECK-DAG: [[ANON_VV_ID]] = distinct !{}
// CHECK-DAG: [[ANON_DERIVED]] = distinct !{}
// CHECK-DAG: [[PA_AP]] = !{i64 16, !"_ZTS9ParamAnon"}
// CHECK-DAG: [[PA_VMP]] = !{i64 16, [[PA_VMP_ID:![0-9]+]]}
// CHECK-DAG: [[PA_VMP_ID]] = distinct !{}

// Function definitions are emitted in a different order by the two code
// generators, so their !type metadata is checked on its own.
// The member function's !type is the node the non-virtual mfcall test uses.
// DEFS-DAG: define internal {{.*}}@_ZNK12_GLOBAL__N_14Anon2nvEv({{.*}} !type [[NV_T:![0-9]+]] {
// DEFS-DAG: [[NV_T]] = !{i64 0, [[NV_ID:![0-9]+]]}
// DEFS-DAG: [[NV_ID]] = distinct !{}
// DEFS-DAG: call i1 @llvm.type.test(ptr %{{.*}}, metadata [[NV_ID]])

// An internal function type: a distinct exact id and the external
// generalized id.
// DEFS-ONE-DAG: define internal {{.*}}@_ZL6anonFnPN12_GLOBAL__N_14AnonE({{.*}} !type [[FN_T:![0-9]+]] !type [[FN_GEN:![0-9]+]] {
// DEFS-ONE-DAG: [[FN_T]] = !{i64 0, [[FN_ID:![0-9]+]]}
// DEFS-ONE-DAG: [[FN_ID]] = distinct !{}
// DEFS-ONE-DAG: [[FN_GEN]] = !{i64 0, !"_ZTSFiPvE.generalized"}
// DEFS-ONE-DAG: call i1 @llvm.type.test(ptr %{{.*}}, metadata [[FN_ID]])
