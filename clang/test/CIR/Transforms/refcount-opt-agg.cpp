// cir-refcount-opt's aggregate phase (-fclangir-refcount-opt-agg): shared_ptr
// members of a local aggregate borrow their
// source on paths that discard the aggregate, and are upgraded to owned
// references where the aggregate is moved into a longer-lived owner.
//
// The shared_ptr below mirrors libc++'s ABI v2 one: [[clang::trivial_abi]], so
// a by-value argument is destroyed by the callee, and noexcept copy, move and
// destructor.
//
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt-agg \
// RUN:   -fclangir-emit-pass-remarks -clangir-verify-diagnostics \
// RUN:   -clangir-verify-diagnostics-only-expected -emit-cir %s -o %t.cir
// RUN: FileCheck --input-file=%t.cir %s
//
// Off by default: without the flag the copies stay where they are.
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -emit-cir %s -o %t.off.cir
// RUN: FileCheck --input-file=%t.off.cir %s --check-prefix=OFF
//
// Lowered: the discarding path of the loop has no refcount update left.
// RUN: %clang_cc1 -triple aarch64-none-linux-android30 -std=c++17 -fclangir \
// RUN:   -fexceptions -fcxx-exceptions -O2 -fclangir-refcount-opt-agg \
// RUN:   -emit-llvm %s -o - | FileCheck %s --check-prefix=LLVM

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
    shared_ptr(static_cast<shared_ptr &&>(o)).swap(*this);
    return *this;
  }
  shared_ptr &operator=(const shared_ptr &o) noexcept {
    shared_ptr(o).swap(*this);
    return *this;
  }
  void swap(shared_ptr &o) noexcept {
    T *p = _p;
    _p = o._p;
    o._p = p;
    _Cnt *c = _c;
    _c = o._c;
    o._c = c;
  }
  ~shared_ptr() noexcept {
    if (_c && --_c->strong == 0) {
      delete _p;
      delete _c;
    }
  }
  T *operator->() const { return _p; }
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

// The GraphStore shape: the constructor copies the scope by const reference
// and takes the description by value.
struct Field {
  Field() : _proxy(nullptr) {}
  Field(const Proxy *proxy, const std::shared_ptr<Scope> &scope,
        std::shared_ptr<Desc> desc)
      : _proxy(proxy), _desc(std::move(desc)), _scope(scope) {}
  bool isSet() const { return _proxy != nullptr && _proxy->isSet(); }
  const Proxy *_proxy;
  std::shared_ptr<Desc> _desc;
  std::shared_ptr<Scope> _scope;
};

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
    Field field(lookup(*fd.get()), _scope, fd); // expected-remark {{[CIR-PASS:cir-refcount-opt] aggregate: local aggregate 'field': 2 shared_ptr member copies borrow; 2 member destructors erased; owned copies made at 1 upgrade points}}
    if (field.isSet()) {
      _field = std::move(field);
      return;
    }
  }
}

// CHECK-LABEL: cir.func {{.*}}@_ZN4Iter11skipForwardEv
// CHECK: cir.for
// Both construction copies are bitwise borrows now.
// CHECK-NOT: cir.call @_ZNSt10shared_ptrI{{.*}}C1ERKS
// CHECK: %[[FIELD:.*]] = cir.alloca !rec_Field
// CHECK-NOT: cir.call @_ZNSt10shared_ptrI{{.*}}C1ERKS
// CHECK: cir.call @_ZNSt10shared_ptrI4DescEC1EOS1_
// CHECK-NOT: cir.call @_ZNSt10shared_ptrI{{.*}}C1ERKS
// CHECK: cir.cleanup.scope {
// The keeping path takes its own references right before it publishes them.
// CHECK: cir.if
// CHECK: cir.call @_ZNSt10shared_ptrI4DescEC1ERKS1_
// CHECK: cir.call @_ZNSt10shared_ptrI5ScopeEC1ERKS1_
// CHECK: cir.call @_ZNSt10shared_ptrI4DescEaSEOS1_
// CHECK: cir.call @_ZNSt10shared_ptrI5ScopeEaSEOS1_
// CHECK: cir.return
// Inlining isSet() left nothing in the scope that can throw, so its cleanup
// is unreachable; the walk leaves it alone.
// CHECK: } cleanup {
// CHECK: cir.call @_ZNSt10shared_ptrI5ScopeED1Ev
// CHECK: cir.call @_ZNSt10shared_ptrI4DescED1Ev
// CHECK: cir.yield
// CHECK-NEXT: }
// The discarding path no longer destroys the borrowed members.
// CHECK-NOT: cir.call @_ZNSt10shared_ptrI{{.*}}D1Ev
// CHECK: } step {

// OFF-LABEL: cir.func {{.*}}@_ZN4Iter11skipForwardEv
// OFF: cir.call @_ZNSt10shared_ptrI4DescEC1ERKS1_
// OFF: cir.call @_ZN5FieldC1EPK5ProxyRKSt10shared_ptrI5ScopeES3_I4DescE

