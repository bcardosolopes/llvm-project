// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -DTEST_LIBCXX -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats %s \
// RUN:   -o %t.libcxx.cir 2>&1 | FileCheck %s --check-prefix=LIBCXX-STATS
// RUN: FileCheck --input-file=%t.libcxx.cir %s --check-prefix=LIBCXX-CIR
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -DTEST_FOLLY -fclangir -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s \
// RUN:   -o %t.folly.cir 2>&1 | FileCheck %s --check-prefix=FOLLY-STATS
// RUN: FileCheck --input-file=%t.folly.cir %s --check-prefix=FOLLY-CIR

// Verifies that `dst.reserve(src.size()); for (int x : src) dst.push_back(x);`
// specializes `push_back` when `src` is a non-escaped tracked local (so
// replaceable ::operator new inside `dst.reserve()` cannot reach `src`), while
// keeping parameter, escaped, and mutated sources unspecialized. Also verifies
// F14 begin/cbegin/end/cend/max_size observer classification.

using size_t = __SIZE_TYPE__;

#ifdef TEST_LIBCXX
namespace std {
inline namespace __1 {
template <class T> struct allocator {};

template <class T, class Alloc = allocator<T>> class vector {
  T *__begin_;
  T *__end_;
  T *__cap_;

public:
  vector() noexcept : __begin_(nullptr), __end_(nullptr), __cap_(nullptr) {}
  explicit vector(size_t n);
  ~vector();
  size_t size() const noexcept { return __end_ - __begin_; }
  T *begin() noexcept { return __begin_; }
  T *end() noexcept { return __end_; }
  void clear() noexcept { __end_ = __begin_; }
  void reserve(size_t n);
  void __push_back_slow_path(const T &x);
  void push_back(const T &x) {
    if (__end_ == __cap_) {
      __push_back_slow_path(x);
      return;
    }
    *__end_++ = x;
  }
};
} // namespace __1
} // namespace std

extern "C" void escape_vec(std::vector<int> *);

// 1. Non-escaped local src -> local dst: specializes push_back.
// LIBCXX-CIR-LABEL: cir.func dso_local @_Z16local_vec_to_vecm
// LIBCXX-CIR: 9push_backERKi.spec.
// LIBCXX-CIR: cir.return
std::vector<int> local_vec_to_vec(size_t n) {
  std::vector<int> src(n);
  std::vector<int> dst;
  dst.reserve(src.size());
  for (int x : src)
    dst.push_back(x);
  return dst;
}

// 2. Non-escaped local src -> cleared parameter dst: specializes push_back.
// LIBCXX-CIR-LABEL: cir.func dso_local @_Z18local_vec_to_param
// LIBCXX-CIR: 9push_backERKi.spec.
// LIBCXX-CIR: cir.return
void local_vec_to_param(std::vector<int> &dst, size_t n) {
  std::vector<int> src(n);
  dst.clear();
  dst.reserve(src.size());
  for (int x : src)
    dst.push_back(x);
}

// 3. NEGATIVE: parameter src may be mutated by replaceable ::operator new in
//    dst.reserve(): MUST NOT specialize.
// LIBCXX-CIR-LABEL: cir.func dso_local @_Z13neg_param_src
// LIBCXX-CIR: 9push_backERKi(
// LIBCXX-CIR-NOT: 9push_backERKi.spec.
// LIBCXX-CIR: cir.return
std::vector<int> neg_param_src(std::vector<int> &src) {
  std::vector<int> dst;
  dst.reserve(src.size());
  for (int x : src)
    dst.push_back(x);
  return dst;
}

// 4. NEGATIVE: escaped local src: MUST NOT specialize.
// LIBCXX-CIR-LABEL: cir.func dso_local @_Z15neg_escaped_srcm
// LIBCXX-CIR: 9push_backERKi(
// LIBCXX-CIR-NOT: 9push_backERKi.spec.
// LIBCXX-CIR: cir.return
std::vector<int> neg_escaped_src(size_t n) {
  std::vector<int> src(n);
  escape_vec(&src);
  std::vector<int> dst;
  dst.reserve(src.size());
  for (int x : src)
    dst.push_back(x);
  return dst;
}

// 5. NEGATIVE: local src mutated between size() and loop: MUST NOT specialize.
// LIBCXX-CIR-LABEL: cir.func dso_local @_Z15neg_mutated_srcm
// LIBCXX-CIR: 9push_backERKi(
// LIBCXX-CIR-NOT: 9push_backERKi.spec.
// LIBCXX-CIR: cir.return
std::vector<int> neg_mutated_src(size_t n) {
  std::vector<int> src(n);
  std::vector<int> dst;
  dst.reserve(src.size());
  src.push_back(9);
  for (int x : src)
    dst.push_back(x);
  return dst;
}

