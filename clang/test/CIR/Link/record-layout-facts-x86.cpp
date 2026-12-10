// -cir-record-layout-facts on x86-64 and i686.
//
// On x86-64, -cir-record-layout-facts records the AST layout facts that
// X86_64ABIInfo needs to classify records without the clang AST: member counts,
// base-class and non-empty field offsets, bitfield storage offsets, a 128-bit
// user-data mask for padding queries, and record flags (empty, flexible array,
// dynamic class, transparent union, non-register C record). Lowering from a
// fat object or from -emit-cir matches lowering directly from the AST.
//
// On i686 (32-bit x86), X86_32ABIInfo still requires the clang AST and refuses
// serialized records when cir.record_layout is present.
//
// RUN: rm -rf %t && split-file %s %t
//
// i686 still refuses serialized records when -cir-record-layout-facts is on.
// RUN: %clang --target=i686-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/record.cpp -o %t/x86-record.o
// RUN: not cir-link %t/x86-record.o --emit-llvm -o %t/x86-record.bc 2>&1 \
// RUN: | FileCheck %s --check-prefix=X86-REFUSE
// X86-REFUSE: cannot lower the x86 calling convention of record 'HFA' from
// X86-REFUSE-SAME: serialized ClangIR: x86 needs the record's clang AST
//
// x86-64 fat object and -emit-cir both lower identically to direct clang.
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/record.cpp -o %t/x64-record.o
// RUN: cir-link %t/x64-record.o --emit-llvm --emit-llvm-text \
// RUN:   -o %t/x64-record-fat.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -emit-cir -mllvm -cir-record-layout-facts -O1 \
// RUN:   %t/record.cpp -o %t/x64-record.cir
// RUN: cir-link %t/x64-record.cir --emit-llvm --emit-llvm-text \
// RUN:   -o %t/x64-record-cir.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -O1 -S -emit-llvm %t/record.cpp -o %t/x64-record-ast.ll
// RUN: FileCheck --input-file=%t/x64-record-fat.ll %s --check-prefix=X64
// RUN: FileCheck --input-file=%t/x64-record-cir.ll %s --check-prefix=X64
// RUN: FileCheck --input-file=%t/x64-record-ast.ll %s --check-prefix=X64
//
// C transparent_union (pointer and promotable integer first members) and
// flexible array members on x86-64.
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/c_abi.c -o %t/x64-c.o
// RUN: cir-link %t/x64-c.o --emit-llvm --emit-llvm-text -o %t/x64-c-fat.ll
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -O1 -S -emit-llvm %t/c_abi.c -o %t/x64-c-ast.ll
// RUN: FileCheck --input-file=%t/x64-c-fat.ll %s --check-prefix=X64C
// RUN: FileCheck --input-file=%t/x64-c-ast.ll %s --check-prefix=X64C
//
// Same-body records with different x86 layout facts (bitfield vs non-bitfield
// in one TU, across two C TUs, and across C++ anonymous namespaces; FAM vs
// zero-length array) must not unify in cir-link.
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/same_body_a.c -o %t/same_body_a.o
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/same_body_b.c -o %t/same_body_b.o
// RUN: cir-link %t/same_body_a.o %t/same_body_b.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/same_body_ab.ll
// RUN: FileCheck --input-file=%t/same_body_ab.ll %s --check-prefix=SAMEBODY
// RUN: cir-link %t/same_body_b.o %t/same_body_a.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/same_body_ba.ll
// RUN: FileCheck --input-file=%t/same_body_ba.ll %s --check-prefix=SAMEBODY-BA
//
// Win64 MSVC C++ still refuses serialized records until MicrosoftCXXABI
// serializes its record ABI rules.
// RUN: %clang --target=x86_64-pc-windows-msvc -fclangir -fno-ms-volatile \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/msvc.cpp -o %t/msvc.o
// RUN: not cir-link %t/msvc.o --emit-llvm -o %t/msvc.bc 2>&1 \
// RUN: | FileCheck %s --check-prefix=MSVC-REFUSE
// MSVC-REFUSE: cannot lower the x86 calling convention of record 'NonTrivCopy'
//
// Two records of one name and body whose cir.record_facts differ are two
// records: each keeps its own facts. (Entries for records an input does not
// hold are dropped; see record-facts-orphans.cir.)
// RUN: cir-link %t/conflict_a.cir %t/conflict_b.cir -o - \
// RUN:   | FileCheck %s --check-prefix=FACTSPLIT
// FACTSPLIT: cir.record_facts = {Bad = {flags = 16 : i64, num_real_members = 1 : i64},
// FACTSPLIT-SAME: Bad.m1 = {flags = 17 : i64, num_real_members = 1 : i64}}
// FACTSPLIT: @fa(%arg0: !cir.ptr<!rec_Bad>
// FACTSPLIT: @fb(%arg0: !cir.ptr<!rec_Bad2Em1>
//
// A record used by value in one TU and only through a pointer in another must
// stay unified (no spurious .m1 split) when both TUs carry cir.record_facts.
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/ptr_byval_a.c -o %t/ptr_byval_a.o
// RUN: %clang --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/ptr_byval_b.c -o %t/ptr_byval_b.o
// RUN: cir-link %t/ptr_byval_a.o %t/ptr_byval_b.o --emit-llvm \
// RUN:   --emit-llvm-text -o %t/ptr_byval.ll
// RUN: FileCheck --input-file=%t/ptr_byval.ll %s --check-prefix=PTRBYVAL
// PTRBYVAL-NOT: %struct.Shared.m1
//
// Without -cir-record-layout-facts no table is written, and cir-link refuses
// the input; with -cir-record-layout-facts-check=off it lowers from CIR's own
// layout, as before.
// RUN: %clang --target=x86_64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/record.cpp -o %t/x64-record-off.o
// RUN: not cir-link %t/x64-record-off.o --emit-llvm -o %t/x64-record-off.bc \
// RUN:   2>&1 | FileCheck %s --check-prefix=REFUSE
// REFUSE: error: {{.*}}x64-record-off.o holds records, such as
// RUN: cir-link -cir-record-layout-facts-check=off %t/x64-record-off.o \
// RUN:   --emit-llvm -o %t/x64-record-off.bc
//
// x86-64 classifies a record from its field offsets too, so it refuses a
// record even where CIR's size and alignment are clang's; aarch64 does not.
// RUN: %clang --target=x86_64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/plain.cpp -o %t/x64-plain-off.o
// RUN: not cir-link %t/x64-plain-off.o -o %t/x64-plain-off.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=PLAIN-REFUSE
// PLAIN-REFUSE: error: {{.*}}x64-plain-off.o holds records, such as 'Plain'
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/plain.cpp -o %t/a64-plain-off.o
// RUN: cir-link %t/a64-plain-off.o -o %t/a64-plain-off.cir
//
// RUN: %clang --target=x86_64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/scalar.cpp -o %t/x64-scalar.o
// RUN: cir-link %t/x64-scalar.o --emit-llvm --emit-llvm-text \
// RUN: -o %t/x64-scalar.ll
// RUN: FileCheck --input-file=%t/x64-scalar.ll %s --check-prefix=SCALAR
// SCALAR: define {{.*}}i32 @_Z3addii(i32

