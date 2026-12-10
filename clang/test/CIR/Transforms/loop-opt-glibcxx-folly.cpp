// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -clangir-loop-opt=bounds,parallel \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF --allow-empty
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -clangir-loop-opt=bounds,parallel \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF --allow-empty
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -clangir-loop-opt=bounds,parallel \
// RUN:   -mllvm -clangir-loop-opt-remarks -Rpass=cir-loop-opt -Rpass-missed=cir-loop-opt %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck --input-file=%t.cir %s --check-prefix=CIR
//
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-std-model-libstdcxx -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++,folly \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats \
// RUN:   %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=PUSHLOOP

// Verifies LoopContainerAdapter support for audited GNU libstdc++
// (`std::vector`, `std::__cxx11::basic_string`, `__gnu_cxx::__normal_iterator`)
// and audited `folly::fbvector`, while excluding `folly::small_vector`,
// `folly::basic_fbstring`, custom allocators, and unaudited/disabled models.

using size_t = decltype(sizeof(0));

namespace __gnu_cxx {
template <class Iter, class Container> class __normal_iterator {
protected:
  Iter _M_current;

public:
  using iterator_type = Iter;
  __normal_iterator() noexcept : _M_current(nullptr) {}
  explicit __normal_iterator(const Iter &i) noexcept : _M_current(i) {}
  decltype(*Iter{}) operator*() const noexcept { return *_M_current; }
  __normal_iterator &operator++() noexcept {
    ++_M_current;
    return *this;
  }
  const Iter &base() const noexcept { return _M_current; }
};
template <class I, class C>
bool operator==(const __normal_iterator<I, C> &a,
                const __normal_iterator<I, C> &b) noexcept {
  return a.base() == b.base();
}
} // namespace __gnu_cxx

namespace std {
template <class T> struct allocator {
  using value_type = T;
};
template <class C> struct char_traits {};

template <class T, class Alloc> struct _Vector_base {
  struct _Vector_impl_data {
    T *_M_start = nullptr;
    T *_M_finish = nullptr;
    T *_M_end_of_storage = nullptr;
  };
  struct _Vector_impl : Alloc, _Vector_impl_data {};
  _Vector_impl _M_impl;
};

template <class T, class Alloc = allocator<T>>
class vector : protected _Vector_base<T, Alloc> {
public:
  using iterator = __gnu_cxx::__normal_iterator<T *, vector>;
  using const_iterator = __gnu_cxx::__normal_iterator<const T *, vector>;
  vector() noexcept = default;
  ~vector() noexcept;
  size_t size() const noexcept;
  void clear() noexcept;
  void reserve(size_t n);
  void _M_realloc_insert(iterator pos, const T &v);
  void push_back(const T &v) {
    if (this->_M_impl._M_finish != this->_M_impl._M_end_of_storage) {
      *this->_M_impl._M_finish = v;
      ++this->_M_impl._M_finish;
    } else {
      _M_realloc_insert(end(), v);
    }
  }
  T &operator[](size_t i) noexcept;
  const T &operator[](size_t i) const noexcept;
  iterator begin() noexcept;
  iterator end() noexcept;
  const_iterator begin() const noexcept;
  const_iterator end() const noexcept;
};

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider : Alloc {
    C *_M_p;
  } _M_dataplus;
  size_t _M_string_length;
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };

public:
  basic_string() noexcept;
  ~basic_string() noexcept;
  size_t size() const noexcept;
  void reserve();
  void reserve(size_t n);
  const C &operator[](size_t i) const noexcept;
};
} // namespace __cxx11
using string = __cxx11::basic_string<char>;
} // namespace std

namespace folly {
template <class T, class Alloc = std::allocator<T>> class fbvector {
  struct Impl : public Alloc {
    T *b_ = nullptr;
    T *e_ = nullptr;
    T *z_ = nullptr;
  };
  Impl impl_;

public:
  fbvector() noexcept = default;
  ~fbvector() noexcept;
  size_t size() const noexcept;
  void clear() noexcept;
  void reserve(size_t n);
  void emplace_back_aux(const T &v);
  void push_back(const T &v) {
    if (impl_.e_ != impl_.z_) {
      *impl_.e_ = v;
      ++impl_.e_;
    } else {
      emplace_back_aux(v);
    }
  }
  T &operator[](size_t i) noexcept;
  const T &operator[](size_t i) const noexcept;
  T *begin() noexcept;
  T *end() noexcept;
  const T *begin() const noexcept;
  const T *end() const noexcept;
  T *data() noexcept;
  const T *data() const noexcept;
};

template <class T, size_t MaxInline = 1, class Policy = void>
class small_vector {
  T *data_ = nullptr;
  size_t size_ = 0;

public:
  size_t size() const noexcept;
  const T &operator[](size_t i) const noexcept;
};

template <class C, class Traits = std::char_traits<C>,
          class Alloc = std::allocator<C>, class Storage = void>
class basic_fbstring {
  C *p_ = nullptr;
  size_t sz_ = 0;
  size_t cap_ = 0;

public:
  size_t size() const noexcept;
  const C &operator[](size_t i) const noexcept;
};
} // namespace folly

template <class T> struct CustomAlloc {
  using value_type = T;
};

