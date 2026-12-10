// cir-lower-objsize asks whether a loop body runs to its end by looking two
// calls deep into the definitions it calls, and remembers each answer.
//
// The answer for `outer` is computed while the answer for `inner` is added,
// so no reference into the memo may be held across that look-up. With
// assertions, holding one aborts; without them, it writes freed memory once
// the memo grows.
//
// The answer for a callee depends on the depth it is asked at: `G` asked
// directly from a loop body completes (its callee `H` is looked into), but
// asked one call deeper, from `F`, it does not. So the memo is keyed by the
// depth too, and the answer for the loop in `L` does not depend on whether
// `D`, which asks about `G` one call deeper, comes first.

// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -Oz -fclangir \
// RUN:   -emit-cir %s -o %t.cir
// RUN: cir-opt %t.cir -cir-lower-objsize=remarks=true -o /dev/null 2>&1 \
// RUN:   | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android28 -Oz -fclangir \
// RUN:   -emit-cir -DWITH_D %s -o %t.d.cir
// RUN: cir-opt %t.d.cir -cir-lower-objsize=remarks=true -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefixes=CHECK,WITHD

void ext(void);
void use(unsigned long);
void inner(void) { ext(); }
void outer(void) { inner(); }

// CHECK: remark: objsize max: unknown (induction index)
void loop(void) {
  char buf[16];
  for (int i = 0; i < 4; i++) {
    outer();
    use(__builtin_object_size(&buf[i], 0));
  }
}

void H(void) { ext(); }
void G(void) { H(); }
void F(void) { G(); }

#ifdef WITH_D
// WITHD: remark: objsize max: left (loop body that may not complete)
void D(void) {
  char buf[16];
  for (int i = 0; i < 4; i++) {
    F();
    use(__builtin_object_size(&buf[i], 0));
  }
}
#endif

// CHECK: remark: objsize max: unknown (induction index)
void L(void) {
  char buf[16];
  for (int i = 0; i < 4; i++) {
    G();
    use(__builtin_object_size(&buf[i], 0));
  }
}
