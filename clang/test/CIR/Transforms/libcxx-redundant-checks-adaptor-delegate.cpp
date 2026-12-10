// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir -mllvm -cir-libcxx-redundant-checks %s -o - | FileCheck %s --check-prefix=ON
// RUN: %clang_cc1 -std=c++20 -O1 -triple x86_64-unknown-linux-gnu -fclangir -emit-cir %s -o - | FileCheck %s --check-prefix=OFF
//
// Verifies `LibcxxRedundantChecks` clones 1-call `std::queue`, `std::stack`,
// and `std::priority_queue` delegating wrappers (real `libc++` `<queue>` /
// `<stack>` put zero asserts directly inside `queue::{front,back,pop}`,
// `stack::{top,pop}`, and `priority_queue::top`, delegating to `this->c.*`)
// to `.nochk` copies that call the underlying container's `.nochk` copy, while
// preserving traps on unproven calls and on a second `pop()` after a first
// `pop()` invalidates `!empty()`.

using size_t = __SIZE_TYPE__;

#define _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(cond, msg)                         \
  do {                                                                         \
    if (!(cond))                                                               \
      __builtin_verbose_trap("libc++", msg);                                   \
  } while (0)

namespace std {
inline namespace __1 {

template <class T> class allocator {};
template <class T> struct less {};

template <class T, class Alloc = allocator<T>> class deque {
  T *buf_;
  size_t sz_;

public:
  bool empty() const noexcept { return sz_ == 0; }
  size_t size() const noexcept { return sz_; }
  T &front() {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "deque::front called on an empty deque");
    return buf_[0];
  }
  const T &front() const {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "deque::front called on an empty deque");
    return buf_[0];
  }
  T &back() {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "deque::back called on an empty deque");
    return buf_[sz_ - 1];
  }
  void pop_front() {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "deque::pop_front called on an empty deque");
    --sz_;
  }
  void pop_back() {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "deque::pop_back called on an empty deque");
    --sz_;
  }
};

template <class T, class Alloc = allocator<T>> class vector {
  T *buf_;
  size_t sz_;

public:
  bool empty() const noexcept { return sz_ == 0; }
  size_t size() const noexcept { return sz_; }
  const T &front() const {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(),
                                        "front() called on an empty vector");
    return buf_[0];
  }
  T &back() {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(!empty(),
                                        "back() called on an empty vector");
    return buf_[sz_ - 1];
  }
  void pop_back() {
    _LIBCPP_ASSERT_VALID_ELEMENT_ACCESS(
        !empty(), "vector::pop_back called on an empty vector");
    --sz_;
  }
};

template <class T, class Container = deque<T>> class queue {
protected:
  Container c;

public:
  bool empty() const { return c.empty(); }
  size_t size() const { return c.size(); }
  T &front() { return c.front(); }
  T &back() { return c.back(); }
  void pop() { c.pop_front(); }
};

template <class T, class Container = deque<T>> class stack {
protected:
  Container c;

public:
  bool empty() const { return c.empty(); }
  size_t size() const { return c.size(); }
  T &top() { return c.back(); }
  void pop() { c.pop_back(); }
};

template <class T, class Container = vector<T>, class Compare = less<T>>
class priority_queue {
protected:
  Container c;

public:
  bool empty() const { return c.empty(); }
  size_t size() const { return c.size(); }
  const T &top() const { return c.front(); }
};

} // namespace __1
} // namespace std

// 1. Positive: `queue::front`, `queue::back`, `queue::pop` after `!q.empty()`.
// ON-LABEL: cir.func dso_local @_Z12pos_queue_fbRNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEEE
// ON: cir.call @_ZNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEE5frontEv.nochk
// ON: cir.call @_ZNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEE4backEv.nochk
// ON: cir.call @_ZNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEE3popEv.nochk
int pos_queue_fb(std::queue<int> &q) {
  if (q.empty())
    return 0;
  int r = q.front() + q.back();
  q.pop();
  return r;
}

// 2. Positive: `stack<int, vector<int>>::top` + `pop` and `priority_queue::top`.
// ON-LABEL: cir.func dso_local @_Z12pos_stack_pqRNSt3__15stackIiNS_6vectorIiNS_9allocatorIiEEEEEERKNS_14priority_queueIiS4_NS_4lessIiEEEE
// ON: cir.call @_ZNSt3__15stackIiNS_6vectorIiNS_9allocatorIiEEEEE3topEv.nochk
// ON: cir.call @_ZNSt3__15stackIiNS_6vectorIiNS_9allocatorIiEEEEE3popEv.nochk
// ON: cir.call @_ZNKSt3__114priority_queueIiNS_6vectorIiNS_9allocatorIiEEEENS_4lessIiEEE3topEv.nochk
int pos_stack_pq(std::stack<int, std::vector<int>> &st,
                 const std::priority_queue<int> &pq) {
  int r = 0;
  if (!st.empty()) {
    r += st.top();
    st.pop();
  }
  if (!pq.empty())
    r += pq.top();
  return r;
}

// 3. Negative: second `pop()` after a first `pop()` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z14neg_double_popRNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEEE
// ON: cir.call @_ZNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEE3popEv.nochk
// ON: cir.call @_ZNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEE3popEv(
void neg_double_pop(std::queue<int> &q) {
  if (!q.empty()) {
    q.pop();
    q.pop();
  }
}

// 4. Negative: unproven `queue::front()` MUST stay checked!
// ON-LABEL: cir.func dso_local @_Z12neg_unprovenRNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEEE
// ON: cir.call @_ZNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEE5frontEv(
int neg_unproven(std::queue<int> &q) { return q.front(); }

// OFF-LABEL: cir.func dso_local @_Z12pos_queue_fbRNSt3__15queueIiNS_5dequeIiNS_9allocatorIiEEEEEE
// OFF-NOT: .nochk
