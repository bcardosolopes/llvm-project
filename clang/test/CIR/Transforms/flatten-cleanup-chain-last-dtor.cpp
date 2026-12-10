// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fcxx-exceptions -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: cir-opt --cir-flatten-cfg %t.cir -o %t.flat.cir
// RUN: FileCheck --input-file=%t.flat.cir %s

// FlattenCFG shares the common tails of cleanup regions. A region that ends
// by branching to the enclosing cleanup must keep its last destructor when
// it is rewritten to use a shared tail. Here the cleanup of `use(z)` and of
// `use(w)` ends with `~t`, then continues to the cleanup that destroys `c`.

struct N {
  ~N();
};
struct P {
  P &operator=(P &&) noexcept;
  ~P();
};
N make();
P getp();
void use(const N &);
struct C {
  ~C();
  P x, y;
};

void f() {
  C c;
  {
    N t = make();
    use(t);
    c.x = getp();
    N z = make();
    use(z);
    c.y = getp();
    N w = make();
    use(w);
  }
}

// CHECK-LABEL: cir.func {{.*}} @_Z1fv()
// CHECK: %[[C:.*]] = cir.alloca !rec_C, !cir.ptr<!rec_C>, ["c"]
// CHECK: %[[T:.*]] = cir.alloca !rec_N, !cir.ptr<!rec_N>, ["t", init]
// CHECK: %[[Z:.*]] = cir.alloca !rec_N, !cir.ptr<!rec_N>, ["z", init]
// CHECK: cir.try_call @_Z4makev() ^{{bb[0-9]+}}, ^[[TPAD:bb[0-9]+]]

// The landing pad of the call that builds `t` destroys only `c`.
// CHECK: ^[[TPAD]]:
// CHECK-NEXT: cir.eh.inflight_exception cleanup
// CHECK-NEXT: cir.br ^[[CCHAIN:bb[0-9]+]](
// CHECK: ^[[CCHAIN]](
// CHECK-NEXT: cir.call @_ZN1CD1Ev(%[[C]])
// CHECK-NEXT: cir.resume.flat

// Only the shared block that destroys `t` continues to `c`'s block: no
// other cleanup skips `~t` on its way there.
// CHECK: ^[[TCHAIN:bb[0-9]+]](
// CHECK-NEXT: cir.call @_ZN1ND1Ev(%[[T]])
// CHECK-NEXT: cir.br ^[[CCHAIN]](
// CHECK-NOT: cir.br ^[[CCHAIN]](

// The cleanup of `use(z)` destroys `z`, then continues to `t`'s block.
// CHECK: cir.call @_ZN1ND1Ev(%[[Z]])
// CHECK-NEXT: cir.br ^[[TCHAIN]](
// CHECK: }
