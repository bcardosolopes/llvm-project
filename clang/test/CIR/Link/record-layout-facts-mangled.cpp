// RUN: rm -rf %t && split-file %s %t
//
// 1) C++ ODR record: cir.record_layout and cir.record_facts are keyed by the
// prefixed Itanium mangled name ("mangled.N3ns14PairE") rather than the printed
// name, keeping the keyspace disjoint from Local records even if a local type
// is named `N3ns14PairE`.
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/odr.cpp -o %t/odr.cir
// RUN: FileCheck %s --check-prefix=ODR-CIR < %t/odr.cir
// RUN: cir-link --emit-llvm %t/odr.cir -o %t/odr.bc
// RUN: llvm-dis %t/odr.bc -o - | FileCheck %s --check-prefix=ODR-LL
//
// 2) C++ Local records in anonymous namespaces: same local mangled name and
// same CIR body across two units, but different alignas / ABI facts. Local
// names stay unit-scoped (printed/renamed name), so cir-link splits to .m1
// and lowers both functions with distinct ABI passing conventions.
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/local1.cpp -o %t/local1.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/local2.cpp -o %t/local2.cir
// RUN: cir-link --emit-llvm %t/local1.cir %t/local2.cir -o %t/local.bc
// RUN: llvm-dis %t/local.bc -o - | FileCheck %s --check-prefix=LOCAL-LL
//
// 3) C records (scope = c): two C units defining `struct CRec` and
// `struct CTwoBody` with conflicting bodies/alignments keep distinct keys
// ("mangled.4CRec" vs "mangled.4CRec.m1") after cir-link splits them.
// RUN: %clang_cc1 -x c -std=c17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/c1.c -o %t/c1.cir
// RUN: %clang_cc1 -x c -std=c17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/c2.c -o %t/c2.cir
// RUN: cir-link --emit-llvm %t/c1.cir %t/c2.cir -o %t/c_split.bc
// RUN: llvm-dis %t/c_split.bc -o - | FileCheck %s --check-prefix=CSPLIT-LL
//
// 4) C + C++ shared struct: C emits `mangled c "6Shared"`, C++ emits
// `mangled "6Shared"` (ODR). Pointer-only in one unit and by-value in the
// other unify cleanly in BOTH link orders because both key facts by
// "mangled.6Shared".
// RUN: %clang_cc1 -x c -std=c17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/shared_c.c -o %t/shared_c.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/shared_cpp.cpp -o %t/shared_cpp.cir
// RUN: cir-link --emit-llvm %t/shared_c.cir %t/shared_cpp.cir -o %t/shared_12.bc
// RUN: cir-link --emit-llvm %t/shared_cpp.cir %t/shared_c.cir -o %t/shared_21.bc
// RUN: llvm-dis %t/shared_12.bc -o - | FileCheck %s --check-prefix=SHARED-LL
// RUN: llvm-dis %t/shared_21.bc -o - | FileCheck %s --check-prefix=SHARED-LL
//
// 5) Single-TU C tag vs typedef collision (`struct S` vs `typedef struct {} S;`):
// CIRGen gives them "S" and "S.0" with the same `mangled c "1S"`. Preserving
// the `.0` counter keeps their keys disjoint ("mangled.1S" vs "mangled.1S.0")
// for layout, facts, and copy_tbaa.
// RUN: %clang_cc1 -x c -std=c17 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/c_tag_td.c -o %t/c_tag_td.cir
// RUN: cir-link --emit-llvm %t/c_tag_td.cir -o %t/c_tag_td.bc
// RUN: llvm-dis %t/c_tag_td.bc -o - | FileCheck %s --check-prefix=CTAGTD-LL
//
// 6) Cross-TU C `S` vs `S.0` and 4-TU `S.m1` vs `S.0.m1` splits: preserving
// both `.0` and `.m1` keeps all 4 keys distinct.
// RUN: %clang_cc1 -x c -std=c17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/ctu1.c -o %t/ctu1.cir
// RUN: %clang_cc1 -x c -std=c17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/ctu2.c -o %t/ctu2.cir
// RUN: %clang_cc1 -x c -std=c17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/ctu3.c -o %t/ctu3.cir
// RUN: %clang_cc1 -x c -std=c17 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/ctu4.c -o %t/ctu4.cir
// RUN: cir-link --emit-llvm %t/ctu1.cir %t/ctu2.cir %t/ctu3.cir %t/ctu4.cir -o %t/ctu4way.bc
// RUN: llvm-dis %t/ctu4way.bc -o - | FileCheck %s --check-prefix=CTU4-LL
//
// 7) Mixed mangled (incomplete decl) + unmangled (complete def) in BOTH link
// orders on x86-64: lookup falls back from `recordFactKey` to `getName()`.
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-mangled-names -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/mix_inc.cpp -o %t/mix_inc.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -mllvm -cir-record-layout-facts \
// RUN:   -emit-cir %t/mix_def.cpp -o %t/mix_def.cir
// RUN: cir-link --emit-llvm %t/mix_inc.cir %t/mix_def.cir -o %t/mix_12.bc
// RUN: cir-link --emit-llvm %t/mix_def.cir %t/mix_inc.cir -o %t/mix_21.bc
// RUN: llvm-dis %t/mix_12.bc -o - | FileCheck %s --check-prefix=MIX-LL
// RUN: llvm-dis %t/mix_21.bc -o - | FileCheck %s --check-prefix=MIX-LL

