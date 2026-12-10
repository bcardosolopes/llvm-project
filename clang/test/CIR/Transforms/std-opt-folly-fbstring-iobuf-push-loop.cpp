// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-containers \
// RUN:   -mllvm -cir-std-model-folly \
// RUN:   -mllvm -cir-std-models-audited=libc++,folly %s -o %t.cir
// RUN: FileCheck %s --check-prefix=OPT --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-std-model-folly %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies that with a hardened `FollyModel::runsNoProgramCode`,
// `ContainerDataFlow` and `StdContainerOpt` preserve escaped container facts
// and specialize no-grow `push_back` across UNTRACKED / ESCAPED
// `folly::basic_fbstring` search/compare and `folly::IOBuf` non-atomic header
// observers, while staying conservative across throwing `*CStr` comparisons,
// 2-arg `find(const char *, pos)`, and atomic `IOBuf::isShared()`.

using size_t = __SIZE_TYPE__;

namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {};
} // namespace std

namespace folly {
template <class C> struct fbstring_core {
  const C *p;
  size_t n;
};
template <class C, class Tr = std::char_traits<C>, class A = std::allocator<C>,
          class S = fbstring_core<C>>
class basic_fbstring {
  S store_;

public:
  size_t find(const basic_fbstring &s, size_t pos = 0) const;
  size_t find(C c, size_t pos = 0) const;
  size_t find(const C *s, size_t pos, size_t n) const;
  size_t find(const C *s, size_t pos = 0) const;
  int compare(const basic_fbstring &s) const;
};
template <class C, class Tr, class A, class S>
bool operator==(const basic_fbstring<C, Tr, A, S> &a,
                const basic_fbstring<C, Tr, A, S> &b);
template <class C, class Tr, class A, class S>
bool operator==(const basic_fbstring<C, Tr, A, S> &a, const C *b);

class IOBuf {
  size_t length_;
  size_t capacity_;
  const unsigned char *data_;

public:
  size_t length() const { return length_; }
  size_t headroom() const;
  size_t tailroom() const;
  bool isChained() const;
  bool isShared() const;
};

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

using FBStr = folly::basic_fbstring<char>;

// 1. Positives: untracked/escaped `fbstring` non-throwing search/compare and
//    `IOBuf` non-atomic header observers preserve `reserve(n)` -> `.spec.`!
// OPT-LABEL: cir.func dso_local @_Z17pos_fbstring_loop
// OPT: push_back
// OPT-SAME: .spec.
// OPT: cir.return
void pos_fbstring_loop(folly::fbvector<int> &out, const FBStr *in,
                       const FBStr &needle, const char *lit, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    int score = (in[i] == needle) ? 1 : 0;
    score += (in[i].find(needle) != size_t(-1)) ? 2 : 0;
    score += (in[i].find('x', 0) != size_t(-1)) ? 4 : 0;
    score += (in[i].find(lit, 0, 3) != size_t(-1)) ? 8 : 0;
    score += (in[i].compare(needle) == 0) ? 16 : 0;
    out.push_back(score);
  }
}

// OPT-LABEL: cir.func dso_local @_Z14pos_iobuf_loop
// OPT: push_back
// OPT-SAME: .spec.
// OPT: cir.return
void pos_iobuf_loop(folly::fbvector<size_t> &out, const folly::IOBuf *bufs,
                    size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    size_t v = bufs[i].headroom() + bufs[i].tailroom() +
               (bufs[i].isChained() ? 1 : 0);
    out.push_back(v);
  }
}

// 2. NEGATIVES: throwing `fbstring == (const char *)`, throwing 2-arg
//    `fbstring::find(const char *, pos)`, and atomic `IOBuf::isShared()` MUST
//    NOT specialize `push_back`!
// OPT-LABEL: cir.func dso_local @_Z17neg_fbstring_cstr
// OPT: cir.for
// OPT-NOT: .spec.
// OPT: cir.return
void neg_fbstring_cstr(folly::fbvector<int> &out, const FBStr *in,
                       const char *cstr, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    int v = (in[i] == cstr) ? 1 : 0;
    out.push_back(v);
  }
}

// OPT-LABEL: cir.func dso_local @_Z19neg_fbstring_find2p
// OPT: cir.for
// OPT-NOT: .spec.
// OPT: cir.return
void neg_fbstring_find2p(folly::fbvector<int> &out, const FBStr *in,
                         const char *cstr, size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    int v = (in[i].find(cstr, 0) != size_t(-1)) ? 1 : 0;
    out.push_back(v);
  }
}

// OPT-LABEL: cir.func dso_local @_Z16neg_iobuf_shared
// OPT: cir.for
// OPT-NOT: .spec.
// OPT: cir.return
void neg_iobuf_shared(folly::fbvector<int> &out, const folly::IOBuf *bufs,
                      size_t n) {
  out.clear();
  out.reserve(n);
  for (size_t i = 0; i < n; ++i) {
    int v = bufs[i].isShared() ? 1 : 0;
    out.push_back(v);
  }
}

// OFF-LABEL: cir.func dso_local @_Z17pos_fbstring_loop
// OFF: cir.for
// OFF-NOT: .spec.
// OFF: cir.return
