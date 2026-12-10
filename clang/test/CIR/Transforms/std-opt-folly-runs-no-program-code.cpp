// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-model-folly %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `FollyModel::mayCallAllocationFunctions` and `runsNoProgramCode`
// allow non-throwing `fbstring` `CompareStr`/`LessStrStr`/`ObserveOther`
// (3-arg `(const char *, pos, n)`, `(char, pos)`, `(fbstring, pos)`) inside
// escaped-`fbvector` push loops, while keeping throwing `fbstring` `*CStr`
// comparisons (`operator==` / `compare(const char *)`) and 2-arg
// `find(const char *, pos)` conservative (their `traitsLength(nullptr)` throws
// `std::logic_error`).

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {};
} // namespace std

namespace folly {
template <class E> class fbstring_core {
  char data_[24];
};

template <typename E, class T = std::char_traits<E>,
          class A = std::allocator<E>, class Storage = fbstring_core<E>>
class basic_fbstring {
  Storage store_;

public:
  using size_type = size_t;
  static constexpr size_type npos = size_type(-1);
  basic_fbstring() noexcept;
  basic_fbstring(const E *s);
  ~basic_fbstring();
  size_type size() const noexcept;
  int compare(const basic_fbstring &o) const noexcept;
  int compare(const E *s) const;
  size_type find(const basic_fbstring &o, size_type pos = 0) const noexcept;
  size_type find(const E *s, size_type pos, size_type n) const noexcept;
  size_type find(const E *s, size_type pos = 0) const;
  size_type find(E c, size_type pos = 0) const noexcept;
};
using fbstring = basic_fbstring<char>;

template <typename E, class T, class A, class S>
bool operator<(const basic_fbstring<E, T, A, S> &a,
               const basic_fbstring<E, T, A, S> &b) noexcept;

template <typename E, class T, class A, class S>
bool operator==(const basic_fbstring<E, T, A, S> &a, const E *b);

template <class T, class A = std::allocator<T>> class fbvector {
  struct Impl {
    T *b_, *e_, *z_;
  } impl_;
  void emplace_back_aux(const T &x);

public:
  void clear() noexcept;
  void reserve(size_t n);
  void push_back(const T &x) {
    if (impl_.e_ != impl_.z_) {
      *impl_.e_ = x;
      ++impl_.e_;
    } else {
      emplace_back_aux(x);
    }
  }
};
} // namespace folly

// 1. Positive: local `fbstring` non-`traitsLength` search/compare calls
//    (`CompareStr`, `LessStrStr`, `find(fbstring, pos)`, `find(char, pos)`,
//    3-arg `find(cstr, pos, n)`) satisfy `runsNoProgramCode`, specializing
//    `out.push_back`!
// CIR-LABEL: cir.func dso_local @_Z23pos_fbstring_runs_no_pc
// CIR: push_back
// CIR-SAME: .spec.
// CIR: cir.return
void pos_fbstring_runs_no_pc(folly::fbvector<int> &out, size_t n) {
  folly::fbstring s("abcdef");
  folly::fbstring t("cd");
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    int v = s.compare(t) + static_cast<int>(s < t) +
            static_cast<int>(s.find(t, 0) + s.find('d', 0) +
                             s.find("cd", 0, 2));
    out.push_back(v);
  }
}

// 2. NEGATIVE: 2-arg `find(const char *, pos)` calls `traitsLength(s)` which
//    can throw `std::logic_error` on null -> MUST NOT specialize `out.push_back`.
// CIR-LABEL: cir.func dso_local @_Z25neg_fbstring_2arg_cstr_fn
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_fbstring_2arg_cstr_fn(folly::fbvector<int> &out, const char *p,
                               size_t n) {
  folly::fbstring s("abcdef");
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<int>(s.find(p, 0)));
}

// 3. NEGATIVE: `operator==(fbstring, const char *)` calls `traitsLength(p)`
//    which can throw `std::logic_error` on null -> MUST NOT specialize.
// CIR-LABEL: cir.func dso_local @_Z21neg_fbstring_cstr_eq_
// CIR: cir.for
// CIR-NOT: .spec.
// CIR: cir.return
void neg_fbstring_cstr_eq_(folly::fbvector<int> &out, const char *p, size_t n) {
  folly::fbstring s("abcdef");
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(static_cast<int>(s == p));
}

// OFF-LABEL: cir.func dso_local @_Z23pos_fbstring_runs_no_pc
// OFF: cir.for
// OFF-NOT: .spec.
// OFF: cir.return
