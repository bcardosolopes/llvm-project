// RUN: %clang_cc1 -fopenmp -x c++ -triple x86_64-unknown-linux-gnu \
// RUN:   -fclangir -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s

// The trip count of a canonical loop with an unsigned IV is computed with
// unsigned arithmetic. The MLIR OpenMP translation used to compute every
// canonical loop's trip count as signed, so a loop over an `unsigned` IV with
// more than INT_MAX iterations, such as `for (unsigned i = 0; i < n; ++i)`
// with n = 3000000000, ran none of them: the signed compare of the bounds
// saw an empty range.

void use(unsigned);

void unsignedIV(unsigned n) {
#pragma omp parallel for
  for (unsigned i = 0; i < n; ++i)
    use(i);
}

// CHECK-LABEL: define internal void @_Z10unsignedIVj..omp_par(
// CHECK-NOT:     icmp sle i32
// CHECK:         icmp ule i32 %{{.*}}, 0
// CHECK:         call void @__kmpc_for_static_init_4u(

void signedIV(int n) {
#pragma omp parallel for
  for (int i = 0; i < n; ++i)
    use(i);
}

// CHECK-LABEL: define internal void @_Z8signedIVi..omp_par(
// CHECK:         icmp sle i32
// CHECK:         call void @__kmpc_for_static_init_4(