// 1. GNU libstdc++ vector: hoist size() + replace v[i] via 4-hop beginPath.
int glibcxx_vec_bounds(const std::vector<int> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

// 2. GNU libstdc++ vector range-for via __gnu_cxx::__normal_iterator: parallel.
void glibcxx_vec_range_parallel(std::vector<int> &out, int k) {
  for (int &x : out)
    x += k;
}

// 3. GNU libstdc++ basic_string: hoist size() + parallel.
size_t glibcxx_str_bounds(const std::string &s) {
  size_t cnt = 0;
  for (size_t i = 0; i < s.size(); ++i)
    if (s[i] == 'a')
      ++cnt;
  return cnt;
}

// 4. folly::fbvector: hoist size() + replace v[i] via 2-hop beginPath.
int folly_fbvec_bounds(const folly::fbvector<int> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

// 5. folly::fbvector raw-pointer begin/end loop: parallel.
void folly_fbvec_range_parallel(folly::fbvector<int> &out, int k) {
  for (int *p = out.begin(), *e = out.end(); p != e; ++p)
    *p += k;
}

// 6. push-loop on GNU libstdc++ std::vector and folly::fbvector.
void glibcxx_vec_push_loop(std::vector<int> &v, size_t n) {
  v.clear();
  v.reserve(n);
  for (size_t i = 0; i < n; ++i)
    v.push_back(static_cast<int>(i));
}

void folly_fbvec_push_loop(folly::fbvector<int> &v, size_t n) {
  v.clear();
  v.reserve(n);
  for (size_t i = 0; i < n; ++i)
    v.push_back(static_cast<int>(i));
}

// 7. small_vector hoists size() without raw-pointer operator[] rewrite;
// basic_fbstring and custom-allocator vector remain excluded.
int small_vector_no_raw_index(const folly::small_vector<int, 4> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

size_t neg_fbstring(const folly::basic_fbstring<char> &s) {
  size_t cnt = 0;
  for (size_t i = 0; i < s.size(); ++i)
    if (s[i] == 'a')
      ++cnt;
  return cnt;
}

int neg_custom_alloc(const std::vector<int, CustomAlloc<int>> &v) {
  int sum = 0;
  for (size_t i = 0; i < v.size(); ++i)
    sum += v[i];
  return sum;
}

// 8. Negative aliasing controls for folly::fbvector (folly::attach may point
// to globals or share a backing array across two fbvectors).
static int g_fbvec_buf[64];
struct TwoFbVecs {
  folly::fbvector<int> a;
  folly::fbvector<int> b;
};
void neg_fbvec_global_alias(folly::fbvector<int> &v, size_t n) {
  int *p = v.data();
  for (size_t i = 1; i < n; ++i)
    g_fbvec_buf[i] = p[i - 1] + 1;
}
void neg_fbvec_two_members_alias(TwoFbVecs &tv, size_t n) {
  int *pa = tv.a.data();
  int *pb = tv.b.data();
  for (size_t i = 1; i < n; ++i)
    pa[i] = pb[i - 1] + 1;
}

// When models are disabled or unaudited, no container-dependent rewrite fires.
// OFF-NOT: replaced 1 checked operator[]
// OFF-NOT: iterations touch disjoint memory: marked parallel

// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: replaced 1 checked operator[] call(s) by element addresses
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK: remark: moved the loop bound out of the condition
// REMARK: remark: replaced 1 checked operator[] call(s) by element addresses
// REMARK: remark: iterations touch disjoint memory: marked parallel
// REMARK: remark: iterations touch disjoint memory: marked parallel

// CIR-LABEL: cir.func dso_local @_Z18glibcxx_vec_bounds
// CIR: cir.get_member
// CIR: cir.get_member
// CIR: cir.get_member
// CIR: cir.get_member
// CIR: cir.for : cond {
// CIR: cir.ptr_stride
// CIR-NOT: _ZNKSt6vectorIiSaIiEEixEm
// CIR: cir.return

// CIR-LABEL: cir.func dso_local @_Z18folly_fbvec_bounds
// CIR: cir.get_member
// CIR: cir.get_member
// CIR: cir.for : cond {
// CIR: cir.ptr_stride
// CIR-NOT: _ZNK5folly8fbvectorIiSaIiEEixEm
// CIR: cir.return

// CIR-LABEL: cir.func dso_local @_Z25small_vector_no_raw_index
// CIR: cir.call @_ZNK5folly12small_vectorIiLm4EvE4sizeEv
// CIR: cir.for : cond {
// CIR: cir.call @_ZNK5folly12small_vectorIiLm4EvEixEm
// CIR: cir.return

// CIR-LABEL: cir.func dso_local @_Z12neg_fbstring
// CIR: cir.for : cond {
// CIR: cir.call @_ZNK5folly14basic_fbstringIcSt11char_traitsIcESaIcEvE4sizeEv
// CIR: cir.return

// CIR-LABEL: cir.func dso_local @_Z16neg_custom_alloc
// CIR: cir.for : cond {
// CIR: cir.call @_ZNKSt6vectorIi11CustomAllocIiEE4sizeEv
// CIR: cir.call @_ZNKSt6vectorIi11CustomAllocIiEEixEm
// CIR: cir.return

// PUSHLOOP: xform.push_no_grow_loop":2
