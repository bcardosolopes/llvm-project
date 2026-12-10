// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t.cir 2>&1 | FileCheck --check-prefix=REMARK %s
// RUN: FileCheck %s < %t.cir
//
// Test that the VectorReserveOpt pass recognizes llvm::SmallVector and
// llvm::SmallVectorImpl reserve+push_back/emplace_back patterns.

typedef __typeof__(sizeof(int)) size_t;

namespace llvm {

template <typename T>
class SmallVectorImpl {
  void *BeginX;
  unsigned Size;
  unsigned Capacity;

public:
  SmallVectorImpl() : BeginX(nullptr), Size(0), Capacity(0) {}
  ~SmallVectorImpl();

  unsigned size() const { return Size; }
  unsigned capacity() const { return Capacity; }

  void reserve(unsigned N);
  void clear();
  void push_back(const T &value);
  void push_back(T &&value);
  template <class... Args>
  void emplace_back(Args &&...args);
  void pop_back();
};

template <typename T, unsigned N = 8>
class SmallVector : public SmallVectorImpl<T> {
  char InlineStorage[N * sizeof(T)];

public:
  SmallVector() : SmallVectorImpl<T>() {}
  ~SmallVector();
};

} // namespace llvm

// Test 1: Constant reserve + sequential push_backs.
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
void test_constant_sequential() {
  llvm::SmallVector<int, 8> v;
  v.reserve(3);
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backEOi({{.*}}) {cir.vector_capacity_guaranteed}
  v.push_back(1);
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backEOi({{.*}}) {cir.vector_capacity_guaranteed}
  v.push_back(2);
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backEOi({{.*}}) {cir.vector_capacity_guaranteed}
  v.push_back(3);
}

// Test 2: Push count exceeds reserve.
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK: remark: push count exceeds reserve [fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void test_exceeds_reserve() {
  llvm::SmallVector<int, 4> v;
  v.reserve(2);
  v.push_back(1);
  v.push_back(2);
  // CHECK-NOT: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backEOi
  v.push_back(3);
}

// Test 3: Constant reserve + constant-bound for loop.
// REMARK: remark: eliminated capacity check in loop [-Rpass=cir-vector-reserve-opt]
void test_constant_loop() {
  llvm::SmallVector<int, 8> v;
  v.reserve(100);
  for (int i = 0; i < 100; i++)
    // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backERKi({{.*}}) {cir.vector_capacity_guaranteed}
    v.push_back(i);
}

// Test 4: Same-value reserve + same-bound for loop.
// REMARK: remark: eliminated capacity check in loop [-Rpass=cir-vector-reserve-opt]
void test_same_value_loop(int n) {
  llvm::SmallVector<int, 8> v;
  v.reserve(n);
  for (int i = 0; i < n; i++)
    // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backERKi({{.*}}) {cir.vector_capacity_guaranteed}
    v.push_back(i);
}

// Test 5: SmallVector reference parameter (should NOT optimize).
void test_ref_param(llvm::SmallVectorImpl<int> &v) {
  v.reserve(10);
  // CHECK-NOT: cir.call @{{.*}}push_back{{.*}} {cir.vector_capacity_guaranteed}
  v.push_back(1);
}

// Test 6: clear() preserves capacity.
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
void test_clear_preserves() {
  llvm::SmallVector<int, 8> v;
  v.reserve(10);
  v.clear();
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backEOi({{.*}}) {cir.vector_capacity_guaranteed}
  v.push_back(1);
}

// Test 7: emplace_back after reserve.
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
void test_emplace_back() {
  llvm::SmallVector<int, 8> v;
  v.reserve(2);
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE12emplace_backIJiEEEvDpOT_({{.*}}) {cir.vector_capacity_guaranteed}
  v.emplace_back(1);
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE12emplace_backIJiEEEvDpOT_({{.*}}) {cir.vector_capacity_guaranteed}
  v.emplace_back(2);
}

// Test 8: SmallVectorImpl directly.
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
void test_smallvectorimpl() {
  llvm::SmallVectorImpl<int> v;
  v.reserve(5);
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backEOi({{.*}}) {cir.vector_capacity_guaranteed}
  v.push_back(1);
  // CHECK: cir.call @_ZN4llvm15SmallVectorImplIiE9push_backEOi({{.*}}) {cir.vector_capacity_guaranteed}
  v.push_back(2);
}
