// dead-moved-from-dtor with -cir-dmdt-std-smart-ptrs (off by default): the
// standard specifies that a moved-from std::unique_ptr, std::shared_ptr or
// std::weak_ptr is empty and that destroying it has no effect, so the elision
// needs no proof from the bodies. Here the move constructors have no body at
// all, which by default is MoveCtorNotVisible. A unique_ptr with a deleter of
// its own still destroys that deleter, so it keeps its destructor.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -isystem %S/Inputs/dmdt-roles/repo/libcxx/include -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,OFF
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fclangir-dead-moved-from-dtor -mllvm -cir-dmdt-std-smart-ptrs \
// RUN:   -isystem %S/Inputs/dmdt-roles/repo/libcxx/include -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,STD

// The library is the directory of the libc++ `__config` the compile reads,
// which defines `_LIBCPP_VERSION`: only its own classes have a role.
#include <dmdt_smart_ptrs.h>

namespace mine {
// The right name in the wrong namespace.
template <class T> class unique_ptr {
  T *p;

public:
  unique_ptr();
  unique_ptr(unique_ptr &&);
  ~unique_ptr();
};
struct Deleter {
  void *state;
  ~Deleter();
  void operator()(int *) const;
};
} // namespace mine

void sinkU(std::unique_ptr<int>);
void sinkD(std::unique_ptr<int, mine::Deleter>);
void sinkS(std::shared_ptr<int>);
void sinkW(std::weak_ptr<int>);
void sinkV(std::vector<int>);
void sinkM(mine::unique_ptr<int>);

// CHECK-LABEL: cir.func{{.*}} @_Z4uptrv()
// OFF: cir.call @_ZNSt6__ndk110unique_ptrIiNS_14default_deleteIiEEED1Ev(%0)
// STD-NOT: cir.call @_ZNSt6__ndk110unique_ptrIiNS_14default_deleteIiEEED1Ev(%0)
// CHECK: cir.return
void uptr() {
  std::unique_ptr<int> a;
  sinkU(static_cast<std::unique_ptr<int> &&>(a));
}

// CHECK-LABEL: cir.func{{.*}} @_Z7deleterv()
// CHECK: cir.call @_ZNSt6__ndk110unique_ptrIiN4mine7DeleterEED1Ev(%0)
void deleter() {
  std::unique_ptr<int, mine::Deleter> a;
  sinkD(static_cast<std::unique_ptr<int, mine::Deleter> &&>(a));
}

// CHECK-LABEL: cir.func{{.*}} @_Z4sptrv()
// OFF: cir.call @_ZNSt6__ndk110shared_ptrIiED1Ev(%0)
// STD-NOT: cir.call @_ZNSt6__ndk110shared_ptrIiED1Ev(%0)
// CHECK: cir.return
void sptr() {
  std::shared_ptr<int> a;
  sinkS(static_cast<std::shared_ptr<int> &&>(a));
}

// CHECK-LABEL: cir.func{{.*}} @_Z4wptrv()
// OFF: cir.call @_ZNSt6__ndk18weak_ptrIiED1Ev(%0)
// STD-NOT: cir.call @_ZNSt6__ndk18weak_ptrIiED1Ev(%0)
// CHECK: cir.return
void wptr() {
  std::weak_ptr<int> a;
  sinkW(static_cast<std::weak_ptr<int> &&>(a));
}

// CHECK-LABEL: cir.func{{.*}} @_Z3vecv()
// CHECK: cir.call @_ZNSt6__ndk16vectorIiED1Ev(%0)
void vec() {
  std::vector<int> a;
  sinkV(static_cast<std::vector<int> &&>(a));
}

// CHECK-LABEL: cir.func{{.*}} @_Z5otherv()
// CHECK: cir.call @_ZN4mine10unique_ptrIiED1Ev(%0)
void other() {
  mine::unique_ptr<int> a;
  sinkM(static_cast<mine::unique_ptr<int> &&>(a));
}
