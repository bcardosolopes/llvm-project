// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly \
// RUN:   -mllvm -cir-std-containers-stats %s -o %t.cir 2>%t.stats
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=STATS --input-file=%t.stats
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -relaxed-aliasing -emit-cir \
// RUN:   -mllvm -cir-std-containers-stats %s -o %t.off.cir 2>%t.off.stats
// RUN: FileCheck %s --check-prefix=OFF --allow-empty --input-file=%t.off.stats

// Verifies short-representation specialization for:
// 1. Move constructors (CtorMove) of short libc++ basic_string and inline
//    folly::small_vector (including noexcept move ctors whose base/member
//    initializers emit synthetic terminate cir.try blocks before isExtern()).
// 2. Unknown-contents short basic_string operator== (EqualStrCStr /
//    EqualCStrStr), operator string_view (ToView), and compare (CompareCStr).
// 3. Negative: non-short (heap) source move ctor stays unspecialized.

using size_t = __SIZE_TYPE__;

extern "C" void heap_move_slow(void *, void *);
extern "C" int cmp_bytes(const char *, size_t, const char *);

namespace std {
inline namespace __1 {

template <class C> struct char_traits {
  static size_t length(const C *s) noexcept {
    size_t n = 0;
    while (s[n])
      ++n;
    return n;
  }
};
template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *p_;
  size_t n_;

public:
  constexpr basic_string_view(const C *p, size_t n) noexcept : p_(p), n_(n) {}
  const C *data() const noexcept { return p_; }
  size_t size() const noexcept { return n_; }
};

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct __long {
    size_t __is_long_ : 1;
    size_t __cap_ : 63;
    size_t __size_;
    C *__data_;
  };
  enum { __min_cap = 23 };
  struct __short {
    unsigned char __is_long_ : 1;
    unsigned char __size_ : 7;
    C __data_[__min_cap];
  };
  union __rep {
    __short __s;
    __long __l;
  };
  __rep __r_;

  bool __is_long() const noexcept { return __r_.__s.__is_long_; }
  const C *__get_pointer() const noexcept {
    return __is_long() ? __r_.__l.__data_ : __r_.__s.__data_;
  }

public:
  basic_string(const C *p);
  basic_string(basic_string &&other) noexcept {
    if (other.__is_long()) {
      __r_.__l = other.__r_.__l;
      other.__r_.__s.__is_long_ = 0;
      other.__r_.__s.__size_ = 0;
    } else {
      __r_.__s = other.__r_.__s;
      other.__r_.__s.__is_long_ = 0;
      other.__r_.__s.__size_ = 0;
    }
  }
  ~basic_string() noexcept {
    if (__is_long())
      heap_move_slow(this, __r_.__l.__data_);
  }
  void push_back(C c);
  size_t size() const noexcept {
    return __is_long() ? __r_.__l.__size_ : __r_.__s.__size_;
  }
  const C *data() const noexcept { return __get_pointer(); }
  operator basic_string_view<C, Traits>() const noexcept {
    return basic_string_view<C, Traits>(data(), size());
  }
  int compare(const C *rhs) const noexcept {
    return cmp_bytes(data(), size(), rhs);
  }
};

template <class C, class Traits, class Alloc>
bool operator==(const basic_string<C, Traits, Alloc> &a, const C *b) noexcept {
  return cmp_bytes(a.data(), a.size(), b) == 0;
}

template <class C, class Traits, class Alloc>
bool operator==(const C *a, const basic_string<C, Traits, Alloc> &b) noexcept {
  return cmp_bytes(b.data(), b.size(), a) == 0;
}

using string = basic_string<char>;
using string_view = basic_string_view<char>;

} // namespace __1
} // namespace std

