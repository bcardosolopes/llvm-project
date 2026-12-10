// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android26 -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir -mllvm -cir-libcxx-redundant-checks \
// RUN:   %s -o %t.cir
// RUN: FileCheck %s --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=COPY --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android26 -O2 -fclangir \
// RUN:   -relaxed-aliasing -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// cir-libcxx-redundant-checks sends an operator[], front() or back() call
// whose element-access check the caller proves to a private copy of the
// accessor without the check, and keeps every other call. The declarations
// mirror libc++'s: its member names and layouts, its assertion macros and
// messages.

#define _LIBCPP_ASSERTION_HANDLER(message)                                     \
  __builtin_verbose_trap("libc++", message)
#define _LIBCPP_ASSERT(expression, message)                                    \
  (__builtin_expect(static_cast<bool>(expression), 1)                          \
       ? (void)0                                                               \
       : _LIBCPP_ASSERTION_HANDLER("assertion " #expression                    \
                                   " failed: " message "\n"))
#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(e, m) _LIBCPP_ASSERT(e, m)

using size_t = unsigned long;

namespace std {
inline namespace __1 {

template <class _Tp> struct allocator {};

template <class _Tp, class _Allocator = allocator<_Tp>> class vector {
  _Tp *__begin_;
  _Tp *__end_;
  _Tp *__cap_;

public:
  vector() noexcept;
  ~vector();
  size_t size() const noexcept { return __end_ - __begin_; }
  bool empty() const noexcept { return __begin_ == __end_; }
  _Tp &operator[](size_t __n) noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(__n < size(),
                                        "vector[] index out of bounds");
    return __begin_[__n];
  }
  const _Tp &operator[](size_t __n) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(__n < size(),
                                        "vector[] index out of bounds");
    return __begin_[__n];
  }
  const _Tp &front() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(),
                                        "front() called on an empty vector");
    return *__begin_;
  }
  const _Tp &back() const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(),
                                        "back() called on an empty vector");
    return *(__end_ - 1);
  }
  void push_back(const _Tp &__x);
};

template <class _CharT> struct char_traits {};
template <class _CharT, class _Traits = char_traits<_CharT>,
          class _Allocator = allocator<_CharT>>
class basic_string;
using string = basic_string<char>;

// CIRGen names the record after its preferred name, `std::string`.
template <class _CharT, class _Traits, class _Allocator>
class [[clang::preferred_name(string)]] basic_string {
  _CharT *__data_;
  size_t __size_;
  size_t __cap_;

public:
  size_t size() const noexcept { return __size_; }
  const _CharT &operator[](size_t __pos) const noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(__pos <= size(),
                                        "string index out of bounds");
    return __data_[__pos];
  }
};

template <class _Tp, size_t _Size> struct array {
  _Tp __elems_[_Size];
  constexpr size_t size() const noexcept { return _Size; }
  _Tp &operator[](size_t __n) noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        __n < _Size, "out-of-bounds access in std::array<T, N>");
    return __elems_[__n];
  }
};

} // namespace __1
} // namespace std

void opaque();

// Proven: the induction variable, as size_t and as an int the condition
// widens, while the loop writes elements.
void fill(std::vector<int> &v, int x) {
  for (size_t i = 0; i < v.size(); ++i) {
    v[i] = x;
    v[i] += x;
  }
}
// CHECK-LABEL: cir.func {{.*}}@_Z4fillRNSt3__16vectorIiNS_9allocatorIiEEEEi(
// CHECK:         cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CHECK:         cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CHECK:         cir.return

