// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -clangir-loop-opt=parallel,fuse,licm \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt \
// RUN:   -Rpass-missed=cir-loop-opt %s -o /dev/null 2>&1 | FileCheck %s

// Verifies LoopAnalysis::mayAlias and sameOrDisjointBuffers soundness:
// 1. Symmetric ContainerBuffer pairs: Vector/BasicString vs AliasedVector
//    (folly::fbvector with attach/relinquish) must alias in both directions.
// 2. BasicString stored inside Vector<BasicString>: SSO buffer sits at a
//    non-zero offset inside the outer Vector buffer, so fuse/parallel must
//    not treat (Vector, BasicString) as same-or-disjoint.
// 3. BasicString vs same-base Local/Global at a non-zero byte offset
//    (reinterpret_cast<char *>(&g_s) + 16): must alias (no LICM or parallel).
// 4. Positive controls: two distinct local std::vectors and a std::string
//    against a DIFFERENT global still prove disjoint and mark parallel.

using size_t = __SIZE_TYPE__;

namespace std {
template <class T> struct allocator {};
template <class C> struct char_traits {};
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
inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider : Alloc {
    C *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 };
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };
public:
  basic_string(size_t n, C c);
  ~basic_string();
  C *data() noexcept;
  size_t size() const noexcept;
  void reserve();
  void reserve(size_t);
};
using string = basic_string<char>;
} // namespace __cxx11
} // namespace std

namespace folly {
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

// 1. Negative: std::vector read + folly::fbvector write.
int neg_vec_read_fbvec_write() {
  std::vector<int> v(32);
  folly::fbvector<int> fb;
  folly::attach(fb, v.data() + 1, 31, 31);
  int *vp = v.data();
  int *fbp = fb.data();
  size_t n = fb.size();
  for (size_t i = 0; i < n; ++i)
    fbp[i] = vp[i] + 1;
  int r = vp[31];
  folly::relinquish(fb);
  return r;
}

// 2. Negative: folly::fbvector read + std::vector write.
int neg_fbvec_read_vec_write() {
  std::vector<int> v(32);
  folly::fbvector<int> fb;
  folly::attach(fb, v.data(), 31, 31);
  int *vp = v.data();
  int *fbp = fb.data();
  size_t n = fb.size();
  for (size_t i = 0; i < n; ++i)
    vp[i + 1] = fbp[i] + 1;
  int r = vp[31];
  folly::relinquish(fb);
  return r;
}

// 3. Negative: std::string read + folly::fbvector<char> write.
char neg_str_read_fbvec_write() {
  std::string s(64, 'a');
  folly::fbvector<char> fb;
  folly::attach(fb, s.data() + 1, 63, 63);
  char *sp = s.data();
  char *fbp = fb.data();
  size_t n = fb.size();
  for (size_t i = 0; i < n; ++i)
    fbp[i] = char(sp[i] + 1);
  char r = sp[63];
  folly::relinquish(fb);
  return r;
}

// 4. Negative: SSO std::string inside std::vector<std::string> — sp[i] sits at
// a non-zero offset inside vp, so must NOT fuse or mark parallel.
int neg_vec_of_string_sso_dep(std::vector<std::string> &v) {
  char *vp = reinterpret_cast<char *>(v.data());
  char *sp = v[0].data();
  for (size_t i = 1; i < 15; ++i)
    sp[i] = char(vp[i] + 1);
  return sp[14];
}

// 5. Negative: global std::string vs reinterpret_cast<char *>(&g_s)[16] (SSO
// inline buffer offset) — must NOT hoist load or mark parallel.
extern std::string g_s;
extern char g_other[32];
int neg_global_sso_byte_offset() {
  char *raw = reinterpret_cast<char *>(&g_s);
  char *p = g_s.data();
  for (size_t i = 0; i < 15; ++i)
    p[i] = char(raw[16] + char(i) + 1);
  return p[14];
}

// 6. Positive control: two distinct local std::vectors stay parallel.
int pos_two_distinct_vectors() {
  std::vector<int> a(32);
  std::vector<int> b(32);
  int *ap = a.data();
  int *bp = b.data();
  size_t n = a.size();
  for (size_t i = 0; i < n; ++i)
    bp[i] = ap[i] + 1;
  return bp[31];
}

// 7. Positive control: global std::string vs a DIFFERENT global stays parallel.
int pos_global_string_distinct_global() {
  char *p = g_s.data();
  for (size_t i = 0; i < 15; ++i)
    p[i] = char(g_other[0] + char(i) + 1);
  return p[14];
}

// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: not marked parallel: a dependence between iterations [-Rpass-missed=cir-loop-opt]
// CHECK: remark: iterations touch disjoint memory: marked parallel [-Rpass=cir-loop-opt]
// CHECK: remark: iterations touch disjoint memory: marked parallel [-Rpass=cir-loop-opt]
// CHECK-NOT: [-Rpass=cir-loop-opt]