// LLVM-LABEL: define {{.*}}@_ZN4Iter11skipForwardEv
// LLVM: call {{.*}}@_Z6lookupRK4Desc
// LLVM-NEXT: %[[NULL:.*]] = icmp eq ptr %{{.*}}, null
// LLVM-NEXT: br i1 %[[NULL]], label %[[NEXT:.*]], label %{{.*}}
// LLVM: [[NEXT]]:
// LLVM-NOT: add nsw i32 %{{.*}}, {{-?}}1
// LLVM: br {{.*}}label %{{.*}}

// The trivial-ABI by-value parameter: the caller's copy is consumed by the
// constructor, which moves it into the member.
struct Holder {
  explicit Holder(std::shared_ptr<Desc> d) : _d(std::move(d)) {}
  std::shared_ptr<Desc> _d;
};
struct Sink {
  Holder _h{std::shared_ptr<Desc>()};
};

void byValue(Sink &s, const std::shared_ptr<Desc> &src, bool keep) {
  Holder h(src); // expected-remark {{[CIR-PASS:cir-refcount-opt] aggregate: local aggregate 'h': 1 shared_ptr member copies borrow; 1 member destructors erased; owned copies made at 1 upgrade points}}
  if (keep)
    s._h = std::move(h);
}

// CHECK-LABEL: cir.func {{.*}}@_Z7byValueR4SinkRKSt10shared_ptrI4DescEb
// CHECK-NOT: cir.call @_ZNSt10shared_ptrI4DescEC1ERKS1_
// CHECK: cir.if
// CHECK: cir.call @_ZNSt10shared_ptrI4DescEC1ERKS1_
// CHECK: cir.call @_ZNSt10shared_ptrI4DescEaSEOS1_
// CHECK: }
// CHECK-NOT: cir.call @_ZNSt10shared_ptrI4DescED1Ev
// CHECK: cir.return

// Negative: the aggregate escapes to a call whose body is not visible.
void observe(const Field &f);
void escapes(Iter &it, const Proxy *p, const std::shared_ptr<Desc> &d) {
  Field field(p, it._scope, d);
  observe(field); // expected-remark {{local aggregate 'field': call '_Z7observeRK5Field' cannot be inlined (declaration only)}}
}

// Negative: the source is reassigned while the member borrows it, so the
// member is upgraded before the assignment and nothing is left to remove.
void sourceModified(Iter &it, const Proxy *p, std::shared_ptr<Desc> d,
                    const std::shared_ptr<Desc> &other) {
  std::shared_ptr<Scope> scope;
  Field field(p, scope, d);
  d = other; // expected-remark {{local aggregate 'field': no path destroys the aggregate while its members are borrowed (upgraded before cir.call to '_ZNSt10shared_ptrI4DescEaSERKS1_')}}
  if (field.isSet())
    it._field = std::move(field);
}

// CHECK-LABEL: cir.func {{.*}}@_Z14sourceModified
// CHECK: cir.call @_ZNSt10shared_ptrI4DescEC1ERKS1_
// CHECK: cir.call @_ZN5FieldC1EPK5ProxyRKSt10shared_ptrI5ScopeES3_I4DescE

// Negative: an unknown call between construction and the test could release
// the source.
void unknown();
void opaqueCall(Iter &it, const Proxy *p, const std::shared_ptr<Desc> &d) {
  Field field(p, it._scope, d);
  unknown(); // expected-remark {{local aggregate 'field': no path destroys the aggregate while its members are borrowed (upgraded before cir.call to '_Z7unknownv')}}
  if (field.isSet())
    it._field = std::move(field);
}

// Negative: the member is read on the discarding path by a call that cannot
// be inlined.
void consume(const std::shared_ptr<Desc> &d);
void memberRead(Iter &it, const Proxy *p, const std::shared_ptr<Desc> &d) {
  Field field(p, it._scope, d);
  if (field.isSet())
    it._field = std::move(field);
  else
    consume(field._desc); // expected-remark {{local aggregate 'field': call '_Z7consumeRKSt10shared_ptrI4DescE' cannot be inlined (declaration only)}}
}

// Negative, exception path: a throwing unknown call while the members are
// borrowed upgrades them first, so the cleanup that destroys the aggregate
// when it throws still releases owned references.
bool check(const Proxy *p);
void throwing(Iter &it, const Proxy *p, const std::shared_ptr<Desc> &d) {
  Field field(p, it._scope, d);
  if (check(field._proxy)) // expected-remark {{local aggregate 'field': no path destroys the aggregate while its members are borrowed (upgraded before cir.call to '_Z5checkPK5Proxy')}}
    it._field = std::move(field);
}

// CHECK-LABEL: cir.func {{.*}}@_Z8throwing
// CHECK: cir.call @_ZNSt10shared_ptrI4DescEC1ERKS1_
// CHECK: cir.call exception @_Z5checkPK5Proxy
// CHECK: } cleanup {
// CHECK: cir.call @_ZN5FieldD1Ev