int sumInt(const std::vector<int> &v) {
  int s = 0;
  for (int i = 0; i < v.size(); ++i)
    s += v[i];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z6sumIntRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CHECK:         cir.return

// Proven: i - 1 and the constant 0 from i = 1, front() and back() in the
// body.
int deltas(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 1; i < v.size(); ++i)
    s += v[i] - v[i - 1] + v[0] + v.front() + v.back();
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z6deltasRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK-COUNT-5: cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE{{ixEm|5frontEv|4backEv}}.nochk(
// CHECK:         cir.return

// Proven: `i != size()` from 0.
int notEqual(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i != v.size(); ++i)
    s += v[i];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z8notEqualRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CHECK:         cir.return

// Proven: an array's size is its extent.
int arraySum(std::array<int, 8> &a) {
  int s = 0;
  for (size_t i = 0; i < a.size(); ++i)
    s += a[i];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z8arraySumRNSt3__15arrayIiLm8EEE(
// CHECK:         cir.call @_ZNSt3__15arrayIiLm8EEixEm.nochk(
// CHECK:         cir.return

// Proven: a string, which the loop analysis knows by its declaration.
int chars(const std::string &s) {
  int r = 0;
  for (size_t i = 0; i < s.size(); ++i)
    r += s[i];
  return r;
}
// CHECK-LABEL: cir.func {{.*}}@_Z5charsRKNSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
// CHECK:         cir.call @_ZNKSt3__112basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEixEm.nochk(
// CHECK:         cir.return

// Proven: the inner loop's bound `m[i].size()` stays the same while it runs,
// and m[i] is the same element in its condition and its body.
int nested(const std::vector<std::vector<int>> &m) {
  int s = 0;
  for (size_t i = 0; i < m.size(); ++i)
    for (size_t j = 0; j < m[i].size(); ++j)
      s += m[i][j];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z6nestedRKNSt3__16vectorINS0_IiNS_9allocatorIiEEEENS1_IS3_EEEE(
// CHECK-COUNT-3: cir.call @_ZNKSt3__16vectorI{{.*}}ixEm.nochk(
// CHECK:         cir.return

// Kept: the inner index is the outer loop's counter, and m[j] is not the
// container that bounds the inner loop.
int transposed(const std::vector<std::vector<int>> &m) {
  int s = 0;
  for (size_t i = 0; i < m.size(); ++i)
    for (size_t j = 0; j < m[i].size(); ++j)
      s += m[j][i];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z10transposedRKNSt3__16vectorINS0_IiNS_9allocatorIiEEEENS1_IS3_EEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorINS0_IiNS_9allocatorIiEEEENS1_IS3_EEEixEm.nochk(
// CHECK:         cir.call @_ZNKSt3__16vectorINS0_IiNS_9allocatorIiEEEENS1_IS3_EEEixEm(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: an array's first element is at the array's own address, but it is
// not the container that bounds the loop, in either direction.
int arrayRow(std::array<std::vector<int>, 4> &rows) {
  int s = 0;
  for (size_t i = 0; i < rows.size(); ++i)
    s += rows[0][i];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z8arrayRowRNSt3__15arrayINS_6vectorIiNS_9allocatorIiEEEELm4EEE(
// CHECK:         cir.call @_ZNSt3__15arrayINS_6vectorIiNS_9allocatorIiEEEELm4EEixEm.nochk(
// CHECK-NOT:     .nochk
// CHECK:         cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

size_t rowsOfFirst(std::array<std::vector<int>, 4> &rows) {
  size_t s = 0;
  for (size_t i = 0; i < rows[0].size(); ++i)
    s += rows[i].size();
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z11rowsOfFirstRNSt3__15arrayINS_6vectorIiNS_9allocatorIiEEEELm4EEE(
// CHECK:         cir.call @_ZNSt3__15arrayINS_6vectorIiNS_9allocatorIiEEEELm4EEixEm.nochk(
// CHECK-NOT:     .nochk
// CHECK:         cir.call @_ZNSt3__15arrayINS_6vectorIiNS_9allocatorIiEEEELm4EEixEm(
// CHECK:         cir.return

// Kept: `first` was bound to what `cur` held before it moved to another
// vector.
int boundBefore(std::vector<int> &small, std::vector<int> &big) {
  std::vector<int> *cur = &small;
  std::vector<int> &first = *cur;
  cur = &big;
  int s = 0;
  for (size_t i = 0; i < cur->size(); ++i)
    s += first[i];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z11boundBeforeRNSt3__16vectorIiNS_9allocatorIiEEEES4_(
// CHECK-NOT:     .nochk
// CHECK:         cir.return

// Kept: i + 1 may be size().
int next(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v[i + 1];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z4nextRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: i - 1 from i = 0 wraps.
int previous(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v[i - 1];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z8previousRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: the constant 1 from i = 0.
int second(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v[1];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z6secondRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: `i <= size()`.
int inclusive(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i <= v.size(); ++i)
    s += v[i];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z9inclusiveRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: another vector's size bounds the loop.
int other(const std::vector<int> &a, const std::vector<int> &b) {
  int s = 0;
  for (size_t i = 0; i < a.size(); ++i)
    s += b[i];
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z5otherRKNSt3__16vectorIiNS_9allocatorIiEEEES5_(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: the loop may change the size, by push_back or by a call that may
// reach the vector.
void grows(std::vector<int> &v) {
  for (size_t i = 0; i < v.size(); ++i)
    if (v[i] == 3)
      v.push_back(4);
}
// CHECK-LABEL: cir.func {{.*}}@_Z5growsRNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

int unknownCall(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    opaque();
    s += v[i];
  }
  return s;
}
// CHECK-LABEL: cir.func {{.*}}@_Z11unknownCallRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// CHECK:         cir.return

// Kept: back() outside the loop.
int lastAfter(const std::vector<int> &v) {
  int s = 0;
  for (size_t i = 0; i < v.size(); ++i)
    s += v[i];
  return s + v.back();
}
// CHECK-LABEL: cir.func {{.*}}@_Z9lastAfterRKNSt3__16vectorIiNS_9allocatorIiEEEE(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// CHECK:         cir.call @_ZNKSt3__16vectorIiNS_9allocatorIiEEE4backEv(
// CHECK:         cir.return

// The copies have no check, and come right after their originals, which
// keep theirs.
// COPY-LABEL: cir.func {{.*}}@_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm(
// COPY:         "trap"
// COPY-LABEL: cir.func {{.*}}@_ZNKSt3__16vectorIiNS_9allocatorIiEEEixEm.nochk(
// COPY-NOT:     "trap"
// COPY:         cir.return

// Without the pass every call keeps its check.
// OFF-NOT: .nochk
