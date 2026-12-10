// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -emit-cir %s -o /dev/null
//
// Test that the VectorReserveOpt pass compiles and runs without crashing
// on various reserve+push_back patterns.

typedef __typeof__(sizeof(int)) size_t;

namespace std {

template <class T1, class T2>
struct pair {
  T1 first;
  T2 second;
  pair() : first(), second() {}
  pair(const T1 &a, const T2 &b) : first(a), second(b) {}
};

template <typename T>
class vector {
  T *_start;
  T *_finish;
  T *_end_of_storage;

public:
  typedef T value_type;
  typedef size_t size_type;

  vector() : _start(0), _finish(0), _end_of_storage(0) {}
  ~vector();

  size_t size() const { return size_t(_finish - _start); }
  size_t capacity() const { return size_t(_end_of_storage - _start); }
  bool empty() const { return _start == _finish; }

  void reserve(size_type __n);
  void clear();
  void push_back(const T &value);
  void push_back(T &&value);
  template <class... Args>
  void emplace_back(Args &&...args);
  void pop_back();
};

} // namespace std

// Test 1: Constant reserve + sequential push_backs.
void test_constant_sequential() {
  std::vector<int> v;
  v.reserve(3);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
}

// Test 2: Push count exceeds reserve.
void test_exceeds_reserve() {
  std::vector<int> v;
  v.reserve(2);
  v.push_back(1);
  v.push_back(2);
  v.push_back(3);
}

// Test 3: Constant reserve + constant-bound for loop.
void test_constant_loop() {
  std::vector<int> v;
  v.reserve(100);
  for (int i = 0; i < 100; i++)
    v.push_back(i);
}

// Test 4: Same-value reserve + same-bound for loop.
void test_same_value_loop(int n) {
  std::vector<int> v;
  v.reserve(n);
  for (int i = 0; i < n; i++)
    v.push_back(i);
}

// Test 5: Vector reference parameter (should NOT optimize).
void test_ref_param(std::vector<int> &v) {
  v.reserve(10);
  v.push_back(1);
}

// Test 6: clear() preserves capacity.
void test_clear_preserves() {
  std::vector<int> v;
  v.reserve(10);
  v.clear();
  v.push_back(1);
}

// Test 7: emplace_back after reserve.
void test_emplace_back() {
  std::vector<std::pair<int, int>> v;
  v.reserve(2);
  v.emplace_back(1, 2);
  v.emplace_back(3, 4);
}

// Test 8: If-else with push_back in both branches.
void test_if_else(bool cond) {
  std::vector<int> v;
  v.reserve(5);
  if (cond) {
    v.push_back(1);
    v.push_back(2);
  } else {
    v.push_back(1);
  }
  v.push_back(99);
}
