// cir-refcount-opt's aggregate phase on cir-link's merged module: the aggregate's
// constructor is defined in another translation unit, as Tree::Field's is for
// GraphStore's iterator. a.o alone cannot see it; linked with b.o the pass
// inlines it and the shared_ptr member copies become borrows. Fat objects
// carry no AST: the pass reads the cir.refcounted_member attributes they do
// carry.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -std=c++17 -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/a.cpp -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -std=c++17 -fclangir \
// RUN:   -fclangir-fat-objects -O1 -c %t/b.cpp -o %t/b.o
//
// RUN: cir-link %t/a.o -o %t/alone.cir \
// RUN:   --passes='builtin.module(cir-refcount-opt{aggregates=true emit-missed-remarks=true})' 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ALONE
// ALONE: a.cpp:[[#CALL:]]:{{[0-9]+}}: remark: [CIR-PASS-MISSED:cir-refcount-opt] aggregate passed to a call that cannot be inlined at local aggregate 'field': call '_ZN5FieldC1EPK5ProxyRKSt10shared_ptrI5ScopeES3_I4DescE' cannot be inlined (declaration only)
//
// RUN: cir-link %t/a.o %t/b.o -o %t/linked.cir --emit-bytecode=false \
// RUN:   --passes='builtin.module(cir-refcount-opt{aggregates=true emit-missed-remarks=true})' \
// RUN:   --pass-remarks-output=%t/linked.remarks
// RUN: FileCheck %s --check-prefix=LINKED --input-file=%t/linked.remarks
// RUN: FileCheck %s --check-prefix=IR --input-file=%t/linked.cir
// LINKED: a.cpp:{{[0-9]+}}:{{[0-9]+}}: remark: [CIR-PASS:cir-refcount-opt] aggregate: local aggregate 'field': 2 shared_ptr member copies borrow; 2 member destructors erased; owned copies made at 1 upgrade points
//
// The copies happen only on the path that keeps the field.
// IR-LABEL: cir.func {{.*}}@_ZN4Iter11skipForwardEv(
// IR-NOT: cir.call @_ZNSt10shared_ptrI{{.*}}C2ERKS
// IR: cir.if
// IR: cir.call @_ZNSt10shared_ptrI4DescEC2ERKS1_
// IR: cir.call @_ZNSt10shared_ptrI5ScopeEC2ERKS1_
// IR: cir.return

//--- shared.h
namespace std {
struct _Cnt {
  int strong;
};
template <typename T> struct __attribute__((trivial_abi)) shared_ptr {
  T *_p = nullptr;
  _Cnt *_c = nullptr;
  shared_ptr() = default;
  shared_ptr(const shared_ptr &o) noexcept : _p(o._p), _c(o._c) {
    if (_c)
      ++_c->strong;
  }
  shared_ptr(shared_ptr &&o) noexcept : _p(o._p), _c(o._c) {
    o._p = nullptr;
    o._c = nullptr;
  }
  shared_ptr &operator=(shared_ptr &&o) noexcept {
    T *p = _p;
    _Cnt *c = _c;
    _p = o._p;
    _c = o._c;
    o._p = p;
    o._c = c;
    return *this;
  }
  ~shared_ptr() noexcept {
    if (_c && --_c->strong == 0) {
      delete _p;
      delete _c;
    }
  }
  T *get() const { return _p; }
};
template <class T> T &&move(T &t) noexcept { return static_cast<T &&>(t); }
} // namespace std

struct Proxy {
  bool set;
  bool isSet() const { return set; }
};
struct Scope {
  int q;
};
struct Desc {
  int name;
};

struct Field {
  Field() : _proxy(nullptr) {}
  Field(const Proxy *proxy, const std::shared_ptr<Scope> &scope,
        std::shared_ptr<Desc> desc);
  bool isSet() const { return _proxy != nullptr && _proxy->isSet(); }
  const Proxy *_proxy;
  std::shared_ptr<Desc> _desc;
  std::shared_ptr<Scope> _scope;
};

//--- a.cpp
#include "shared.h"

const Proxy *lookup(const Desc &d);

struct Iter {
  unsigned long _curr;
  unsigned long _n;
  std::shared_ptr<Desc> *_fields;
  Field _field;
  const std::shared_ptr<Scope> _scope;
  void skipForward();
};

void Iter::skipForward() {
  for (; _curr < _n; ++_curr) {
    const auto &fd = _fields[_curr];
    Field field(lookup(*fd.get()), _scope, fd);
    if (field.isSet()) {
      _field = std::move(field);
      return;
    }
  }
}

//--- b.cpp
#include "shared.h"

Field::Field(const Proxy *proxy, const std::shared_ptr<Scope> &scope,
             std::shared_ptr<Desc> desc)
    : _proxy(proxy), _desc(std::move(desc)), _scope(scope) {}
