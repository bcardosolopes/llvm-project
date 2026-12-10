// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,interchange \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -std=c++20 -Oz -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,interchange,array-bounds \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt -Rpass-analysis=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=AB
//
// The interchange transform swaps the two loops of a perfect nest when the
// inner loop strides further through memory than the outer one and no
// dependence changes order. Both loops are raised into scf.for, rebuilt in
// the other order, and lowered back. A trip count may be symbolic: the
// dependence test then allows any distance in that loop, unless
// `array-bounds` bounds it by the extent of an array the loop subscripts.

// Column order over a row-major array: after the swap the inner loop walks
// one row.
// REMARK: remark: interchanged a loop nest so the inner loop strides less
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}scale_columnsRA32_A32_ff
// CHECK:      %[[I:.*]] = cir.alloca !s32i, !cir.ptr<!s32i>, ["i"]
// CHECK:      cir.for : cond {
// CHECK:        %[[J:.*]] = cir.alloca !s32i, !cir.ptr<!s32i>, ["j"]
// CHECK:        cir.for : cond {
// CHECK:          cir.load %[[J]]
// CHECK:      cir.return
void scale_columns(float (&m)[32][32], float k) {
  for (int j = 0; j < 32; ++j)
    for (int i = 0; i < 32; ++i)
      m[i][j] *= k;
}

// A dependence from row i - 1, column j + 1: interchange would reverse it.
// REMARK: remark: not interchanged: a dependence that interchange would reverse
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}skewRA16_A16_i
void skew(int (&m)[16][16]) {
  for (int j = 0; j < 15; ++j)
    for (int i = 1; i < 16; ++i)
      m[i][j] = m[i - 1][j + 1];
}

// A dependence down a column keeps its order in either nest.
// REMARK: remark: interchanged a loop nest so the inner loop strides less
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}downRA16_A16_i
void down(int (&m)[16][16]) {
  for (int j = 0; j < 16; ++j)
    for (int i = 1; i < 16; ++i)
      m[i][j] = m[i - 1][j] * 2;
}

// Row order already: nothing to gain.
// REMARK: remark: not interchanged: the inner loop already has the shorter strides
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}rowsRA8_A8_i
void rows(int (&m)[8][8]) {
  for (int i = 0; i < 8; ++i)
    for (int j = 0; j < 8; ++j)
      m[i][j] = i + j;
}

// Two arrays that may be one: the order of their accesses must stay.
// REMARK: remark: not interchanged: two bases that may overlap
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}col_sum
void col_sum(const float (&m)[64][64], float (&out)[64]) {
  for (int j = 0; j < 64; ++j)
    for (int i = 0; i < 64; ++i)
      out[j] += m[i][j];
}

// A local declared between the loops is not a perfect nest.
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}not_perfect
void use(int);
void not_perfect(int (&m)[8][8]) {
  for (int j = 0; j < 8; ++j) {
    int t = j * 2;
    for (int i = 0; i < 8; ++i)
      m[i][j] = t;
  }
}

// A column loop of 16 over a symbolic number of rows. The column loop's
// trip count bounds its distances, so column j + 16 never meets column j:
// no dependence reverses. The row bound moves out of the nest.
// REMARK: remark: interchanged a loop nest so the inner loop strides less
// CHECK-LABEL: cir.func {{.*}} @_Z{{[0-9]+}}cols_then_rows
// CHECK:      %[[ROWS:.*]] = cir.load {{.*}} : !cir.ptr<!s32i>, !s32i
// CHECK:      cir.for : cond {
// CHECK:        cir.cmp(lt, %{{.*}}, %[[ROWS]])
// CHECK:      } body {
// CHECK:        cir.for : cond {
// CHECK:          cir.cmp(lt, %{{.*}}, %{{.*}})
void cols_then_rows(float (*m)[16], int rows, float k) {
  for (int j = 0; j < 16; ++j)
    for (int i = 0; i < rows; ++i)
      m[i][j] *= k;
}

// A symbolic column count: column j + 16 of row i would be column j of row
// i + 1, and the swap would reverse that dependence. C++ keeps a subscript
// inside its array's extent, which `array-bounds` uses to bound j.
// REMARK: remark: not interchanged: a dependence that interchange may reverse (a trip count is not bounded)
// AB: remark: interchanged a loop nest so the inner loop strides less
void cols_symbolic(float (&m)[16][16], int cols, float k) {
  for (int j = 0; j < cols; ++j)
    for (int i = 0; i < 16; ++i)
      m[i][j] *= k;
}

// A triangular nest: the inner bound is the outer induction variable, so
// the loops keep their order.
// REMARK: remark: not interchanged: the inner bounds change with the outer loop
void triangle(float (*m)[16]) {
  for (int j = 0; j < 16; ++j)
    for (int i = 0; i < j; ++i)
      m[i][j] = 0;
}

// A bound read from a global at a symbolic offset may lie outside the
// global, and the nest may run no iteration: the read does not move before
// the nest. A constant offset inside the global does.
float grid[16][16];
int counts[4];
// REMARK: remark: not interchanged: the inner bounds change with the outer loop
// AB: remark: not interchanged: the inner bounds change with the outer loop
void global_bound_symbolic(int cols, int n, float k) {
  for (int j = 0; j < cols; ++j)
    for (int i = 0; i < *(counts + n); ++i)
      grid[i][j] *= k;
}

// AB: remark: interchanged a loop nest so the inner loop strides less
void global_bound_constant(int cols, float k) {
  for (int j = 0; j < cols; ++j)
    for (int i = 0; i < *(counts + 2); ++i)
      grid[i][j] *= k;
}

// An inner bound read from a member array of a local is computed before
// the nest, element step included.
struct Shape {
  int dims[2];
};
float img[16][16];
// REMARK: remark: interchanged a loop nest so the inner loop strides less
void member_array_bound(float k) {
  Shape s = {{16, 12}};
  for (int j = 0; j < 16; ++j)
    for (int i = 0; i < s.dims[1]; ++i)
      img[i][j] *= k;
}

// An extern_weak global may be absent, so a bound read from it stays in
// the nest even at a constant offset.
extern int weak_counts[4] __attribute__((weak));
// AB: remark: not interchanged: the inner bounds change with the outer loop
void weak_global_bound(int cols, float k) {
  for (int j = 0; j < cols; ++j)
    for (int i = 0; i < weak_counts[2]; ++i)
      grid[i][j] *= k;
}
