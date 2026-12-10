// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -fclangir-vector-reserve-opt -Rpass=cir-vector-reserve-opt -Rpass-missed=cir-vector-reserve-opt -emit-cir %s -o %t.cir 2>&1 | FileCheck --check-prefix=REMARK %s
//
// Diagnostics symmetry: when a range_for shape is positively matched (distinct
// std::vector source + hoisted begin()/end()) but the source vector's size() is
// NOT instantiated in this TU, N cannot be materialized. This must report the
// dedicated "vector::size not instantiated in this TU" reason, NOT the generic
// "trip count not known at loop entry".
//
// (size_bound `i < c.size()` cannot hit this: writing the loop condition ODR-
// uses c.size(), so it is always instantiated. Only range_for, which uses
// begin()/end() but not size(), can be missing size().)

typedef __typeof__(sizeof(int)) size_t;

namespace std {
template <typename T> struct __wrap_iter {
  T *p;
  __wrap_iter(T *q) : p(q) {}
  T &operator*() const { return *p; }
  __wrap_iter &operator++() {
    ++p;
    return *this;
  }
  bool operator!=(const __wrap_iter &o) const { return p != o.p; }
};
template <typename T> class vector {
  T *_start;
  T *_finish;
  T *_end_of_storage;

public:
  typedef size_t size_type;
  typedef __wrap_iter<T> iterator;
  vector() : _start(0), _finish(0), _end_of_storage(0) {}
  ~vector();
  void reserve(size_type __n);
  void push_back(const T &value);
  size_type size() const { return size_type(_finish - _start); }
  iterator begin() { return iterator(_start); }
  iterator end() { return iterator(_finish); }
};
} // namespace std

struct Elem {
  int v;
};

// Instantiate vector<int>::reserve + size (the TARGET type in both cases).
void force_int(std::vector<int> &v) {
  v.reserve(1);
  (void)v.size();
}
// Instantiate vector<Elem> begin/end (range-for uses them) but deliberately NOT
// vector<Elem>::size, so the range_for source size() is missing.
void force_elem_iters(std::vector<Elem> &v) {
  for (auto &e : v)
    (void)e;
}

// CONTROL — source is vector<int>, whose size() IS instantiated -> FIRES.
// REMARK: remark: auto-inserted reserve() before push_back loop [-Rpass=cir-vector-reserve-opt]
void size_present(std::vector<int> &src) {
  std::vector<int> out;
  for (auto &x : src)
    out.push_back(x);
}

// SIZE MISSING — source is vector<Elem>, whose size() is NOT instantiated ->
// dedicated size-not-instantiated remark (NOT "trip count not known").
// REMARK: remark: auto-reserve: vector::size not instantiated in this TU [addressable] [-Rpass-missed=cir-vector-reserve-opt]
void size_missing(std::vector<Elem> &src) {
  std::vector<int> out;
  for (auto &e : src)
    out.push_back(e.v);
}
