// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -mllvm -cir-object-ops -emit-cir \
// RUN:   -mmlir --mlir-print-ir-after=cir-dead-moved-from-dtor %s -o %t.cir \
// RUN:   2> %t.after.cir
// RUN: FileCheck --input-file=%t.after.cir %s
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -emit-cir %s -o %t.noops.cir
// RUN: diff %t.cir %t.noops.cir

// dead-moved-from-dtor reads the object operations: the move is a
// cir.obj.init of kind move, and the destructor it proves dead is a
// cir.obj.destroy, which the pass removes whole. The operations are expanded
// after the pass, and the result is the same as without them.

namespace std {
template <typename T> struct remove_reference {
  typedef T type;
};
template <typename T> struct remove_reference<T &> {
  typedef T type;
};
template <typename T> typename remove_reference<T>::type &&move(T &&t) noexcept;
} // namespace std

struct Buf {
  Buf() {}
  Buf(Buf &&o) noexcept : p(o.p) { o.p = nullptr; }
  ~Buf() {
    if (p)
      delete p;
  }
  char *p;
};

void use(Buf &);

void f() {
  Buf a;

  Buf b(std::move(a));
  use(b);
}

// CHECK-LABEL: cir.func {{.*}} @_Z1fv()
// CHECK: %[[A:.*]] = cir.alloca !rec_Buf, !cir.ptr<!rec_Buf>, ["a", init]
// CHECK: %[[B:.*]] = cir.alloca !rec_Buf, !cir.ptr<!rec_Buf>, ["b", init]
// CHECK: cir.obj.init %[[B]] : !cir.ptr<!rec_Buf> class(custom) kind(move) from(%[[A]]
// CHECK-NOT: cir.obj.destroy %[[A]]
// CHECK: cir.obj.destroy %[[B]]
// CHECK-NOT: cir.obj.destroy %[[A]]
// CHECK: cir.return