// 6. NEGATIVE: local src mutated through pointer alias between size() and loop.
// LIBCXX-CIR-LABEL: cir.func dso_local @_Z19neg_alias_mut_localm
// LIBCXX-CIR: 9push_backERKi(
// LIBCXX-CIR-NOT: 9push_backERKi.spec.
// LIBCXX-CIR: cir.return
std::vector<int> neg_alias_mut_local(size_t n) {
  std::vector<int> src(n);
  std::vector<int> dst;
  dst.reserve(src.size());
  std::vector<int> *p = &src;
  p->push_back(9);
  for (int x : src)
    dst.push_back(x);
  return dst;
}

// LIBCXX-STATS: "xform.push_no_grow":2,"xform.push_no_grow_loop":2
#else
namespace std {
inline namespace __1 {
template <class T> struct allocator {};
} // namespace __1
} // namespace std

extern "C" void custom_alloc_hook();

namespace folly {
template <class T, class Alloc = std::allocator<T>> class fbvector {
  T *b_;
  T *e_;
  T *z_;

public:
  fbvector() noexcept : b_(nullptr), e_(nullptr), z_(nullptr) {}
  explicit fbvector(size_t n);
  ~fbvector();
  size_t size() const noexcept { return e_ - b_; }
  T *begin() noexcept { return b_; }
  T *end() noexcept { return e_; }
  void clear() noexcept { e_ = b_; }
  void reserve(size_t n);
  void emplace_back_aux(const T &x);
  void push_back(const T &x) {
    if (e_ == z_) {
      emplace_back_aux(x);
      return;
    }
    *e_++ = x;
  }
};

namespace f14 {
namespace detail {
template <class Policy> class F14BasicMap {
  size_t sz_ = 0;

public:
  struct Iter {
    int *p;
    bool operator!=(const Iter &o) const noexcept { return p != o.p; }
  };
  Iter begin() noexcept { return {nullptr}; }
  Iter cbegin() const noexcept { return {nullptr}; }
  Iter end() noexcept { return {nullptr}; }
  Iter cend() const noexcept { return {nullptr}; }
  size_t max_size() const noexcept {
    custom_alloc_hook();
    return 1024;
  }
  Iter find(int k);
};
} // namespace detail
} // namespace f14
} // namespace folly

// FOLLY-CIR-LABEL: cir.func dso_local @_Z16local_fbv_to_fbvm
// FOLLY-CIR: 9push_backERKi.spec.
// FOLLY-CIR: cir.return
folly::fbvector<int> local_fbv_to_fbv(size_t n) {
  folly::fbvector<int> src(n);
  folly::fbvector<int> dst;
  dst.reserve(src.size());
  for (int x : src)
    dst.push_back(x);
  return dst;
}

// NEGATIVE: F14 max_size() may invoke a custom allocator's max_size() that
// mutates dst; MUST NOT specialize dst.push_back.
// FOLLY-CIR-LABEL: cir.func dso_local @_Z26neg_f14_custom_alloc_maxsz
// FOLLY-CIR: 9push_backERKi(
// FOLLY-CIR-NOT: 9push_backERKi.spec.
// FOLLY-CIR: cir.return
void neg_f14_custom_alloc_maxsz(
    folly::fbvector<int> &dst,
    const folly::f14::detail::F14BasicMap<int> &m, size_t n) {
  dst.clear();
  dst.reserve(n);
  (void)m.max_size();
  for (size_t i = 0; i < n; ++i)
    dst.push_back(static_cast<int>(i));
}

bool f14_observers(folly::f14::detail::F14BasicMap<int> &m, int k) {
  auto it = m.find(k);
  return it != m.end() && m.begin() != m.end() && m.cbegin() != m.cend() &&
         m.max_size() > 0;
}

// FOLLY-STATS-NOT: raised.folly.f14_basic_map.mutate_other
// FOLLY-STATS: "raised.folly.f14_basic_map.begin":2
// FOLLY-STATS: "raised.folly.f14_basic_map.end":3
// FOLLY-STATS: "raised.folly.f14_basic_map.find":1
// FOLLY-STATS: "raised.folly.f14_basic_map.observe_other":2
// FOLLY-STATS: "xform.push_no_grow":1,"xform.push_no_grow_loop":1
#endif
