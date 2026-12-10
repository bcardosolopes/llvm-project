// A constructor or assignment whose body is not in the module may keep the
// address of its object or of an argument, such as a copy's source, so the
// points-to analysis takes that object to escape, unless CIRGen gave it a
// library role (cir.keeps_no_address). The role comes only from the library's
// own files, by their real path: std from the directory of the libc++
// `__config` that the compile reads and that defines `_LIBCPP_VERSION`. A
// file system overlay removes every role, and a file named `__config` that
// does not define `_LIBCPP_VERSION` is not libc++'s. A program's own
// specialization of a std template and a file that only claims a library path
// (a line marker, a directory of its own named `c++/v1`, or a symlink inside
// libc++'s tree to its own file) have no role.
// - trusted outright: the std exception hierarchy and std::exception_ptr;
// - trusted when every type argument is trusted (a scalar, enum, pointer,
//   reference or trusted class): std class templates; a smart pointer holds
//   its first argument by pointer, so it is not checked;
// - never: a type-erasing wrapper such as std::function, or anything else.
// A refused copy gets a remark naming its class, and dead-moved-from-dtor
// keeps the destructor of a source that escaped this way. Without the pass,
// each function below destroys `b`, `c` on its normal and exception paths and
// `a` on both: five calls. The pass erases `a`'s on the normal path.
//
// The compile runs in a copy of Inputs/dmdt-roles/repo. A run with an empty
// file system overlay gives no role at all.
// RUN: rm -rf %t && mkdir -p %t && cp -RL %S/Inputs/dmdt-roles/repo %t/repo
// RUN: ln -s %t/repo/user/linked.h %t/repo/libcxx/include/dmdt_roles_link.h
// RUN: echo '{"version": 0, "roots": []}' > %t/overlay.yaml
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 \
// RUN:   -std=c++17 -fclangir -fexceptions -fcxx-exceptions -Oz \
// RUN:   -fclangir-dead-moved-from-dtor \
// RUN:   -isystem %t/repo/libcxx/include -isystem %t/repo/user/c++/v1 \
// RUN:   -I %t/repo/user \
// RUN:   -Rpass-missed=cir-dead-moved-from-dtor -emit-cir %s -o %t.cir 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK --implicit-check-not="may keep the address"
// RUN: FileCheck --input-file=%t.cir %s
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 \
// RUN:   -std=c++17 -fclangir -fexceptions -fcxx-exceptions -Oz \
// RUN:   -fclangir-dead-moved-from-dtor -ivfsoverlay %t/overlay.yaml \
// RUN:   -isystem %t/repo/libcxx/include -isystem %t/repo/user/c++/v1 \
// RUN:   -I %t/repo/user \
// RUN:   -Rpass-missed=cir-dead-moved-from-dtor -emit-cir %s -o /dev/null 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OVERLAY

void drop(int *);

// A user class whose copy constructor has no body here: it may keep `&o`.
struct User {
  User();
  User(const User &o);
  int v;
};

// The same holder shape everywhere: the copy constructor is declared only,
// the move empties its source, and the destructor does nothing once empty.
#define HOLDER(NAME)                                                           \
  int *p;                                                                      \
  NAME();                                                                      \
  NAME(const NAME &);                                                          \
  NAME(NAME &&o) : p(o.p) { o.p = nullptr; }                                   \
  ~NAME() {                                                                    \
    if (p)                                                                     \
      drop(p);                                                                 \
  }

// A program's own file named `__config` does not move the libc++ root.
#include "fakecfg/__config"
#include <dmdt_roles_std.h>

#define COMMA ,
#define MOVES(T)                                                               \
  T a;                                                                         \
  T c(a);                                                                      \
  T b(std::move(a));

// OVERLAY: remark: a constructor or assignment of 'std::__1::runtime_error' may keep the address
// Trusted: the moved-from destructor goes away.
// CHECK-LABEL: cir.func {{.*}}@_Z12runtimeErrorv(
// CHECK-COUNT-4: cir.call @_ZNSt3__113runtime_errorD1Ev(
// CHECK-NOT: cir.call @_ZNSt3__113runtime_errorD1Ev(
// CHECK: cir.return
void runtimeError() { MOVES(std::runtime_error) }

// CHECK-LABEL: cir.func {{.*}}@_Z10pairIntIntv(
// CHECK-COUNT-4: cir.call @_ZNSt3__14pairIiiED1Ev(
// CHECK-NOT: cir.call @_ZNSt3__14pairIiiED1Ev(
// CHECK: cir.return
void pairIntInt() { MOVES(std::pair<int COMMA int>) }

// Refused: a template argument whose copy may keep its source's address, a
// type-erasing wrapper, a class with no role.
// REMARK-DAG: remark: a constructor or assignment of 'std::__1::pair<User, int>' may keep the address
// CHECK-LABEL: cir.func {{.*}}@_Z11pairUserIntv(
// CHECK-COUNT-5: cir.call @_ZNSt3__14pairI4UseriED1Ev(
// CHECK: cir.return
void pairUserInt() { MOVES(std::pair<User COMMA int>) }