//--- record.cpp
struct Empty {};
struct HFA { float a, b, c; };
struct alignas(16) Align16Float2 { float x, y; };
struct EmptyBeforeDouble { Empty e; double d; };
struct EBO : Empty { float x; double y; };
struct CharDouble { char c; double d; };
struct BFSmall { int a : 3; int b : 5; };
struct BFStraddle { int x; unsigned long long a : 40; int b : 4; };
struct __attribute__((packed)) PackedUnaligned { char c; int x; };
struct __attribute__((packed)) PackedBF { char c; int a : 12; };
struct BaseF { float a; };
struct BaseI { int b; };
struct DerivedMI : BaseF, BaseI { float c; };
struct IndirOnly { float x, y, z; };

// X64: define {{.*}}float @_Z3sum3HFA(<2 x float>{{.*}}, float
float sum(HFA h) { return h.a + h.b + h.c; }

// X64: define {{.*}}void @_Z9ret_empty5Empty()
Empty ret_empty(Empty e) { return e; }

// X64: define {{.*}}<2 x float> @_Z10ret_a16_f213Align16Float2(<2 x float>
Align16Float2 ret_a16_f2(Align16Float2 v) { return v; }

// X64: define {{.*}}double @_Z13ret_empty_dbl17EmptyBeforeDouble(double
EmptyBeforeDouble ret_empty_dbl(EmptyBeforeDouble v) { return v; }

// X64: define {{.*}}{ float, double } @_Z7ret_ebo3EBO(float{{.*}}, double
EBO ret_ebo(EBO v) { return v; }

// X64: define {{.*}}{ i8, double } @_Z12ret_char_dbl10CharDouble(i8{{.*}}, double
CharDouble ret_char_dbl(CharDouble v) { return v; }

// X64: define {{.*}}i32 @_Z12ret_bf_small7BFSmall(i32
BFSmall ret_bf_small(BFSmall v) { return v; }

