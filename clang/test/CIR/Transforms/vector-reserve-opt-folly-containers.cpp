// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t.cir 2>&1 | FileCheck --check-prefix=REMARK %s
// RUN: FileCheck --check-prefix=CALLS %s < %t.cir
// RUN: FileCheck --check-prefix=CLONE %s < %t.cir
//
// VectorReserveOpt container widening beyond std::vector.
//
// Covers the three container families this pass now classifies:
//   * folly::fbvector      — growth in the ELSE branch, same shape as
//                            std::vector. Keep the then branch.
//   * folly::small_vector  — growth in the THEN branch WITH a non-empty else
//                            that CONSTRUCTS THE ELEMENT. Keep the else
//                            branch. Erasing the whole `if` here (which is
//                            what llvm::SmallVector's shape wants) would drop
//                            the construction and leave an uninitialized
//                            element counted as live.
//   * folly::F14FastMap    — hash container. Counted and rejected, never
//                            transformed: reserve() prevents a rehash, not a
//                            regrow, so there is no capacity branch to elide.

typedef __typeof__(sizeof(int)) size_t;

namespace folly {

//===----------------------------------------------------------------------===//
// fbvector: if (e_ != z_) { fast } else { emplace_back_aux(...) }
//===----------------------------------------------------------------------===//
template <typename T>
class fbvector {
  T *b_;
  T *e_;
  T *z_;

public:
  fbvector() : b_(nullptr), e_(nullptr), z_(nullptr) {}
  ~fbvector();

  unsigned size() const { return (unsigned)(e_ - b_); }
  void reserve(unsigned n);
  void emplace_back_aux(const T &value);

  void push_back(const T &value) {
    if (e_ != z_) {
      *e_ = value;
      ++e_;
    } else {
      emplace_back_aux(value);
    }
  }
};

//===----------------------------------------------------------------------===//
// small_vector: if (capacity_ == size_) { makeSize(...) }
//               else { heap_[size_] = v; }   <-- must survive the clone
//===----------------------------------------------------------------------===//
template <typename T, unsigned N = 8>
class small_vector {
  T *heap_;
  unsigned size_;
  unsigned capacity_;

public:
  small_vector() : heap_(nullptr), size_(0), capacity_(0) {}
  ~small_vector();

  unsigned size() const { return size_; }
  void makeSize(unsigned n);
  void reserve(unsigned n) { makeSize(n); }

  void emplace_back(const T &value) {
    if (capacity_ == size_) {
      makeSize(size_ + 1);
    } else {
      heap_[size_] = value;
    }
    ++size_;
  }

  void push_back(const T &value) { emplace_back(value); }
};

//===----------------------------------------------------------------------===//
// F14FastMap: a hash container — reserve() prevents a rehash, not a regrow.
//===----------------------------------------------------------------------===//
template <typename K, typename V>
class F14FastMap {
  void *storage_;
  unsigned size_;

public:
  F14FastMap() : storage_(nullptr), size_(0) {}
  ~F14FastMap();

  void reserve(unsigned n);
  void insert(const K &k, const V &v);
};

} // namespace folly

//===----------------------------------------------------------------------===//
// Test 1: fbvector, constant reserve + sequential push_backs.
// The else-growth shape matches std::vector's, so both pushes are eliminated
// and rewritten onto a no-capacity-check clone.
//===----------------------------------------------------------------------===//
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
void test_fbvector_sequential() {
  folly::fbvector<int> v;
  v.reserve(2);
  v.push_back(1);
  v.push_back(2);
}

//===----------------------------------------------------------------------===//
// Test 2: fbvector, push count exceeds the reserved count -> conservative bail.
//===----------------------------------------------------------------------===//
// REMARK: remark: push count exceeds reserve [fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void test_fbvector_exceeds() {
  folly::fbvector<int> v;
  v.reserve(1);
  v.push_back(1);
  v.push_back(2);
}

//===----------------------------------------------------------------------===//
// Test 3: small_vector. THE correctness case — see the CLONE checks below.
//===----------------------------------------------------------------------===//
// REMARK: remark: eliminated capacity check [-Rpass=cir-vector-reserve-opt]
void test_small_vector_sequential() {
  folly::small_vector<int, 8> v;
  v.reserve(2);
  v.push_back(1);
  v.push_back(2);
}

