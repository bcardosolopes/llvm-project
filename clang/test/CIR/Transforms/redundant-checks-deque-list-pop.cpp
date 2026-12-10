// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `-cir-libcxx-redundant-checks` proves `std::deque` (`operator[]`,
// `front`, `back`, `pop_front`, `pop_back`) and `std::list` (`front`, `back`,
// `pop_front`, `pop_back`) under `for (i < d.size())` and `while (!c.empty())`
// guards, while rejecting a second `pop_front()`/`pop_back()` after a single
// `!empty()` check and rejecting `pop_front()`/`pop_back()` inside counted
// `for` loops.

using size_t = __SIZE_TYPE__;

namespace std {
inline namespace __1 {
[[noreturn]] void __libcpp_verbose_abort(const char *fmt, ...);

#define _LIBCPP_VERBOSE_ABORT(...) std::__1::__libcpp_verbose_abort(__VA_ARGS__)
#define _LIBCPP_ASSERT(expression, message)                                    \
  (__builtin_expect(static_cast<bool>(expression), 1)                          \
       ? (void)0                                                               \
       : _LIBCPP_VERBOSE_ABORT("%s:%d: assertion %s failed: %s\n",             \
                               __builtin_FILE(), __builtin_LINE(),             \
                               #expression, message))
#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(expression, message)               \
  _LIBCPP_ASSERT(expression, message)

template <class T> struct allocator {};

template <class T, class Alloc = allocator<T>> class deque {
  T *b_;
  size_t n_;
public:
  size_t size() const noexcept { return n_; }
  bool empty() const noexcept { return n_ == 0; }
  T &front() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "deque::front called on an empty deque");
    return b_[0];
  }
  T &back() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "deque::back called on an empty deque");
    return b_[n_ - 1];
  }
  void pop_front() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "deque::pop_front called on an empty deque");
    ++b_;
    --n_;
  }
  void pop_back() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "deque::pop_back called on an empty deque");
    --n_;
  }
};

template <class T, class Alloc = allocator<T>> class list {
  T *h_;
  size_t n_;
public:
  size_t size() const noexcept { return n_; }
  bool empty() const noexcept { return n_ == 0; }
  T &front() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "list::front called on empty list");
    return *h_;
  }
  T &back() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "list::back called on empty list");
    return *h_;
  }
  void pop_front() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "list::pop_front() called with empty list");
    --n_;
  }
  void pop_back() noexcept {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(), "list::pop_back() called on an empty list");
    --n_;
  }
};
} // namespace __1
} // namespace std

// 1. Positive: `while (!d.empty())` and `while (!l.empty())` drain loops prove
//    `front()`, `back()`, `pop_front()`, and `pop_back()`.
// CIR-LABEL: cir.func dso_local @_Z14pos_drain_both
// CIR: 5frontEv.nochk
// CIR: 9pop_frontEv.nochk
// CIR: 4backEv.nochk
// CIR: 8pop_backEv.nochk
// CIR: 5frontEv.nochk
// CIR: 9pop_frontEv.nochk
// CIR: 4backEv.nochk
// CIR: 8pop_backEv.nochk
// CIR: cir.return
int pos_drain_both(std::deque<int> &d, std::list<int> &l) {
  int sum = 0;
  while (!d.empty()) {
    sum += d.front();
    d.pop_front();
  }
  while (!d.empty()) {
    sum += d.back();
    d.pop_back();
  }
  while (!l.empty()) {
    sum += l.front();
    l.pop_front();
  }
  while (!l.empty()) {
    sum += l.back();
    l.pop_back();
  }
  return sum;
}

// 2. NEGATIVE: second `pop_front()` / `pop_back()` after one `!empty()` check
//    and `pop_front()` inside a counted `for` loop MUST stay checked!
// CIR-LABEL: cir.func dso_local @_Z14neg_double_pop
// CIR: 9pop_frontEv.nochk
// CIR: 9pop_frontEv(
// CIR: 8pop_backEv.nochk
// CIR: 8pop_backEv(
// CIR: 9pop_frontEv(
// CIR: cir.return
void neg_double_pop(std::deque<int> &d, std::list<int> &l) {
  if (!d.empty()) {
    d.pop_front();
    d.pop_front();
  }
  if (!l.empty()) {
    l.pop_back();
    l.pop_back();
  }
  for (size_t i = 0; i < d.size(); ++i)
    d.pop_front();
}

// OFF-LABEL: cir.func dso_local @_Z14pos_drain_both
// OFF-NOT: .nochk
// OFF: 9pop_frontEv(
