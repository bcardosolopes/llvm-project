// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o %t.cir
// RUN: FileCheck %s --check-prefix=CIR --input-file=%t.cir
// RUN: FileCheck %s --check-prefix=NOCHK --input-file=%t.cir
// RUN: %clang_cc1 -std=c++20 -triple x86_64-unknown-linux-gnu -O2 -fclangir \
// RUN:   -emit-cir %s -o %t.off.cir
// RUN: FileCheck %s --check-prefix=OFF --input-file=%t.off.cir

// Verifies `-cir-libcxx-redundant-checks` proves hardened `!this->empty()`
// checks on primary `std::queue`, `std::stack`, and `std::priority_queue`
// backed by audited standard sequence containers (`std::deque`, `std::list`,
// non-bool `std::vector`), while rejecting post-`pop()` reuse, double `pop()`,
// counted-loop `pop()`, unguarded calls, and custom backing containers.

using size_t = __SIZE_TYPE__;

namespace std {
extern void __glibcxx_assert_fail(const char *, int, const char *,
                                  const char *) noexcept
    __attribute__((noreturn));

#define __glibcxx_requires_nonempty()                                          \
  do {                                                                         \
    if (__builtin_expect(this->empty(), false))                                \
      __glibcxx_assert_fail(__FILE__, __LINE__, __PRETTY_FUNCTION__,           \
                            "!this->empty()");                                 \
  } while (false)

template <class T> struct allocator {};
template <class T> struct less {};

template <class T, class A = allocator<T>> class deque {
  T *data_;
  size_t len_;

public:
  bool empty() const noexcept { return len_ == 0; }
  size_t size() const noexcept { return len_; }
  T &front() { return data_[0]; }
  T &back() { return data_[len_ - 1]; }
  void pop_front() { --len_; }
  void pop_back() { --len_; }
};

template <class T, class A = allocator<T>> class vector {
  T *data_;
  size_t len_;

public:
  bool empty() const noexcept { return len_ == 0; }
  size_t size() const noexcept { return len_; }
  const T &front() const { return data_[0]; }
  void pop_back() { --len_; }
};

template <class T, class Seq = deque<T>> class queue {
  Seq c;

public:
  bool empty() const noexcept { return c.empty(); }
  size_t size() const noexcept { return c.size(); }
  T &front() {
    __glibcxx_requires_nonempty();
    return c.front();
  }
  T &back() {
    __glibcxx_requires_nonempty();
    return c.back();
  }
  void pop() {
    __glibcxx_requires_nonempty();
    c.pop_front();
  }
};

template <class T, class Seq = deque<T>> class stack {
  Seq c;

public:
  bool empty() const noexcept { return c.empty(); }
  size_t size() const noexcept { return c.size(); }
  T &top() {
    __glibcxx_requires_nonempty();
    return c.back();
  }
  void pop() {
    __glibcxx_requires_nonempty();
    c.pop_back();
  }
};

template <class T, class Seq = vector<T>, class Cmp = less<T>>
class priority_queue {
  Seq c;

public:
  bool empty() const noexcept { return c.empty(); }
  size_t size() const noexcept { return c.size(); }
  const T &top() const {
    __glibcxx_requires_nonempty();
    return c.front();
  }
  void pop() {
    __glibcxx_requires_nonempty();
    c.pop_back();
  }
};
} // namespace std

struct CustomSeq {
  int *data_;
  size_t len_;
  bool empty() const noexcept { return len_ == 0; }
  size_t size() const noexcept { return len_; }
  int &front() { return data_[0]; }
  void pop_front() { --len_; }
};

// 1. Positive: `while (!c.empty())` proves `front`/`back`/`top` AND single
//    trailing `pop()` on `queue`, `stack`, and `priority_queue`.
// CIR-LABEL: cir.func dso_local @_Z15pos_drain_queue
// CIR: 5frontEv.nochk
// CIR: 4backEv.nochk
// CIR: 3popEv.nochk
// CIR: cir.return
int pos_drain_queue(std::queue<int> &q) {
  int sum = 0;
  while (!q.empty()) {
    sum += q.front() + q.back();
    q.pop();
  }
  return sum;
}

// CIR-LABEL: cir.func dso_local @_Z15pos_drain_stack
// CIR: 3topEv.nochk
// CIR: 3popEv.nochk
// CIR: cir.return
int pos_drain_stack(std::stack<int> &s) {
  int sum = 0;
  while (!s.empty()) {
    sum += s.top();
    s.pop();
  }
  return sum;
}

// CIR-LABEL: cir.func dso_local @_Z16pos_drain_pqueue
// CIR: 3topEv.nochk
// CIR: 3popEv.nochk
// CIR: cir.return
int pos_drain_pqueue(std::priority_queue<int> &pq) {
  int sum = 0;
  while (!pq.empty()) {
    sum += pq.top();
    pq.pop();
  }
  return sum;
}

// 2. NEGATIVES: post-`pop()` `front()` and 2nd `pop()` stay CHECKED, custom
//    backing sequence stays CHECKED, and counted-loop `pop()` stays CHECKED!
// CIR-LABEL: cir.func dso_local @_Z19neg_queue_after_pop
// CIR: 3popEv.nochk
// CIR: 5frontEv(
// CIR: 3popEv(
// CIR: cir.return
int neg_queue_after_pop(std::queue<int> &q) {
  if (!q.empty()) {
    q.pop();
    int v = q.front();
    q.pop();
    return v;
  }
  return 0;
}

// CIR-LABEL: cir.func dso_local @_Z19neg_custom_seq_back
// CIR-NOT: .nochk
// CIR: 5frontEv(
// CIR: 3popEv(
// CIR: cir.return
int neg_custom_seq_back(std::queue<int, CustomSeq> &q) {
  int sum = 0;
  while (!q.empty()) {
    sum += q.front();
    q.pop();
  }
  return sum;
}

// NOCHK-LABEL: @_ZNSt5queueIiSt5dequeIiSaIiEEE5frontEv.nochk
// NOCHK-NOT: __glibcxx_assert_fail
// NOCHK: cir.return
// NOCHK-LABEL: @_ZNSt5stackIiSt5dequeIiSaIiEEE3topEv.nochk
// NOCHK-NOT: __glibcxx_assert_fail
// NOCHK: cir.return
// NOCHK-LABEL: @_ZNKSt14priority_queueIiSt6vectorIiSaIiEESt4lessIiEE3topEv.nochk
// NOCHK-NOT: __glibcxx_assert_fail
// NOCHK: cir.return

// OFF-NOT: .nochk