//===----------------------------------------------------------------------===//
// Test 4: F14FastMap — reserve() + insert() in a loop. Recognized so the
// population is measurable, rejected because this pass cannot act on it.
//===----------------------------------------------------------------------===//
// REMARK: remark: hash container (F14): reserve() prevents a rehash, not a regrow{{.*}}[fundamental] [-Rpass-missed=cir-vector-reserve-opt]
void test_f14_rejected(int n) {
  folly::F14FastMap<int, int> m;
  m.reserve(n);
  for (int i = 0; i < n; ++i) {
    m.insert(i, i);
  }
}

//===----------------------------------------------------------------------===//
// Test 5: std::vector<bool> is not a candidate at all.
//
// The bit-packed specialization has no ordinary capacity branch guarding a
// growth call. It must be rejected at RECOGNITION time, not by failing at
// clone time — failing late stamps `cir.vector_capacity_guaranteed` on a call
// we cannot reason about, and books the site as VrContainerShapeUnsupported,
// which is classified *addressable* and therefore overstates the addressable
// pool. Found in an app: 3 such sites in a `collectArray<bool>`.
//
// Mirrors libc++'s specialization closely enough to be a distinct RecordDecl
// with a word-based push_back.
//===----------------------------------------------------------------------===//
namespace std {
template <typename T> class vector;

template <> class vector<bool> {
  unsigned long *words_;
  unsigned size_;
  unsigned cap_;

public:
  vector() : words_(nullptr), size_(0), cap_(0) {}
  ~vector();
  unsigned size() const { return size_; }
  void reserve(unsigned n);
  void push_back(bool v) {
    // No growth-callee branch: the specialization sets a bit in a word.
    words_[size_ / 64] |= (unsigned long)v << (size_ % 64);
    ++size_;
  }
};
} // namespace std

void test_vector_bool_not_a_candidate() {
  std::vector<bool> v;
  v.reserve(2);
  v.push_back(true);
  v.push_back(false);
}

// Never annotated, never cloned, and never counted as a shortfall.
// CALLS-NOT: vectorIbE{{.*}}.nocapcheck
// CALLS-NOT: push_backEb({{.*}}) {cir.vector_capacity_guaranteed}
// REMARK-NOT: push_back body has no capacity-check if to rewrite

//===----------------------------------------------------------------------===//
// Call-site rewrites. Order-independent (-DAG) because the emitted module
// orders template instantiations independently of this file.
//===----------------------------------------------------------------------===//

// Both folly sequence containers get their pushes redirected onto the
// no-capacity-check clone and annotated.
// CALLS-DAG: cir.call @_ZN5folly8fbvectorIiE9push_backERKi.nocapcheck({{.*}}) {cir.vector_capacity_guaranteed}
// CALLS-DAG: cir.call @_ZN5folly12small_vectorIiLj8EE9push_backERKi.nocapcheck({{.*}}) {cir.vector_capacity_guaranteed}

// A hash container must never be cloned or redirected.
// CALLS-NOT: F14FastMap{{.*}}.nocapcheck

//===----------------------------------------------------------------------===//
// The correctness case, checked inside the generated clone body.
//
// The clone of small_vector::emplace_back must have dropped the makeSize()
// growth call but KEPT the else branch that stores the element. If the whole
// `if` had been erased (llvm::SmallVector's strategy) the ptr_stride + store
// would be gone while ++size_ still ran, yielding an uninitialized element
// reported as live.
//
// Bounded by the trailing `cir.return`, so the CHECK-NOT cannot run past the
// end of the clone into reserve(), which legitimately calls makeSize.
//===----------------------------------------------------------------------===//
// CLONE-LABEL: @_ZN5folly12small_vectorIiLj8EE12emplace_backERKi.nocapcheck
// CLONE-NOT:     makeSize
// CLONE:         cir.ptr_stride
// CLONE-NOT:     makeSize
// CLONE:         cir.store
// CLONE-NOT:     makeSize
// CLONE:         cir.return
