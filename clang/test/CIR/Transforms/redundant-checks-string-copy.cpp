// RUN: split-file %s %t
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %t/gnu.cpp -o %t/gnu.on.cir
// RUN: FileCheck %s --input-file=%t/gnu.on.cir --check-prefix=GNU
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %t/libcxx.cpp -o %t/libcxx.on.cir
// RUN: FileCheck %s --input-file=%t/libcxx.on.cir --check-prefix=LCXX
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fclangir \
// RUN:   -emit-cir %t/libcxx.cpp -o %t/libcxx.off.cir
// RUN: FileCheck %s --input-file=%t/libcxx.off.cir --check-prefix=OFF
//
// Verifies `LibcxxRedundantChecks` eliminates proven `pos > size()` checks on
// `std::basic_string::copy(dest, count, pos)` and
// `std::basic_string_view::copy(dest, count, pos)` across both `libc++` direct
// checks (`size_type sz = size(); if (pos > sz)`) and GNU `libstdc++`
// `_M_check` / `std::__sv_check` helpers, while keeping unguarded and
// out-of-bounds calls checked.

//--- gnu.cpp
using size_t = __SIZE_TYPE__;

namespace std {
[[noreturn]] void __throw_out_of_range_fmt(const char *, ...);

template <class T> const T &min(const T &a, const T &b) {
  return b < a ? b : a;
}

template <class C> struct char_traits {
  static C *copy(C *dst, const C *src, size_t n) {
    for (size_t i = 0; i < n; ++i)
      dst[i] = src[i];
    return dst;
  }
};

template <class T> struct allocator {};

inline size_t __sv_check(size_t sz, size_t pos, const char *msg) {
  if (pos > sz)
    __throw_out_of_range_fmt(msg, pos, sz);
  return pos;
}

template <class C, class Traits = char_traits<C>> class basic_string_view {
  size_t len_;
  const C *data_;

public:
  using size_type = size_t;
  size_type size() const noexcept { return len_; }
  const C *data() const noexcept { return data_; }
  size_type copy(C *dst, size_type n, size_type pos = 0) const {
    pos = std::__sv_check(size(), pos, "basic_string_view::copy");
    size_type rlen = std::min(n, len_ - pos);
    Traits::copy(dst, data() + pos, rlen);
    return rlen;
  }
};

inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *data_;
  size_t len_;

  size_t _M_check(size_t pos, const char *s) const {
    if (pos > size())
      __throw_out_of_range_fmt(s, pos, size());
    return pos;
  }
  size_t _M_limit(size_t pos, size_t off) const noexcept {
    size_t rem = len_ - pos;
    return off < rem ? off : rem;
  }
  const C *_M_data() const noexcept { return data_; }
  static void _S_copy(C *d, const C *s, size_t n) { Traits::copy(d, s, n); }

public:
  using size_type = size_t;
  size_type size() const noexcept { return len_; }
  size_type copy(C *dst, size_type n, size_type pos = 0) const {
    _M_check(pos, "basic_string::copy");
    n = _M_limit(pos, n);
    if (n)
      _S_copy(dst, _M_data() + pos, n);
    return n;
  }
};
} // namespace __cxx11
} // namespace std

using GnuSV = std::basic_string_view<char>;
using GnuStr = std::__cxx11::basic_string<char>;

// GNU-LABEL: cir.func dso_local @_Z13gnu_zero_copyRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKSt17basic_string_viewIcS2_EPcm(
// GNU: cir.call @{{.*}}4copyEPcmm.nochk(
// GNU: cir.call @{{.*}}4copyEPcmm.nochk(
size_t gnu_zero_copy(const GnuStr &gs, const GnuSV &gsv, char *buf, size_t n) {
  return gs.copy(buf, n) + gsv.copy(buf, n);
}

// GNU-LABEL: cir.func dso_local @_Z16gnu_guarded_copyRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKSt17basic_string_viewIcS2_EPcm(
// GNU: cir.call @{{.*}}4copyEPcmm.nochk(
// GNU: cir.call @{{.*}}4copyEPcmm.nochk(
size_t gnu_guarded_copy(const GnuStr &gs, const GnuSV &gsv, char *buf,
                        size_t pos) {
  size_t r = 0;
  if (pos <= gs.size())
    r += gs.copy(buf, 4, pos);
  if (pos <= gsv.size())
    r += gsv.copy(buf, 4, pos);
  return r;
}

