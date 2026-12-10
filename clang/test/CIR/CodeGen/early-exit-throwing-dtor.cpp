// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

// A return, break, continue or goto destroys the objects of the scopes it
// leaves inside the cir.cleanup.scope bodies of those objects. A destructor
// that throws there must unwind to the objects not yet destroyed, as in
// classic CodeGen, and not run its own cleanup or those of the objects the
// exit already destroyed: the exit clears each object's EH flag right before
// its destructor runs, and the cleanup tests the flag.

struct NX { ~NX() noexcept(false); };
struct T { ~T(); };
struct A { ~A(); };
void may();

int ret(int k) { A a; { NX o; T t; if (k == 0) return 1; may(); } return k; }

// CHECK-LABEL: cir.func {{.*}}@_Z3reti(
// CHECK:         %[[A:.*]] = cir.alloca !rec_A, {{.*}}["a"]
// CHECK:         %[[TF:.*]] = cir.alloca !cir.bool, {{.*}}["cleanup.cond"]
// CHECK:         %[[OF:.*]] = cir.alloca !cir.bool, {{.*}}["cleanup.cond"]
// CHECK:         %[[AF:.*]] = cir.alloca !cir.bool, {{.*}}["cleanup.cond"]
// CHECK:         %[[O:.*]] = cir.alloca !rec_NX, {{.*}}["o"]
// CHECK:         %[[T:.*]] = cir.alloca !rec_T, {{.*}}["t"]
// CHECK:         cir.cleanup.scope {
// CHECK:           cir.if
// CHECK:             cir.store {{.*}}, %[[TF]]
// CHECK-NEXT:        cir.call @_ZN1TD1Ev(%[[T]])
// CHECK:             cir.store {{.*}}, %[[OF]]
// CHECK-NEXT:        cir.call exception @_ZN2NXD1Ev(%[[O]])
// CHECK:             cir.store {{.*}}, %[[AF]]
// CHECK-NEXT:        cir.call @_ZN1AD1Ev(%[[A]])
// CHECK:             cir.return
// CHECK:         } cleanup {
// CHECK:           %[[L1:.*]] = cir.load {{.*}}%[[TF]]
// CHECK-NEXT:      cir.if %[[L1]] {
// CHECK-NEXT:        cir.call @_ZN1TD1Ev(%[[T]])
// CHECK:           %[[L2:.*]] = cir.load {{.*}}%[[OF]]
// CHECK-NEXT:      cir.if %[[L2]] {
// CHECK-NEXT:        cir.call @_ZN2NXD1Ev(%[[O]]) {cir.terminate_on_throw}
// CHECK:           %[[L3:.*]] = cir.load {{.*}}%[[AF]]
// CHECK-NEXT:      cir.if %[[L3]] {
// CHECK-NEXT:        cir.call @_ZN1AD1Ev(%[[A]])

int brk(int k) {
  A a;
  for (int i = 0; i < 3; ++i) { NX o; T t; if (k == i) break; may(); }
  return k;
}

// CHECK-LABEL: cir.func {{.*}}@_Z3brki(
// CHECK:         cir.break
// CHECK:       } cleanup {
// CHECK:         cir.load {{.*}} !cir.ptr<!cir.bool>, !cir.bool
// CHECK:         cir.call @_ZN2NXD1Ev({{.*}}) {cir.terminate_on_throw}

// A destructor that cannot throw keeps the exit as it was: no flag.
int nothrow_dtor(int k) { A a; { T t; if (k == 0) return 1; may(); } return k; }

// CHECK-LABEL: cir.func {{.*}}@_Z12nothrow_dtori(
// CHECK-NOT:     "cleanup.cond"
// CHECK:         cir.return