namespace folly {
namespace detail {

template <class SizeType, bool ShouldUseHeap, bool AlwaysUseHeap>
struct IntegralSizePolicyBase {
  SizeType size_ = 0;
  static constexpr SizeType kExternMask = SizeType(1) << 63;
  SizeType isExtern() const { return size_ & kExternMask; }
  void resetSizePolicy() { size_ = 0; }
};

template <class SizeType, bool ShouldUseHeap, bool AlwaysUseHeap>
struct IntegralSizePolicy
    : IntegralSizePolicyBase<SizeType, ShouldUseHeap, AlwaysUseHeap> {
  IntegralSizePolicy() {} // non-noexcept -> synthetic try in noexcept move ctor
};

} // namespace detail

template <class T, size_t RequestedMaxInline = 1, class Policy = void>
class small_vector : detail::IntegralSizePolicy<size_t, true, false> {
  struct Data {
    T inline_buf[RequestedMaxInline];
    Data() {} // non-noexcept -> second synthetic try before isExtern()
  } u_;

public:
  small_vector() noexcept = default;
  small_vector(small_vector &&o) noexcept
      : detail::IntegralSizePolicy<size_t, true, false>(), u_() {
    if (o.isExtern()) {
      heap_move_slow(this, &o);
    } else {
      for (size_t i = 0; i < RequestedMaxInline; ++i)
        u_.inline_buf[i] = o.u_.inline_buf[i];
      o.resetSizePolicy();
    }
  }
  ~small_vector() noexcept {
    if (this->isExtern())
      heap_move_slow(this, nullptr);
  }
  void push_back(const T &v);
};

} // namespace folly

// 1. Short libc++ basic_string move ctor specializes (tracked & untracked).
// CIR-LABEL: cir.func dso_local @_Z14move_short_strc
// CIR: _ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1EOS5_.spec.
// CIR: cir.return
std::string move_short_str(char c) {
  std::string a("hi");
  a.push_back(c);
  std::string b(static_cast<std::string &&>(a));
  return b;
}

// 2. Short basic_string with unknown contents specializes operator==
//    (EqualStrCStr & EqualCStrStr), operator string_view (ToView), and compare.
// CIR-LABEL: cir.func dso_local @_Z13cmp_short_strc
// CIR: _ZNSt3__1eqIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EEPKS6_.spec.
// CIR: _ZNSt3__1eqIcNS_11char_traitsIcEENS_9allocatorIcEEEEbPKT_RKNS_12basic_stringIS5_T0_T1_EE.spec.
// CIR: _ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEcvNS_17basic_string_viewIcS2_EEEv.spec.
// CIR: _ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEPKc.spec.
// CIR: cir.return
int cmp_short_str(char c) {
  std::string s("ab");
  s.push_back(c);
  bool eq1 = (s == "abc");
  bool eq2 = ("abc" == s);
  std::string_view sv = s;
  int cm = s.compare("abc");
  return (eq1 ? 1 : 0) + (eq2 ? 2 : 0) + cm + static_cast<int>(sv.size());
}

// 3. Inline folly::small_vector move ctor specializes past synthetic terminate
//    try blocks in base/member initializers.
// CIR-LABEL: cir.func dso_local @_Z13move_short_svi
// CIR: _ZN5folly12small_vectorIiLm4EvEC1EOS1_.spec.
// CIR: cir.return
folly::small_vector<int, 4> move_short_sv(int x) {
  folly::small_vector<int, 4> a;
  a.push_back(x);
  folly::small_vector<int, 4> b(static_cast<folly::small_vector<int, 4> &&>(a));
  return b;
}

// 4. NEGATIVE: unknown/long string parameter move ctor stays unspecialized.
// CIR-LABEL: cir.func dso_local @_Z14move_param_strRNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE
// CIR-NOT: .spec.
// CIR: _ZNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC1EOS5_(
// CIR: cir.return
std::string move_param_str(std::string &p) {
  std::string b(static_cast<std::string &&>(p));
  return b;
}

// STATS: "xform.copy_short":3
// STATS: "xform.inline_access":3
// OFF-NOT: xform.