// X64: define {{.*}}{ i32, i64 } @_Z15ret_bf_straddle10BFStraddle(i32{{.*}}, i64
BFStraddle ret_bf_straddle(BFStraddle v) { return v; }

// X64: define {{.*}}void @_Z12ret_pack_bad15PackedUnaligned(ptr{{.*}}sret(%struct.PackedUnaligned){{.*}}, ptr{{.*}}byval(%struct.PackedUnaligned)
PackedUnaligned ret_pack_bad(PackedUnaligned v) { return v; }

// X64: define {{.*}}i24 @_Z11ret_pack_bf8PackedBF(i24
PackedBF ret_pack_bf(PackedBF v) { return v; }

// X64: define {{.*}}{ i64, float } @_Z10ret_drv_mi9DerivedMI(i64{{.*}}, float
DerivedMI ret_drv_mi(DerivedMI v) { return v; }

// Indirect function pointer carrying a record not passed by value directly.
// X64: define {{.*}}float @_Z10call_indirPF9IndirOnlyS_EPS_(
// X64: call { <2 x float>, float } %
float call_indir(IndirOnly (*fn)(IndirOnly), IndirOnly *p) {
  IndirOnly r = fn(*p);
  return r.x + r.y + r.z;
}

//--- c_abi.c
typedef union __attribute__((transparent_union)) {
  int *ip;
  long l;
} TU;

typedef union __attribute__((transparent_union)) {
  short s;
  unsigned short us;
} TUs;

// X64C: define {{.*}}i64 @take_tu(ptr
long take_tu(TU u) { return u.l; }

// X64C: define {{.*}}i32 @take_tus(i16 {{.*}}signext
int take_tus(TUs u) { return u.s; }

//--- same_body_a.c
struct __attribute__((packed)) S { char c; unsigned x : 32; };
struct F { int n; int a[]; };
// SAMEBODY: define {{.*}}i40 @f1(i40
struct S f1(struct S v) { return v; }
// SAMEBODY: define {{.*}}i32 @take_fam(ptr {{.*}}byval(%struct.F)
int take_fam(struct F v) { return v.n; }

//--- same_body_b.c
struct __attribute__((packed)) S { char c; unsigned x; };
struct F { int n; int a[0]; };
// SAMEBODY: define {{.*}}void @f2(ptr {{.*}}sret(%struct.S.m1){{.*}}, ptr {{.*}}byval(%struct.S.m1)
// SAMEBODY-BA: define {{.*}}void @f2(ptr {{.*}}sret(%struct.S){{.*}}, ptr {{.*}}byval(%struct.S)
struct S f2(struct S v) { return v; }
// SAMEBODY: define {{.*}}i32 @take_zla(i32
// SAMEBODY-BA: define {{.*}}i32 @take_zla(i32
// SAMEBODY-BA: define {{.*}}i40 @f1(i40
// SAMEBODY-BA: define {{.*}}i32 @take_fam(ptr {{.*}}byval(%struct.F.m1)
int take_zla(struct F v) { return v.n; }

//--- msvc.cpp
struct NonTrivCopy { int x; NonTrivCopy(const NonTrivCopy &); };
int take_ntc(NonTrivCopy v) { return v.x; }

//--- conflict_a.cir
!s32i = !cir.int<s, 32>
!rec_Bad = !cir.record<struct "Bad" {!s32i}>
module attributes {
  cir.triple = "x86_64-unknown-linux-gnu",
  cir.record_facts = {Bad = {flags = 16 : i64, num_real_members = 1 : i64}}
} {
  cir.func dso_local @fa(%arg0: !cir.ptr<!rec_Bad>) { cir.return }
}

//--- conflict_b.cir
!s32i = !cir.int<s, 32>
!rec_Bad = !cir.record<struct "Bad" {!s32i}>
module attributes {
  cir.triple = "x86_64-unknown-linux-gnu",
  cir.record_facts = {Bad = {flags = 17 : i64, num_real_members = 1 : i64}}
} {
  cir.func dso_local @fb(%arg0: !cir.ptr<!rec_Bad>) { cir.return }
}

//--- ptr_byval_a.c
struct Shared { int x; float y; };
struct Shared id_shared(struct Shared s) { return s; }

//--- ptr_byval_b.c
struct Shared { int x; float y; };
struct Holder { struct Shared *p; int k; };
int read_shared(struct Holder *h) { return h->p->x + h->k; }

//--- scalar.cpp
int add(int a, int b) { return a + b; }

//--- plain.cpp
struct Plain { int a; float b; };
Plain mk_plain(int a) { return {a, 1.5f}; }