// GNU-LABEL: cir.func dso_local @_Z18gnu_unguarded_copyRKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEERKSt17basic_string_viewIcS2_EPcm(
// GNU-NOT: .nochk
// GNU: cir.return
size_t gnu_unguarded_copy(const GnuStr &gs, const GnuSV &gsv, char *buf,
                          size_t pos) {
  return gs.copy(buf, 4, pos) + gsv.copy(buf, 4, pos);
}

//--- libcxx.cpp
using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
[[noreturn]] void __throw_out_of_range(const char *);

template <class T> const T &min(const T &a, const T &b) {
  return b < a ? b : a;
}

template <class C> struct char_traits {
  static C *copy(C *dst, const C *src, size_t n) {
    for (size_t i = 0; i < n; ++i)
      dst[i] = src[i];
    return dst;
  }
};

template <class T> struct allocator {};

template <class C, class Traits = char_traits<C>> class basic_string_view {
  const C *data_;
  size_t len_;

public:
  using size_type = size_t;
  basic_string_view(const C *p, size_t n) : data_(p), len_(n) {}
  size_type size() const noexcept { return len_; }
  const C *data() const noexcept { return data_; }
  size_type copy(C *dst, size_type n, size_type pos = 0) const {
    if (pos > size())
      __throw_out_of_range("string_view::copy");
    size_type rlen = std::min(n, size() - pos);
    Traits::copy(dst, data() + pos, rlen);
    return rlen;
  }
  basic_string_view substr(size_type pos = 0, size_type n = ~size_type(0)) const {
    if (pos > size())
      __throw_out_of_range("string_view::substr");
    return basic_string_view{data_ + pos, std::min(n, len_ - pos)};
  }
};

template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  C *data_;
  size_t len_;

public:
  using size_type = size_t;
  size_type size() const noexcept { return len_; }
  const C *data() const noexcept { return data_; }
  size_type copy(C *dst, size_type n, size_type pos = 0) const {
    size_type sz = size();
    if (pos > sz)
      __throw_out_of_range("basic_string::copy");
    size_type rlen = std::min(n, sz - pos);
    Traits::copy(dst, data() + pos, rlen);
    return rlen;
  }
};
} // namespace __1
} // namespace std

using LibcxxSV = std::basic_string_view<char>;
using LibcxxStr = std::basic_string<char>;

// LCXX-LABEL: cir.func dso_local @_Z16libcxx_zero_copy
// LCXX: cir.call @{{.*}}4copyEPcmm.nochk(
// LCXX: cir.call @{{.*}}4copyEPcmm.nochk(
// OFF-LABEL: cir.func dso_local @_Z16libcxx_zero_copy
// OFF-NOT: .nochk
size_t libcxx_zero_copy(const LibcxxStr &ls, const LibcxxSV &lsv, char *buf,
                        size_t n) {
  return ls.copy(buf, n) + lsv.copy(buf, n);
}

// LCXX-LABEL: cir.func dso_local @_Z19libcxx_guarded_copy
// LCXX: cir.call @{{.*}}4copyEPcmm.nochk(
// LCXX: cir.call @{{.*}}4copyEPcmm.nochk(
size_t libcxx_guarded_copy(const LibcxxStr &ls, const LibcxxSV &lsv, char *buf,
                           size_t pos) {
  size_t r = 0;
  if (pos <= ls.size())
    r += ls.copy(buf, 4, pos);
  if (pos <= lsv.size())
    r += lsv.copy(buf, 4, pos);
  return r;
}

// LCXX-LABEL: cir.func dso_local @_Z21libcxx_unguarded_copy
// LCXX-NOT: .nochk
// LCXX: cir.return
size_t libcxx_unguarded_copy(const LibcxxStr &ls, const LibcxxSV &lsv,
                             char *buf, size_t pos) {
  return ls.copy(buf, 4, pos) + lsv.copy(buf, 4, pos);
}

// Negative: `copy()` writes through `char *dest` (NOT quiet in
// `provenByBranchGuard`): overwriting a guarded `string_view` between the guard
// and `substr(pos, 1)` MUST NOT strip `substr`'s bounds check!
// LCXX-LABEL: cir.func dso_local @_Z26neg_copy_clobbers_guarded_
// LCXX-NOT: 6substrEmm.nochk
// LCXX: 6substrEmm(
// LCXX: cir.return
size_t neg_copy_clobbers_guarded_(const LibcxxStr &src, LibcxxSV &sv,
                                  size_t pos) {
  if (pos <= sv.size()) {
    src.copy(reinterpret_cast<char *>(&sv), sizeof(sv), 0);
    return sv.substr(pos, 1).size();
  }
  return 0;
}
