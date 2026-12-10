// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s

// dead-moved-from-dtor removes the destructor call of a moved-from object
// when the destructor does nothing for the state the move leaves. An ordered
// or volatile access in the destructor synchronizes with code the pass does
// not see, so the pass keeps such a destructor; it removes the one that
// reads the member plainly.

namespace std {
template <typename T> struct remove_reference {
  typedef T type;
};
template <typename T> struct remove_reference<T &> {
  typedef T type;
};
template <typename T> typename remove_reference<T>::type &&move(T &&t) noexcept;
} // namespace std

struct Plain {
  Plain() {}
  Plain(Plain &&o) noexcept : p(o.p) { o.p = nullptr; }
  ~Plain() {
    if (p)
      delete p;
  }
  char *p;
};

struct Atomic {
  Atomic() {}
  Atomic(Atomic &&o) noexcept : p(o.p) { o.p = nullptr; }
  ~Atomic() {
    if (__atomic_load_n(&p, __ATOMIC_ACQUIRE))
      delete p;
  }
  char *p;
};

struct Volatile {
  Volatile() {}
  Volatile(Volatile &&o) noexcept : p(o.p) { o.p = nullptr; }
  ~Volatile() {
    if (*(char *volatile *)&p)
      delete p;
  }
  char *p;
};

void use(Plain &);
void use(Atomic &);
void use(Volatile &);

// CHECK-LABEL: cir.func {{.*}} @_Z5plainv()
// CHECK: %[[A:.*]] = cir.alloca !rec_Plain, !cir.ptr<!rec_Plain>, ["a", init]
// CHECK-NOT: cir.call @_ZN5PlainD1Ev(%[[A]])
// CHECK: cir.return
void plain() {
  Plain a;
  Plain b(std::move(a));
  use(b);
}

// CHECK-LABEL: cir.func {{.*}} @_Z6atomicv()
// CHECK: %[[A:.*]] = cir.alloca !rec_Atomic, !cir.ptr<!rec_Atomic>, ["a", init]
// CHECK: cir.call @_ZN6AtomicD1Ev(%[[A]])
// CHECK: cir.return
void atomic() {
  Atomic a;
  Atomic b(std::move(a));
  use(b);
}

// CHECK-LABEL: cir.func {{.*}} @_Z9volatile_v()
// CHECK: %[[A:.*]] = cir.alloca !rec_Volatile, !cir.ptr<!rec_Volatile>, ["a", init]
// CHECK: cir.call @_ZN8VolatileD1Ev(%[[A]])
// CHECK: cir.return
void volatile_() {
  Volatile a;
  Volatile b(std::move(a));
  use(b);
}
