// A braced list of aggregates puts each destructible field of an element
// under a cleanup that destroys it if a later initializer of the element
// throws. A field that is an array of objects was handed to the destructor
// of one object, which asserts (cast<TagType> on the array type). The cleanup
// now destroys the array element by element.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-cir %s -o %t.O2.cir
// RUN: FileCheck --input-file=%t.O2.cir %s

namespace std {
template <class E> class initializer_list {
  const E *b;
  unsigned long n;
  constexpr initializer_list(const E *b, unsigned long n) : b(b), n(n) {}

public:
  constexpr initializer_list() noexcept : b(nullptr), n(0) {}
};
} // namespace std

struct S {
  S(const char *);
  ~S();
};
struct V {
  S key;
  S tags[2];
};
struct Vec {
  Vec(std::initializer_list<V>);
};

void f() { Vec l = {{"a", {"x", "y"}}, {"b", {"z", "w"}}}; }

// The unwind dispatch of the list checks the slot that names the element
// whose `tags` are alive, and destroys both of them in reverse order.
// CHECK-LABEL: cir.func {{.*}}@_Z1fv()
// CHECK:         cir.cmp(ne, %[[CUR:[0-9]+]], %{{[0-9]+}}) : !cir.ptr<!rec_V>, !cir.bool
// CHECK-NEXT:    cir.if
// CHECK-NEXT:      %[[TAGS:[0-9]+]] = cir.get_member %[[CUR]][1] {name = "tags"} : !cir.ptr<!rec_V> -> !cir.ptr<!cir.array<!rec_S x 2>>
// CHECK:           cir.cast array_to_ptrdecay %[[TAGS]]
// CHECK:           cir.do {
// CHECK:             cir.call @_ZN1SD1Ev(
