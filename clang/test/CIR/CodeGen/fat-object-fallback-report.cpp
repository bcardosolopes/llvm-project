// RUN: %clang_cc1 -triple aarch64-linux-android29 -std=c++17 -fclangir \
// RUN:   -fclangir-fat-objects -flto=thin -flto-unit -ffat-lto-objects \
// RUN:   -emit-obj -mllvm -clangir-report-bytecode-fallback %s -o %t.o 2>&1 \
// RUN:   | FileCheck %s --allow-empty

// With -clangir-report-bytecode-fallback, the fat object's writer reports any
// attribute or type it writes as text holding an expanded record. A unit with
// nested records, vtables, member pointers and vectors must report none.
// CHECK-NOT: remark:

typedef int v4i __attribute__((vector_size(16)));
struct Leaf { int a, b, c; };
struct Mid { Leaf x, y, z; };
struct Top { Mid p, q, r; };
struct Base {
  virtual Top get(const Top &) = 0;
  virtual ~Base();
};
struct Impl : Base {
  Top t;
  v4i v;
  Top get(const Top &in) override { return in; }
};
Base::~Base() {}
Top (Impl::*method)(const Top &) = &Impl::get;
Mid Top::*member = &Top::q;
Base *make() { return new Impl(); }
