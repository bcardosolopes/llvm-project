// An exception that neither of two nested tries catches unwinds through the
// destructor of a local declared outside both. The inner try's landing pad
// must say `cleanup` for the personality function to enter it, as classic
// codegen's does.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 \
// RUN:   -fcxx-exceptions -fexceptions -O1 -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-ogcg.ll
// RUN: FileCheck --input-file=%t-ogcg.ll %s

struct G { int id; G(int i) : id(i) {} ~G(); };
int mt(int x);
void tr(int);

int outerOther(int p) {
  G g(40);
  try {
    try { if (mt(4)) throw 6u; } catch (long) { tr(1); }
  } catch (int) { tr(2); }
  return p;
}

int outerSame(int p) {
  G g(41);
  try {
    try { mt(p); } catch (long) { tr(1); }
  } catch (long) { tr(2); }
  return p;
}

int threeDeep(int p) {
  G g(42);
  try {
    try {
      try { mt(p); } catch (long) { tr(1); }
    } catch (int) { tr(2); }
  } catch (short) { tr(3); }
  return p;
}

int outerAll(int p) {
  G g(43);
  try {
    try { mt(p); } catch (long) { tr(1); }
  } catch (...) { tr(2); }
  return p;
}

int noCleanup(int p) {
  try {
    try { mt(p); } catch (long) { tr(1); }
  } catch (int) { tr(2); }
  return p;
}

// CHECK-LABEL: define {{.*}}@_Z10outerOtheri(
// CHECK: landingpad { ptr, i32 }
// CHECK-NEXT: cleanup
// CHECK-NEXT: catch ptr @_ZTIl
// CHECK-NEXT: catch ptr @_ZTIi
// CHECK: call void @_ZN1GD1Ev(
// CHECK: resume

// CHECK-LABEL: define {{.*}}@_Z9outerSamei(
// CHECK: landingpad { ptr, i32 }
// CHECK-NEXT: cleanup
// CHECK-NEXT: catch ptr @_ZTIl
// CHECK: call void @_ZN1GD1Ev(
// CHECK: resume

// CHECK-LABEL: define {{.*}}@_Z9threeDeepi(
// CHECK: landingpad { ptr, i32 }
// CHECK-NEXT: cleanup
// CHECK-NEXT: catch ptr @_ZTIl
// CHECK-NEXT: catch ptr @_ZTIi
// CHECK-NEXT: catch ptr @_ZTIs
// CHECK: call void @_ZN1GD1Ev(
// CHECK: resume

// An outer catch-all catches everything, so the inner pad needs no cleanup.
// CHECK-LABEL: define {{.*}}@_Z8outerAlli(
// CHECK: landingpad { ptr, i32 }
// CHECK-NEXT: catch ptr @_ZTIl
// CHECK-NEXT: catch ptr null

// Without a local to destroy, there is no cleanup.
// CHECK-LABEL: define {{.*}}@_Z9noCleanupi(
// CHECK: landingpad { ptr, i32 }
// CHECK-NEXT: catch ptr @_ZTIl
// CHECK-NEXT: catch ptr @_ZTIi
