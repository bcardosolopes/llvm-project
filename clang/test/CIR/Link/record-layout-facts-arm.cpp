// -cir-record-layout-facts on AArch64 and ARM: what call-convention lowering
// reads off a function's or a record's AST, written into the module before
// serialization takes the AST away.
//
// On functions: cir.reference_param on each parameter that is nonnull at
// every call (a reference, or the implicit object of a member function), and
// cir.instance_method on a C++ instance method, and cir.copy_tbaa: for each
// record the function passes or receives by value, the TBAA of a copy of it
// and of a pointer to it (tbaa_struct, indirect_tbaa), which follow the
// options of the unit. In the cir.record_facts entry of a padded AArch64
// record that holds an SVE type, its named field offsets
// (named_field_offsets). Lowering a fat object, or -emit-cir text, then
// matches lowering from the AST.
//
// RUN: rm -rf %t && split-file %s %t
//
// The facts in -emit-cir text, and none without the option.
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-cir -O1 \
// RUN:   -fpass-by-value-is-noalias -mllvm -cir-record-layout-facts \
// RUN:   %t/a64.cpp -o %t/a64.cir
// RUN: FileCheck --input-file=%t/a64.cir %s --check-prefix=CIR
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -emit-cir -O1 \
// RUN:   -fpass-by-value-is-noalias %t/a64.cpp -o %t/a64-off.cir
// RUN: FileCheck --input-file=%t/a64-off.cir %s --check-prefix=CIR-OFF
//
// AArch64 C++: noalias on a by-value record and nonnull at a call, from the
// fat object, from the text and from the AST.
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -Xclang -fpass-by-value-is-noalias -fclangir-fat-objects \
// RUN:   -mllvm -cir-record-layout-facts -c %t/a64.cpp -o %t/a64.o
// RUN: cir-link %t/a64.o --emit-llvm --emit-llvm-text -o %t/a64-fat.ll
// RUN: cir-link %t/a64.cir --emit-llvm --emit-llvm-text -o %t/a64-cir.ll
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -Xclang -fpass-by-value-is-noalias -S -emit-llvm \
// RUN:   -Xclang -disable-llvm-passes %t/a64.cpp -o %t/a64-ast.ll
// RUN: FileCheck --input-file=%t/a64-fat.ll %s --check-prefix=A64
// RUN: FileCheck --input-file=%t/a64-cir.ll %s --check-prefix=A64
// RUN: FileCheck --input-file=%t/a64-ast.ll %s --check-prefix=A64
//
// A padded pure scalable type keeps its scalable registers.
// RUN: %clang --target=aarch64-linux-android26 -march=armv8-a+sve \
// RUN:   -msve-vector-bits=256 -fclangir -O1 -fclangir-fat-objects \
// RUN:   -mllvm -cir-record-layout-facts -c %t/pst.c -o %t/pst.o
// RUN: cir-link %t/pst.o --emit-llvm --emit-llvm-text -o %t/pst-fat.ll
// RUN: %clang --target=aarch64-linux-android26 -march=armv8-a+sve \
// RUN:   -msve-vector-bits=256 -fclangir -O1 -S -emit-llvm \
// RUN:   -Xclang -disable-llvm-passes %t/pst.c -o %t/pst-ast.ll
// RUN: FileCheck --input-file=%t/pst-fat.ll %s --check-prefix=PST
// RUN: FileCheck --input-file=%t/pst-ast.ll %s --check-prefix=PST
//
// An Arm64EC variadic argument with a flexible array member goes indirect.
// RUN: %clang --target=arm64ec-pc-windows-msvc -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -c %t/fam.c -o %t/fam.o
// RUN: cir-link %t/fam.o --emit-llvm --emit-llvm-text -o %t/fam-fat.ll
// RUN: %clang --target=arm64ec-pc-windows-msvc -fclangir -O1 -S -emit-llvm \
// RUN:   -Xclang -disable-llvm-passes %t/fam.c -o %t/fam-ast.ll
// RUN: FileCheck --input-file=%t/fam-fat.ll %s --check-prefix=FAM
// RUN: FileCheck --input-file=%t/fam-ast.ll %s --check-prefix=FAM
//
// cir-link renames an anonymous C record, and a C record that two units
// define differently; each function's cir.copy_tbaa follows the new names.
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -c %t/anon.c -o %t/anon.o
// RUN: cir-link %t/anon.o --emit-llvm --emit-llvm-text -o %t/anon-fat.ll
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 -S -emit-llvm \
// RUN:   -Xclang -disable-llvm-passes %t/anon.c -o %t/anon-ast.ll
// RUN: FileCheck --input-file=%t/anon-fat.ll %s --check-prefix=ANON
// RUN: FileCheck --input-file=%t/anon-ast.ll %s --check-prefix=ANON
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -c %t/c1.c -o %t/c1.o
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -c %t/c2.c -o %t/c2.o
// RUN: cir-link %t/c1.o %t/c2.o --emit-llvm --emit-llvm-text -o %t/c12.ll
// RUN: FileCheck --input-file=%t/c12.ll %s --check-prefix=COLL
//
// A unit without strict aliasing keeps no copy TBAA, and takes none from the
// other unit's functions.
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -fno-strict-aliasing -c %t/c3.c -o %t/c3.o
// RUN: cir-link %t/c1.o %t/c3.o --emit-llvm --emit-llvm-text -o %t/c13.ll
// RUN: FileCheck --input-file=%t/c13.ll %s --check-prefix=MIX
//
// cir-link gives two anonymous records with one body one name. A function
// that copies both keeps their TBAA when it is the same, and drops it when it
// is not.
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -c %t/lambdas.cpp -o %t/lambdas.o
// RUN: cir-link %t/lambdas.o --emit-llvm --emit-llvm-text -o %t/lambdas.ll
// RUN: FileCheck --input-file=%t/lambdas.ll %s --check-prefix=LAMBDAS
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -c %t/dup.c -o %t/dup.o
// RUN: cir-link %t/dup.o --emit-llvm --emit-llvm-text -o %t/dup.ll
// RUN: FileCheck --input-file=%t/dup.ll %s --check-prefix=DUP
//
// Two units that define one record with and without an empty field still
// share one record.
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -c %t/k1.c -o %t/k1.o
// RUN: %clang --target=aarch64-linux-android26 -fclangir -O1 \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts \
// RUN:   -c %t/k2.c -o %t/k2.o
// RUN: cir-link %t/k1.o %t/k2.o --emit-llvm --emit-llvm-text -o %t/k12.ll
// RUN: FileCheck --input-file=%t/k12.ll %s --check-prefix=UNIFY