// REMARK-DAG: remark: a constructor or assignment of 'std::__1::optional<User>' may keep the address
// CHECK-LABEL: cir.func {{.*}}@_Z12optionalUserv(
// CHECK-COUNT-5: cir.call @_ZNSt3__18optionalI4UserED1Ev(
// CHECK: cir.return
void optionalUser() { MOVES(std::optional<User>) }

// REMARK-DAG: remark: a constructor or assignment of 'std::__1::function<void ()>' may keep the address
// CHECK-LABEL: cir.func {{.*}}@_Z8functionv(
// CHECK-COUNT-5: cir.call @_ZNSt3__18functionIFvvEED1Ev(
// CHECK: cir.return
void function() { MOVES(std::function<void()>) }

// A program's own partial specialization of a std template is not the
// library, even with only trusted arguments.
struct Evil {};
namespace std {
inline namespace __1 {
template <class T> struct pair<T, Evil *> {
  HOLDER(pair)
};
} // namespace __1
} // namespace std
// REMARK-DAG: remark: a constructor or assignment of 'std::__1::pair<int, Evil *>' may keep the address
// CHECK-LABEL: cir.func {{.*}}@_Z14pairIntEvilPtrv(
// CHECK-COUNT-5: cir.call @_ZNSt3__14pairIiP4EvilED1Ev(
// CHECK: cir.return
void pairIntEvilPtr() { MOVES(std::pair<int COMMA Evil *>) }

// Files that only claim a library path: a line marker with the system flag,
// a system header in a directory of its own named `c++/v1`, and a symlink in
// libc++'s tree to its own file.
struct MarkerArg {};
# 1 "libcxx/include/dmdt_claimed.h" 1 3
namespace std {
inline namespace __1 {
template <class T> struct pair<T, MarkerArg *> {
  HOLDER(pair)
};
} // namespace __1
} // namespace std
# 900 "dead-moved-from-dtor-special-member-roles.cpp" 2
// REMARK-DAG: remark: a constructor or assignment of 'std::__1::pair<int, MarkerArg *>' may keep the address
// CHECK-LABEL: cir.func {{.*}}@_Z10markerPairv(
// CHECK-COUNT-5: cir.call @_ZNSt3__14pairIiP9MarkerArgED1Ev(
// CHECK: cir.return
void markerPair() { MOVES(std::pair<int COMMA MarkerArg *>) }

#include <dmdt_roles_user_pair.h>
// REMARK-DAG: remark: a constructor or assignment of 'std::__1::pair<int, SystemPairArg *>' may keep the address
// CHECK-LABEL: cir.func {{.*}}@_Z10systemPairv(
// CHECK-COUNT-5: cir.call @_ZNSt3__14pairIiP13SystemPairArgED1Ev(
// CHECK: cir.return
void systemPair() { MOVES(std::pair<int COMMA SystemPairArg *>) }

#include <dmdt_roles_link.h>
// REMARK-DAG: remark: a constructor or assignment of 'std::__1::pair<int, LinkedArg *>' may keep the address
// CHECK-LABEL: cir.func {{.*}}@_Z10linkedPairv(
// CHECK-COUNT-5: cir.call @_ZNSt3__14pairIiP9LinkedArgED1Ev(
// CHECK: cir.return
void linkedPair() { MOVES(std::pair<int COMMA LinkedArg *>) }


// A factory of a class with a role and no body here is trusted only when the
// library declares it: a program's own factory may keep the address of the
// object it builds in the caller's slot.
std::pair<int, int> userMakePair();
#define FACTORY_MOVES(T, MAKE)                                                 \
  T a = MAKE();                                                                \
  T c(a);                                                                      \
  T b(std::move(a));
// CHECK-LABEL: cir.func {{.*}}@_Z11libraryMakev(
// CHECK-COUNT-4: cir.call @_ZNSt3__14pairIiiED1Ev(
// CHECK-NOT: cir.call @_ZNSt3__14pairIiiED1Ev(
// CHECK: cir.return
void libraryMake() {
  FACTORY_MOVES(std::pair<int COMMA int>, std::library_make_pair)
}
// CHECK-LABEL: cir.func {{.*}}@_Z8userMakev(
// CHECK-COUNT-5: cir.call @_ZNSt3__14pairIiiED1Ev(
// CHECK: cir.return
void userMake() { FACTORY_MOVES(std::pair<int COMMA int>, userMakePair) }
struct Registry {
  HOLDER(Registry)
};
// REMARK-DAG: remark: a constructor or assignment of 'Registry' may keep the address
// CHECK-LABEL: cir.func {{.*}}@_Z8registryv(
// CHECK-COUNT-5: cir.call @_ZN8RegistryD1Ev(
// CHECK: cir.return
void registry() { MOVES(Registry) }

// A closure's special members are implicit and in the module; the pair it
// copies has a role, so nothing is refused.
// CHECK-LABEL: cir.func {{.*}}@_Z7closurev(
// CHECK: cir.return
void closure() {
  auto l = [v = std::pair<int, int>()] { return v.first; };
  auto l2 = l;
  (void)l2();
}
