// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -std=c++17 -emit-cir %s -o - | FileCheck %s
//
// A push into the reserved vector that the pass cannot attribute -- through a
// lambda that captured it by reference, or through a pointer that may alias
// it -- uses reserved capacity too, so no push may lose its capacity check.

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


// CHECK-LABEL: cir.func {{.*}}@_Z7controli
// CHECK: cir.vector_capacity_guaranteed
long control(int n) {
  std::vector<long> v;
  v.reserve(n);
  for (int i = 0; i < n; ++i)
    v.push_back(i);
  return (long)v.size();
}

// CHECK-LABEL: cir.func {{.*}}@_Z11lambda_pushi
// CHECK-NOT: cir.vector_capacity_guaranteed
// CHECK: cir.return
long lambda_push(int n) {
  std::vector<long> v;
  v.reserve(n);
  auto g = [&](long x) { v.push_back(x); };
  for (int i = 0; i < n; ++i) {
    v.push_back(i);
    g(i);
  }
  return (long)v.size();
}

// CHECK-LABEL: cir.func {{.*}}@_Z10alias_pushPSt6vectorIlEi
// CHECK-NOT: cir.vector_capacity_guaranteed
// CHECK: cir.return
long alias_push(std::vector<long> *p, int n) {
  std::vector<long> v;
  v.reserve(n);
  std::vector<long> *q = p ? p : &v;
  for (int i = 0; i < n; ++i) {
    v.push_back(i);
    q->push_back(i);
  }
  return (long)v.size();
}

// CHECK-LABEL: cir.func {{.*}}@_Z13straight_linePSt6vectorIlE
// CHECK-NOT: cir.vector_capacity_guaranteed
// CHECK: cir.return
long straight_line(std::vector<long> *p) {
  std::vector<long> v;
  v.reserve(2);
  std::vector<long> *q = p ? p : &v;
  q->push_back(0);
  v.push_back(1);
  v.push_back(2);
  return (long)v.size();
}