//--- a64.cpp
struct Str { char *p; unsigned long n; Str(const Str &); ~Str(); };
struct Big { long a[8]; };
struct Obj { int v; int get(const int &k) const; };
int byStr(Str s) { return (int)s.n; }
int byBig(Big b) { return (int)b.a[7]; }
int callBig(Big *b) { return byBig(*b); }
int useObj(Obj &o, int &k) { return o.get(k); }

// CIR-DAG: #[[STRPTR:tbaa_scalar[0-9]*]] = #cir.tbaa_scalar<id = "p1 _ZTS3Str"
// CIR-DAG: #[[BIGPTR:tbaa_scalar[0-9]*]] = #cir.tbaa_scalar<id = "p1 _ZTS3Big"
// CIR-DAG: cir.record_abi = {Str = 3 : i32}
// CIR-DAG: cir.func {{.*}}@_Z5byStr3Str({{.*}}cir.copy_tbaa = {Str = {indirect_tbaa = #[[STRPTR]], tbaa_struct = {{\[\[}}0, 8, {{.*}}{{\]\]}}}}
// CIR-DAG: cir.func {{.*}}@_Z5byBig3Big({{.*}}cir.copy_tbaa = {Big = {indirect_tbaa = #[[BIGPTR]], tbaa_struct = {{\[\[}}0, 64, #tbaa_omnipotent_char{{\]\]}}}}
// CIR-DAG: cir.func {{.*}}@_Z7callBigP3Big({{.*}}cir.copy_tbaa = {Big = {indirect_tbaa = #[[BIGPTR]], tbaa_struct = {{\[\[}}0, 64, #tbaa_omnipotent_char{{\]\]}}}}
// CIR-DAG: cir.func private @_ZNK3Obj3getERKi(!cir.ptr<!rec_Obj> {{{.*}}cir.reference_param{{.*}}}, !cir.ptr<!s32i> {{{.*}}cir.reference_param{{.*}}}) -> !s32i {{.*}}cir.instance_method
// CIR-DAG: cir.func {{.*}}@_Z6useObjR3ObjRi(%arg0: !cir.ptr<!rec_Obj> {{{.*}}cir.reference_param{{.*}}} {{.*}}, %arg1: !cir.ptr<!s32i> {{{.*}}cir.reference_param{{.*}}}

