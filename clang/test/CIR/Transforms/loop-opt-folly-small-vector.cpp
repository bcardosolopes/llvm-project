// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -clangir-loop-opt=bounds,parallel,fuse,licm \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt %s -o /dev/null 2>&1 | FileCheck %s

// Verifies folly::small_vector loop-adapter classification and inline-or-heap
// aliasing soundness:
// Positive:
// 1. Bound hoisting on sv.size() and parallelization across two distinct local
//    small_vectors.
// 2. Global small_vector vs distinct global stays parallel.
// 3. Two distinct small_vector fields of one struct stay parallel.
// Negative:
// 4. Nested small_vector<small_vector<int, 4>, 4>: inner inline buffer lives
//    at a non-zero offset inside outer buffer -> must NOT mark parallel.
// 5. std::vector<folly::small_vector<int, 4>>: inner inline buffer lives
//    inside outer vector buffer -> must NOT mark parallel.
// 6. Two small_vector& parameters: excluded from sameOrDisjointBuffers and
//    may alias -> must NOT mark parallel.
// 7. Global small_vector vs same-base byte offset +8 -> must NOT hoist or
//    mark parallel.
// 8. small_vector vs folly::fbvector (AliasedVector) -> must NOT mark parallel.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class T, class A> struct _Vector_base {
  struct _Vector_impl {
    T *_M_start;
    T *_M_finish;
    T *_M_end_of_storage;
  } _M_impl;
};
template <class T, class A = allocator<T>>
class vector : protected _Vector_base<T, A> {
public:
  vector(size_t n) noexcept;
  ~vector();
  T *data() noexcept;
  T &operator[](size_t i) noexcept;
  size_t size() const noexcept;
};
} // namespace std

namespace folly {
template <class T, size_t MaxInline = 1> class small_vector {
  size_t size_;
  T inline_buf_[MaxInline];
public:
  small_vector(size_t n) noexcept;
  ~small_vector();
  T *data() noexcept;
  const T *data() const noexcept;
  T &operator[](size_t i) noexcept;
  const T &operator[](size_t i) const noexcept;
  size_t size() const noexcept;
};

template <class T, class A = std::allocator<T>> class fbvector {
  struct Impl {
    T *b_;
    T *e_;
    T *z_;
  } impl_;
public:
  fbvector() noexcept;
  ~fbvector();
  T *data() noexcept;
  size_t size() const noexcept;
};
template <class T, class A>
void attach(fbvector<T, A> &, T *, size_t, size_t) noexcept;
template <class T, class A> T *relinquish(fbvector<T, A> &) noexcept;
} // namespace folly

// 1. Positive: two distinct local small_vectors -> hoist size() & parallel.
int pos_two_local_small_vectors() {
  folly::small_vector<int, 8> a(8);
  folly::small_vector<int, 8> b(8);
  int *ap = a.data();
  int *bp = b.data();
  for (size_t i = 0; i < a.size(); ++i)
    bp[i] = ap[i] + 1;
  return bp[7];
}

// 2. Positive: global small_vector vs distinct global -> parallel.
extern folly::small_vector<int, 8> g_sv;
extern int g_other[16];
int pos_global_sv_distinct_global() {
  int *p = g_sv.data();
  for (size_t i = 0; i < 8; ++i)
    p[i] = g_other[0] + int(i);
  return p[7];
}

// 3. Positive: two distinct small_vector fields of a struct -> parallel.
struct Pair {
  folly::small_vector<int, 8> a;
  folly::small_vector<int, 8> b;
};
int pos_struct_two_sv_fields(Pair &pair) {
  int *ap = pair.a.data();
  int *bp = pair.b.data();
  for (size_t i = 0; i < 8; ++i)
    bp[i] = ap[i] + 1;
  return bp[7];
}

// 4. Negative: nested small_vector<small_vector<int, 4>, 4> inline overlap.
int neg_nested_sv_in_sv(folly::small_vector<folly::small_vector<int, 4>, 4> &v) {
  char *op = reinterpret_cast<char *>(v.data());
  char *ip = reinterpret_cast<char *>(v[0].data());
  for (size_t i = 1; i < 16; ++i)
    ip[i] = char(op[i] + 1);
  return ip[15];
}

// 5. Negative: small_vector nested inside std::vector inline overlap.
int neg_sv_in_std_vector(std::vector<folly::small_vector<int, 4>> &v) {
  char *op = reinterpret_cast<char *>(v.data());
  char *ip = reinterpret_cast<char *>(v[0].data());
  for (size_t i = 1; i < 16; ++i)
    ip[i] = char(op[i] + 1);
  return ip[15];
}

// 6. Negative: two small_vector& parameters may alias.
int neg_two_param_sv(folly::small_vector<int, 8> &a,
                     folly::small_vector<int, 8> &b) {
  int *ap = a.data();
  int *bp = b.data();
  for (size_t i = 0; i < 8; ++i)
    bp[i] = ap[i] + 1;
  return bp[7];
}

// 7. Negative: global small_vector vs same-base byte offset +8.
int neg_global_sv_same_base_offset() {
  char *raw = reinterpret_cast<char *>(&g_sv);
  char *p = reinterpret_cast<char *>(g_sv.data());
  for (size_t i = 0; i < 8; ++i)
    p[i] = char(raw[8] + char(i));
  return p[7];
}

// 8. Negative: small_vector vs folly::fbvector (AliasedVector).
int neg_sv_vs_fbvec() {
  folly::small_vector<int, 8> sv(8);
  folly::fbvector<int> fb;
  folly::attach(fb, sv.data() + 1, 7, 7);
  int *sp = sv.data();
  int *fp = fb.data();
  for (size_t i = 0; i < 7; ++i)
    fp[i] = sp[i] + 1;
  int r = sp[7];
  folly::relinquish(fb);
  return r;
}

// 9. Negative: small_vector ctor constructs non-trivial elements inline inside
// the local object and can escape &sv, so isContainerLifetimeCall must not
// treat small_vector ctors/dtors as non-escaping.
struct EscapingElem {
  int v;
  EscapingElem();
};
extern EscapingElem *g_elem_base;
int neg_escaping_elem_ctor() {
  folly::small_vector<EscapingElem, 8> sv(8);
  EscapingElem *ep = g_elem_base;
  int *raw = reinterpret_cast<int *>(&sv);
  for (size_t i = 1; i < 8; ++i)
    ep[i].v = raw[i - 1] + 1;
  return ep[7].v;
}

// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: iterations touch disjoint memory: marked parallel [-Rpass=cir-loop-opt]
// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: iterations touch disjoint memory: marked parallel [-Rpass=cir-loop-opt]
// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: iterations touch disjoint memory: marked parallel [-Rpass=cir-loop-opt]
// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: moved the loop bound out of the condition [-Rpass=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK-NOT: [-Rpass=cir-loop-opt]
