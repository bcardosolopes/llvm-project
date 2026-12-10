// REQUIRES: arm-registered-target
// The size, alignment and emptiness of records survive the fat object.
//
// Target lowering read them off the record's clang AST, which the CIR a fat
// object carries does not have, and fell back to CIR's own record layout. That
// layout does not see alignment attributes, and it does not know which C++
// records are empty. cir-link then aligned an alignas(16) record's sret to 4,
// passed an 8-aligned record in an odd register pair on armv7, returned an
// alignas(16) record as [2 x i64] instead of i128 on aarch64, and returned an
// empty record as i8 where clang returns void. Wherever such code met code
// built by clang, caller and callee disagreed.
//
// With -cir-record-layout-facts, clang records the AST's facts as
// cir.record_layout when it captures the CIR, cir-link merges the tables, and
// target lowering reads them for a record without an AST. A callee lowered
// from its fat object and a caller lowered by clang then agree, and the other
// way round.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/def.cpp -o %t/a64-def.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/use.cpp -o %t/a64-use.o
// RUN: %clang --target=armv7a-unknown-linux-androideabi -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/def.cpp -o %t/a32-def.o
// RUN: %clang --target=armv7a-unknown-linux-androideabi -fclangir \
// RUN:   -fclangir-fat-objects -mllvm -cir-record-layout-facts -O1 \
// RUN:   -c %t/use.cpp -o %t/a32-use.o
//
// Without -cir-record-layout-facts no table is written, only the records
// whose size or alignment CIR's own layout does not give, and cir-link refuses
// the input. With -cir-record-layout-facts-check=warn it warns and goes on;
// with =off it lowers the records from CIR's own layout, as before.
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/def.cpp -o %t/a64-def-off.o
// RUN: not cir-link %t/a64-def-off.o %t/a64-use.o -o %t/a64-off.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REFUSE
// REFUSE: error: {{.*}}a64-def-off.o holds records, such as '{{.+}}', that
// REFUSE-SAME: need the record layout facts to be passed and aligned as clang
// REFUSE-SAME: does, but has no cir.record_layout table
// REFUSE-NOT: a64-use.o holds
// RUN: cir-link -cir-record-layout-facts-check=warn %t/a64-def-off.o \
// RUN:   -o %t/a64-off.cir 2>&1 | FileCheck %s --check-prefix=WARN
// WARN: warning: {{.*}}a64-def-off.o holds records, such as
// RUN: cir-opt %t/a64-off.cir | FileCheck %s --check-prefix=OFF-TABLE
// OFF-TABLE: cir.record_layout_lost = [
// OFF-TABLE-SAME: "Opt2<Exposure>"
// OFF-TABLE-NOT: cir.record_layout =
// The lowering itself refuses the merged module.
// RUN: not cir-translate -cir-to-llvmir %t/a64-off.cir -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REFUSE-LOWER
// REFUSE-LOWER: error: serialized ClangIR holds records, such as
// RUN: cir-link -cir-record-layout-facts-check=off %t/a64-def-off.o \
// RUN:   --emit-llvm --emit-llvm-text -o %t/a64-def-off.ll
// RUN: FileCheck --input-file=%t/a64-def-off.ll %s --check-prefix=A64-OFF
// A64-OFF: define {{.*}}[2 x i64] @_Z8make_a16f(float
// A64-OFF: define {{.*}}i8 @_Z10make_emptyv()
// A64-OFF: define {{.*}}void @_Z9expansionf(ptr {{.*}}sret(%struct.Matrix66) align 4
// A64-OFF: define {{.*}}void @_Z8exposurei(ptr {{.*}}sret(%"struct.Opt2<Exposure>") align 1
//
// The table, as captured and as merged: size, alignment and unadjusted
// alignment in bits, the alignment requirement, and the empty flags.
// RUN: cir-link %t/a64-def.o %t/a64-use.o -o %t/a64.cir
// RUN: cir-opt %t/a64.cir | FileCheck %s --check-prefix=TABLE
// TABLE: cir.record_layout = {A16 = array<i64: 128, 128, 32, 2, 0>,
// TABLE-SAME: Big = array<i64: 1280, 256, 32, 2, 0>,
// TABLE-SAME: Empty = array<i64: 8, 8, 8, 0, 3>,
//
// Each side lowered from its fat object by cir-link, and by clang itself.
// RUN: cir-link %t/a64-def.o --emit-llvm --emit-llvm-text -o %t/a64-def-fat.ll
// RUN: cir-link %t/a64-use.o --emit-llvm --emit-llvm-text -o %t/a64-use-fat.ll
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN: -O1 -S -emit-llvm %t/def.cpp -o %t/a64-def.ll
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN: -O1 -S -emit-llvm %t/use.cpp -o %t/a64-use.ll
// RUN: FileCheck --input-file=%t/a64-def-fat.ll %s --check-prefix=A64-DEF
// RUN: FileCheck --input-file=%t/a64-def.ll %s --check-prefix=A64-DEF
// RUN: FileCheck --input-file=%t/a64-use-fat.ll %s --check-prefix=A64-USE
// RUN: FileCheck --input-file=%t/a64-use.ll %s --check-prefix=A64-USE
//
// RUN: cir-link %t/a32-def.o --emit-llvm --emit-llvm-text -o %t/a32-def-fat.ll
// RUN: cir-link %t/a32-use.o --emit-llvm --emit-llvm-text -o %t/a32-use-fat.ll
// RUN: %clang --target=armv7a-unknown-linux-androideabi -fclangir \
// RUN: -O1 -S -emit-llvm %t/def.cpp -o %t/a32-def.ll
// RUN: %clang --target=armv7a-unknown-linux-androideabi -fclangir \
// RUN: -O1 -S -emit-llvm %t/use.cpp -o %t/a32-use.ll
// RUN: FileCheck --input-file=%t/a32-def-fat.ll %s --check-prefix=A32-DEF
// RUN: FileCheck --input-file=%t/a32-def.ll %s --check-prefix=A32-DEF
// RUN: FileCheck --input-file=%t/a32-use-fat.ll %s --check-prefix=A32-USE
// RUN: FileCheck --input-file=%t/a32-use.ll %s --check-prefix=A32-USE

