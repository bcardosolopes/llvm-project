// dead-moved-from-dtor's moved-from proof names a member by the subobject that
// holds it (its record type and byte offset in the object) and by its index.
// It used to name a member by its index alone, while the pointers it follows
// include base-class addresses. A derived record and its bases number their
// members independently, so a move constructor that zeroed an inherited member
// made the proof treat the derived record's own member with the same index as
// zeroed, and the pass erased a destructor that still had a resource to free.
// A base that occurs twice is told apart by its offset.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,INTRA
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -fclangir-dead-moved-from-dtor-ipa \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefixes=CHECK,IPA

struct Res {
  ~Res();
};

struct B {
  Res *a = nullptr;
  Res *q = nullptr;
};

// `q` is member 1 of `B`, and `p` is member 1 of `Inherited` (member 0 is the
// `B` base). The move constructor zeroes the source's `q`; the moved-from
// object still owns `p`.
struct Inherited : B {
  Res *p = nullptr;
  Inherited() {}
  Inherited(Inherited &&o) : p(new Res) { o.q = nullptr; }
  ~Inherited() {
    if (p)
      delete p;
  }
};
void sinkInherited(Inherited);

// CHECK-LABEL: cir.func{{.*}} @_Z18inherited_zeroed_qv()
// CHECK: cir.call @_ZN9InheritedD1Ev(%0)
// CHECK: cir.return
void inherited_zeroed_q() {
  Inherited a;
  sinkInherited(static_cast<Inherited &&>(a));
}

// The same record, reached through the interprocedural path: `consume` moves
// its parameter on every path, so only the moved-from proof keeps `~Inherited`.
void consume(Inherited &&x) { sinkInherited(static_cast<Inherited &&>(x)); }

// CHECK-LABEL: cir.func{{.*}} @_Z22inherited_zeroed_q_ipav()
// CHECK: cir.call @_ZN9InheritedD1Ev(%0)
// CHECK: cir.return
void inherited_zeroed_q_ipa() {
  Inherited a;
  consume(static_cast<Inherited &&>(a));
}

// The reverse: the move constructor zeroes the derived record's own `p`, and
// the destructor tests the inherited `q`, which the source still owns.
struct OwnZeroed : B {
  Res *p = nullptr;
  OwnZeroed() {}
  OwnZeroed(OwnZeroed &&o) : p(o.p) { o.p = nullptr; }
  ~OwnZeroed() {
    if (q)
      delete q;
  }
};
void sinkOwnZeroed(OwnZeroed);

// CHECK-LABEL: cir.func{{.*}} @_Z12own_zeroed_pv()
// CHECK: cir.call @_ZN9OwnZeroedD1Ev(%0)
// CHECK: cir.return
void own_zeroed_p() {
  OwnZeroed a;
  sinkOwnZeroed(static_cast<OwnZeroed &&>(a));
}

// The move constructor zeroes the inherited `q` and the destructor tests that
// same `q`: destroying the moved-from object does nothing, and the pass still
// erases its destructor.
struct BaseZeroed : B {
  BaseZeroed() {}
  BaseZeroed(BaseZeroed &&o) {
    q = o.q;
    o.q = nullptr;
  }
  ~BaseZeroed() {
    if (q)
      delete q;
  }
};
void sinkBaseZeroed(BaseZeroed);
void consume(BaseZeroed &&x) { sinkBaseZeroed(static_cast<BaseZeroed &&>(x)); }

// CHECK-LABEL: cir.func{{.*}} @_Z13base_zeroed_qv()
// CHECK-NOT: cir.call @_ZN10BaseZeroedD1Ev(%0)
// CHECK: cir.return
void base_zeroed_q() {
  BaseZeroed a;
  sinkBaseZeroed(static_cast<BaseZeroed &&>(a));
}

// CHECK-LABEL: cir.func{{.*}} @_Z17base_zeroed_q_ipav()
// INTRA: cir.call @_ZN10BaseZeroedD1Ev(%0)
// IPA-NOT: cir.call @_ZN10BaseZeroedD1Ev(%0)
// CHECK: cir.return
void base_zeroed_q_ipa() {
  BaseZeroed a;
  consume(static_cast<BaseZeroed &&>(a));
}

// `B` occurs twice, at offset 0 (through `B1`) and at offset 24 (through
// `B2`). The move constructor zeroes the `q` of the first one; the destructor
// tests the `q` of the second one, which the source still owns.
struct B1 : B {
  int x = 0;
};
struct B2 : B {
  int y = 0;
};
struct OtherBaseZeroed : B1, B2 {
  OtherBaseZeroed() {}
  OtherBaseZeroed(OtherBaseZeroed &&o) { static_cast<B1 &>(o).q = nullptr; }
  ~OtherBaseZeroed() {
    if (static_cast<B2 *>(this)->q)
      delete static_cast<B2 *>(this)->q;
  }
};
void sinkOtherBaseZeroed(OtherBaseZeroed);

// CHECK-LABEL: cir.func{{.*}} @_Z17other_base_zeroedv()
// CHECK: cir.call @_ZN15OtherBaseZeroedD1Ev(%0)
// CHECK: cir.return
void other_base_zeroed() {
  OtherBaseZeroed a;
  sinkOtherBaseZeroed(static_cast<OtherBaseZeroed &&>(a));
}

// The move constructor and the destructor use the `q` of the same `B`, at
// offset 24, so the destructor is erased.
struct SameBaseZeroed : B1, B2 {
  SameBaseZeroed() {}
  SameBaseZeroed(SameBaseZeroed &&o) {
    static_cast<B2 *>(this)->q = static_cast<B2 &>(o).q;
    static_cast<B2 &>(o).q = nullptr;
  }
  ~SameBaseZeroed() {
    if (static_cast<B2 *>(this)->q)
      delete static_cast<B2 *>(this)->q;
  }
};
void sinkSameBaseZeroed(SameBaseZeroed);

// CHECK-LABEL: cir.func{{.*}} @_Z16same_base_zeroedv()
// CHECK-NOT: cir.call @_ZN14SameBaseZeroedD1Ev(%0)
// CHECK: cir.return
void same_base_zeroed() {
  SameBaseZeroed a;
  sinkSameBaseZeroed(static_cast<SameBaseZeroed &&>(a));
}
