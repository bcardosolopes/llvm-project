// A TU-local record is not the same type as a look-alike in another TU, even
// when cir-link unifies the two: here both inputs define an
// anonymous-namespace Plain of the same layout, and the merged module has one
// record type for both. a.cpp never emits its own Plain's move assignment, so
// the only move assignment of that record in the merged module is b.cpp's --
// a different function of a different class (it negates). cir-move-opt used to
// take it and turn a.cpp's copy into a call to it: copyDead() returned -1.
//
// cir-link tags every local symbol with its input while passes run, and
// cir-move-opt pairs a copy only with a move function from the same input (or,
// for external records, with no tag on either). The tags are gone from the
// output.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN:   -O1 -c %t/a.cpp -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir -fclangir-fat-objects \
// RUN:   -O1 -c %t/b.cpp -o %t/b.o
// RUN: cir-link %t/a.o %t/b.o -o %t/linked.cir --emit-bytecode=false \
// RUN:   --passes=cir-move-opt 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --input-file=%t/linked.cir --implicit-check-not=cir.link_unit
//
// REMARK: a.cpp:[[#]]:{{[0-9]+}}: remark: [CIR-PASS-MISSED:cir-move-opt] no move constructor/assignment available for the copied type
// REMARK-NOT: transformed copy into move
//
// CHECK-LABEL: cir.func {{.*}}@_Z8copyDeadv(
// CHECK: cir.call @_ZN12_GLOBAL__N_15PlainaSERKS0_(
// CHECK-LABEL: cir.func {{.*}}@_Z6moveItv(
// CHECK: cir.call @_ZN12_GLOBAL__N_15PlainaSEOS0_(

//--- a.cpp
namespace {
struct Plain {
  int v = 0;
  Plain() = default;
  Plain &operator=(const Plain &o) {
    v = o.v;
    return *this;
  }
  Plain &operator=(Plain &&o);
};
} // namespace

int copyDead() {
  Plain a, b;
  a.v = 1;
  b = a;
  return b.v;
}

//--- b.cpp
namespace {
struct Plain {
  int v = 0;
  Plain() = default;
  Plain &operator=(const Plain &o) {
    v = o.v;
    return *this;
  }
  Plain &operator=(Plain &&o) {
    v = -o.v;
    return *this;
  }
};
} // namespace

int moveIt() {
  Plain a, b;
  a.v = 1;
  b = static_cast<Plain &&>(a);
  return b.v;
}
