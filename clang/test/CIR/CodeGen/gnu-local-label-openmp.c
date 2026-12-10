// RUN: %clang_cc1 -triple aarch64-none-linux-android29 -fopenmp -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s
//
// CIR emits an OpenMP region inside its function, though the region's labels
// belong to its CapturedDecl: a label there and a function label of the same
// name still get two names.

// CHECK-LABEL: cir.func {{.*}}@local_in_region(
// CHECK-DAG:     cir.label "l"
// CHECK-DAG:     cir.label "l.1"
int local_in_region(int x) {
  int r = 0;
#pragma omp parallel
  {
    __label__ l;
    if (x)
      goto l;
    r = 1;
  l:;
  }
  if (x > 1)
    goto l;
  r += 2;
l:
  return r;
}

// CHECK-LABEL: cir.func {{.*}}@plain_in_region(
// CHECK-DAG:     cir.label "m"
// CHECK-DAG:     cir.label "m.1"
int plain_in_region(int x) {
  int r = 0;
#pragma omp parallel
  {
    if (x)
      goto m;
    r = 1;
  m:;
  }
  if (x > 1)
    goto m;
  r += 2;
m:
  return r;
}