//--- types.h
struct alignas(16) A16 { float x, y; };
struct Pair { char c; alignas(8) int x; };
union U { char c; int i; };
struct Opt { union { char dummy; int val; }; bool has; };
struct HFA { float a, b, c; };
struct alignas(32) Big { float m[36]; };
struct Empty {};
// Eigen's fixed-size storage: only the array member is 16-aligned.
struct Matrix66 { alignas(16) float data[36]; };
// libc++'s optional: a union of a char and the value, in a base class.
struct Exposure { int code; float fraction, boost, peak, blend, white; };
template <class T> struct OptBase {
  union { char null_state; T val; };
  bool engaged;
  OptBase() : null_state(), engaged(false) {}
};
template <class T> struct Opt2 : OptBase<T> {};

//--- def.cpp
#include "types.h"
// A64-DEF: define {{.*}}i128 @_Z8make_a16f(float
// A32-DEF: define {{.*}}void @_Z8make_a16f(ptr {{.*}}sret(%struct.A16) align 16
A16 make_a16(float f) { return {f, f}; }
// A64-DEF: define {{.*}}float @_Z8take_a16i3A16(i32 noundef %0, [2 x i64] %1)
// A32-DEF: define {{.*}}float @_Z8take_a16i3A16(i32 noundef %0, [4 x i32] %1)
float take_a16(int, A16 v) { return v.x + v.y; }
// A64-DEF: define {{.*}}[2 x i64] @_Z9make_pairi(i32
// A32-DEF: define {{.*}}void @_Z9make_pairi(ptr {{.*}}sret(%struct.Pair) align 8
Pair make_pair(int x) { return {'a', x}; }
// The 8-aligned record starts at an even register pair on armv7.
// A64-DEF: define {{.*}}i32 @_Z9take_pairi4Pair(i32 noundef %0, [2 x i64] %1)
// A32-DEF: define {{.*}}i32 @_Z9take_pairi4Pair(i32 noundef %0, [2 x i64] %1)
int take_pair(int, Pair p) { return p.x; }
// A64-DEF: define {{.*}}i32 @_Z6make_ui(i32
// A32-DEF: define {{.*}}i32 @_Z6make_ui(i32
U make_u(int i) { U u; u.i = i; return u; }
// A64-DEF: define {{.*}}i64 @_Z8make_opti(i32
// A32-DEF: define {{.*}}void @_Z8make_opti(ptr {{.*}}sret(%struct.Opt) align 4
Opt make_opt(int v) { Opt o; o.val = v; o.has = true; return o; }
// A64-DEF: define {{.*}}%struct.HFA @_Z8make_hfaf(float
// A32-DEF: define {{.*}}void @_Z8make_hfaf(ptr {{.*}}sret(%struct.HFA) align 4
HFA make_hfa(float f) { return {f, f, f}; }
// A64-DEF: define {{.*}}void @_Z8make_bigf(ptr {{.*}}sret(%struct.Big) align 32
// A32-DEF: define {{.*}}void @_Z8make_bigf(ptr {{.*}}sret(%struct.Big) align 32
Big make_big(float f) { Big b{}; b.m[0] = f; return b; }
// A64-DEF: define {{.*}}void @_Z10make_emptyv()
// A32-DEF: define {{.*}}void @_Z10make_emptyv()
Empty make_empty() { return {}; }
// A64-DEF: define {{.*}}i32 @_Z10take_empty5Emptyi(i64 %0, i32
// A32-DEF: define {{.*}}i32 @_Z10take_empty5Emptyi(i8 %0, i32
int take_empty(Empty, int x) { return x; }
// Found in an app: a function returning an `Eigen::Matrix<float, 6, 6>`,
// whose sret cir-link aligned 4.
// A64-DEF: define {{.*}}void @_Z9expansionf(ptr {{.*}}sret(%struct.Matrix66) align 16
// A32-DEF: define {{.*}}void @_Z9expansionf(ptr {{.*}}sret(%struct.Matrix66) align 16
Matrix66 expansion(float f) { Matrix66 m{}; m.data[0] = f; return m; }
// And `Dav1dItmCpu::adaptiveExposure` returns a `std::optional`, whose sret
// cir-link aligned 1: CIR's layout gave the union alignment 1.
// A64-DEF: define {{.*}}void @_Z8exposurei(ptr {{.*}}sret(%"struct.Opt2<Exposure>") align 4
// A32-DEF: define {{.*}}void @_Z8exposurei(ptr {{.*}}sret(%"struct.Opt2<Exposure>") align 4
Opt2<Exposure> exposure(int k) {
  Opt2<Exposure> o;
  o.val.code = k;
  o.engaged = true;
  return o;
}