// CIR-OFF-NOT: cir.reference_param
// CIR-OFF-NOT: cir.instance_method
// CIR-OFF-NOT: cir.record_facts
// CIR-OFF-NOT: cir.copy_tbaa
// CIR-OFF: cir.record_abi = {Str = 3 : i32}

// A64: define {{.*}}i32 @_Z5byBig3Big(ptr dead_on_return noalias noundef %0)
// A64: call noundef i32 @_Z5byBig3Big(ptr dead_on_return noalias noundef %{{.*}})
// A64: call noundef i32 @_ZNK3Obj3getERKi(ptr noundef nonnull align 4 dereferenceable(4) %{{.*}}, ptr noundef nonnull align 4 dereferenceable(4) %{{.*}})

//--- pst.c
typedef __SVFloat32_t svfloat32_t;
typedef __SVBool_t svbool_t;
typedef svfloat32_t fv __attribute__((arm_sve_vector_bits(256)));
typedef svbool_t fp __attribute__((arm_sve_vector_bits(256)));
struct M { fv d; fp p; };
void take(struct M);
void g(struct M *m) { take(*m); }

// PST: call void @take(<vscale x 4 x float> %{{.*}}, <vscale x 16 x i1> %{{.*}})

//--- fam.c
struct F { int n; int d[]; };
void va(int, ...);
void g(struct F *f) { va(1, *f); }

// FAM: call void (i32, ...) @va(i32 noundef 1, ptr dead_on_return noundef %{{.*}})

//--- anon.c
struct { long a, b, c; } gA;
void takeA(__typeof__(gA));
void f(void) { takeA(gA); }

// ANON: call void @llvm.memcpy{{.*}}@gA{{.*}}, !tbaa.struct

//--- c1.c
struct S { long a, b, c; };
void t1(struct S);
void f1(struct S *p) { t1(*p); }

//--- c2.c
struct S { int i; double x; long l; float f; };
void t2(struct S);
void f2(struct S *p) { t2(*p); }

// COLL-DAG: %struct.S = type { i64, i64, i64 }
// COLL-DAG: %struct.S.m1 = type { i32, double, i64, float }
// COLL-LABEL: define {{.*}}void @f1(
// COLL: call void @llvm.memcpy{{.*}}i64 24{{.*}}, !tbaa.struct
// COLL-LABEL: define {{.*}}void @f2(
// COLL: call void @llvm.memcpy{{.*}}i64 32{{.*}}, !tbaa.struct

//--- c3.c
struct Q { long a; double b; long c; };
void t3(struct Q);
void f3(struct Q *p) { t3(*p); }

// MIX-LABEL: define {{.*}}void @f1(
// MIX: call void @llvm.memcpy{{.*}}, !tbaa.struct
// MIX-LABEL: define {{.*}}void @f3(
// MIX-NOT: !tbaa.struct
// MIX: ret void

//--- k1.c
struct S { long a; char c; } __attribute__((aligned(32)));
void t1(struct S);
void f1(struct S *p) { t1(*p); }

//--- k2.c
struct E {};
struct S { long a; struct E e; char c; } __attribute__((aligned(32)));
void t2(struct S);
void f2(struct S *p) { t2(*p); }

// UNIFY: %struct.S = type
// UNIFY-NOT: %struct.S.m1

//--- lambdas.cpp
struct W {
  int v;
  template <class F, class G>
  __attribute__((noinline)) int both(F onOk, G onErr) {
    return onOk() + onErr();
  }
  int go() { return both([this] { return v; }, [this] { return -v; }); }
};
int use(W &w) { return w.go(); }

// LAMBDAS: define {{.*}}@_Z3useR1W(

//--- dup.c
struct { long a, b, c; } gA;
struct { long x, y, z; } gB;
struct { long long x, y, z; } gC;
void take(__typeof__(gA), __typeof__(gB));
void takeC(__typeof__(gA), __typeof__(gC));
void same(void) { take(gA, gB); }
void differ(void) { takeC(gA, gC); }

// DUP-LABEL: define {{.*}}void @same(
// DUP: call void @llvm.memcpy{{.*}}, !tbaa.struct
// DUP: call void @llvm.memcpy{{.*}}, !tbaa.struct
// DUP-LABEL: define {{.*}}void @differ(
// DUP-NOT: !tbaa.struct
// DUP: ret void
