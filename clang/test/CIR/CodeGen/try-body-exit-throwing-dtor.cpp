// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

// An exit from a try body that destroys an object declared outside the try
// runs that destructor after the try, as classic CodeGen's branch-through
// cleanups do. Inside the try body, a destructor that throws would unwind
// into the try's own handlers, which would catch the exception and destroy
// the object again. The exit runs the cleanups inside the try, branches to a
// label after the try, and the rest of the exit follows the label. An exit
// whose cleanups outside the try cannot throw stays where it is.

struct NX { ~NX() noexcept(false); };
struct T { ~T(); };
void may();

int ret(int k) {
  NX o;
  try {
    T t;
    if (k == 0)
      return 1;
    may();
  } catch (int) {
  }
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z3reti(
// CHECK:         %[[O:.*]] = cir.alloca !rec_NX, {{.*}}["o"]
// CHECK:         cir.try
// CHECK:           cir.call @_ZN1TD1Ev(
// CHECK-NEXT:      cir.goto "[[RET:_Z3reti.__named_try_exit.[0-9]+]]"
// CHECK:         } catch [type
// CHECK:         cir.label "[[RET]]"
// CHECK-NEXT:    cir.call @_ZN2NXD1Ev(%[[O]])
// CHECK:         cir.return

void brk(int k) {
  for (int i = 0; i < 2; ++i) {
    NX o;
    try {
      if (k == i)
        break;
      may();
    } catch (int) {
    }
  }
}

// CHECK-LABEL: cir.func {{.*}}@_Z3brki(
// CHECK:         cir.try
// CHECK:           cir.goto "[[BRK:_Z3brki.__named_try_exit.[0-9]+]]"
// CHECK:         } catch [type
// CHECK:         cir.label "[[BRK]]"
// CHECK-NEXT:    cir.call @_ZN2NXD1Ev(
// CHECK-NEXT:    cir.break

int nothrow_outside(int k) {
  T o;
  try {
    if (k == 0)
      return 1;
    may();
  } catch (int) {
  }
  return 0;
}

// CHECK-LABEL: cir.func {{.*}}@_Z15nothrow_outsidei(
// CHECK-NOT:     cir.goto
// CHECK:         cir.try
// CHECK:           cir.call @_ZN1TD1Ev(
// CHECK:           cir.return
// CHECK:         } catch [type
// CHECK-NOT:     cir.label