//--- odr.cpp
namespace ns1 {
struct alignas(32) Pair {
  int a;
  float b;
};
} // namespace ns1

extern "C" float take_odr(ns1::Pair p) { return p.a + p.b; }

// Local struct whose printed name equals the ODR type's Itanium mangled name:
// must not collide with "mangled.N3ns14PairE".
extern "C" int take_local_same_spelling() {
  struct N3ns14PairE {
    int x;
  };
  N3ns14PairE v{7};
  return v.x;
}

// ODR-CIR: cir.record_facts = {
// ODR-CIR-SAME: mangled.N3ns14PairE =
// ODR-CIR-SAME: cir.record_layout = {
// ODR-CIR-SAME: mangled.N3ns14PairE =
// ODR-LL-LABEL: define dso_local float @take_odr(ptr {{.*}}byval({{.*}}) align 32

//--- local1.cpp
namespace {
struct LocalBox {
  int x;
};
} // namespace
extern "C" int use_local1(LocalBox b) { return b.x; }

//--- local2.cpp
namespace {
struct alignas(32) LocalBox {
  int x;
};
} // namespace
extern "C" int use_local2(LocalBox b) { return b.x; }

// LOCAL-LL-DAG: define dso_local i32 @use_local1(i32 %
// LOCAL-LL-DAG: define dso_local i32 @use_local2(ptr {{.*}}byval({{.*}}) align 32

//--- c1.c
struct CRec {
  int x;
};
struct CTwoBody {
  int a;
  float b;
};
int take_c1(struct CRec r) { return r.x; }
float take_tb1(struct CTwoBody r) { return r.a + r.b; }

//--- c2.c
struct CRec {
  _Alignas(32) int x;
};
struct CTwoBody {
  double x, y, z;
};
int take_c2(struct CRec r) { return r.x; }
double take_tb2(struct CTwoBody r) { return r.x + r.y + r.z; }

// CSPLIT-LL-DAG: define dso_local i32 @take_c1(i32 %
// CSPLIT-LL-DAG: define dso_local i32 @take_c2(ptr {{.*}}byval({{.*}}) align 32
// CSPLIT-LL-DAG: define dso_local float @take_tb1(i64 %
// CSPLIT-LL-DAG: define dso_local double @take_tb2(ptr {{.*}}byval({{.*}}) align 8

//--- shared_c.c
struct Shared {
  int a;
  float b;
};
int read_shared_ptr(const struct Shared *p) { return p->a; }

//--- shared_cpp.cpp
extern "C" {
struct Shared {
  int a;
  float b;
};
float take_shared_val(Shared s) { return s.a + s.b; }
}

// SHARED-LL-DAG: define dso_local i32 @read_shared_ptr(ptr
// SHARED-LL-DAG: define dso_local float @take_shared_val(i64 %

//--- c_tag_td.c
struct S {
  int x;
};
typedef struct {
  _Alignas(32) int y;
} S;
int take_tag(struct S a) { return a.x; }
int take_td(S b) { return b.y; }

// CTAGTD-LL-DAG: define dso_local i32 @take_tag(i32 %
// CTAGTD-LL-DAG: define dso_local i32 @take_td(ptr {{.*}}byval({{.*}}) align 32

//--- ctu1.c
struct S {
  int a;
};
int ctu_f1(struct S s) { return s.a; }

//--- ctu2.c
struct S {
  _Alignas(16) int a, b, c, d;
};
int ctu_f2(struct S s) { return s.a; }

//--- ctu3.c
int ctu_h3(void) {
  struct S { double d; };
  struct S x = {1.0};
  return (int)x.d;
}
struct S {
  int a;
};
int ctu_f3(struct S s) { return s.a; }

//--- ctu4.c
int ctu_h4(void) {
  struct S { double d; };
  struct S x = {2.0};
  return (int)x.d;
}
struct S {
  _Alignas(32) int a, b, c, d, e, f, g, h;
};
int ctu_f4(struct S s) { return s.a; }

// CTU4-LL-DAG: define dso_local i32 @ctu_f1(i32 %
// CTU4-LL-DAG: define dso_local i32 @ctu_f2(ptr {{.*}}byval({{.*}}) align 16
// CTU4-LL-DAG: define dso_local i32 @ctu_f3(i32 %
// CTU4-LL-DAG: define dso_local i32 @ctu_f4(ptr {{.*}}byval({{.*}}) align 32

//--- mix_inc.cpp
namespace ns1 {
struct MixS;
}
extern "C" void use_mix_ptr(ns1::MixS *p) { (void)p; }

//--- mix_def.cpp
namespace ns1 {
struct alignas(32) MixS {
  int a, b, c, d, e, f, g, h;
};
}
extern "C" int take_mix_s(ns1::MixS s) { return s.a; }

// MIX-LL-DAG: define dso_local void @use_mix_ptr(ptr
// MIX-LL-DAG: define dso_local i32 @take_mix_s(ptr {{.*}}byval({{.*}}) align 32