//--- use.cpp
#include "types.h"
A16 make_a16(float);
float take_a16(int, A16);
Pair make_pair(int);
int take_pair(int, Pair);
U make_u(int);
Opt make_opt(int);
HFA make_hfa(float);
Big make_big(float);
Empty make_empty();
int take_empty(Empty, int);
Matrix66 expansion(float);
Opt2<Exposure> exposure(int);
// A64-USE-LABEL: define {{.*}}@_Z3usev()
// A64-USE: call i128 @_Z8make_a16f(float
// A64-USE: call [2 x i64] @_Z9make_pairi(i32
// A64-USE: call i32 @_Z6make_ui(i32
// A64-USE: call i64 @_Z8make_opti(i32
// A64-USE: call %struct.HFA @_Z8make_hfaf(float
// A64-USE: call void @_Z8make_bigf(ptr {{.*}}sret(%struct.Big) align 32
// A64-USE: call void @_Z10make_emptyv()
// A64-USE: call noundef float @_Z8take_a16i3A16(i32 noundef 1, [2 x i64]
// A64-USE: call noundef i32 @_Z9take_pairi4Pair(i32 noundef 2, [2 x i64]
// A64-USE: call noundef i32 @_Z10take_empty5Emptyi(i64
// A64-USE: call void @_Z9expansionf(ptr {{.*}}sret(%struct.Matrix66) align 16
// A64-USE: call void @_Z8exposurei(ptr {{.*}}sret(%"struct.Opt2<Exposure>") align 4
// A32-USE-LABEL: define {{.*}}@_Z3usev()
// A32-USE: call void @_Z8make_a16f(ptr {{.*}}sret(%struct.A16) align 16
// A32-USE: call void @_Z9make_pairi(ptr {{.*}}sret(%struct.Pair) align 8
// A32-USE: call i32 @_Z6make_ui(i32
// A32-USE: call void @_Z8make_opti(ptr {{.*}}sret(%struct.Opt) align 4
// A32-USE: call void @_Z8make_hfaf(ptr {{.*}}sret(%struct.HFA) align 4
// A32-USE: call void @_Z8make_bigf(ptr {{.*}}sret(%struct.Big) align 32
// A32-USE: call void @_Z10make_emptyv()
// A32-USE: call noundef float @_Z8take_a16i3A16(i32 noundef 1, [4 x i32]
// A32-USE: call noundef i32 @_Z9take_pairi4Pair(i32 noundef 2, [2 x i64]
// A32-USE: call noundef i32 @_Z10take_empty5Emptyi(i8
// A32-USE: call void @_Z9expansionf(ptr {{.*}}sret(%struct.Matrix66) align 16
// A32-USE: call void @_Z8exposurei(ptr {{.*}}sret(%"struct.Opt2<Exposure>") align 4
float use() {
  A16 a = make_a16(1);
  Pair p = make_pair(2);
  U u = make_u(3);
  Opt o = make_opt(4);
  HFA h = make_hfa(5);
  Big b = make_big(6);
  make_empty();
  float r = take_a16(1, a) + take_pair(2, p) + u.i + o.val + h.a + b.m[0] +
            take_empty({}, 7);
  Matrix66 m = expansion(8);
  Opt2<Exposure> e = exposure(9);
  return r + m.data[0] + e.val.fraction;
}
