// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -fclangir \
// RUN:   -fclangir-refcount-opt -emit-cir %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -fclangir \
// RUN:   -fclangir-fat-objects -emit-cir %s -o - | FileCheck %s
// RUN: %clang_cc1 -triple aarch64-unknown-linux-android -std=c++17 -fclangir \
// RUN:   -emit-cir %s -o - | FileCheck %s --check-prefix=NONE

// CIRGen puts on each function, declarations included, what cir-refcount-opt
// needs to know about it as a callee (#cir.refcounted_member): its refcounted
// family and role, plus the statistics-only census bits and label. Only when
// refcount-opt or fat objects are on.
// NONE-NOT: refcounted_member

// std::shared_ptr, in an inline namespace as in libc++.
// CHECK-DAG: @_ZNSt3__110shared_ptrI3ObjEC2ERKS2_({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, copy, census = std>
// CHECK-DAG: @_ZNSt3__110shared_ptrI3ObjEC2EOS2_({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, move, census = std>
// CHECK-DAG: @_ZNSt3__110shared_ptrI3ObjED2Ev({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, destroy, census = std>
// CHECK-DAG: @_ZNKSt3__110shared_ptrI3ObjE3getEv({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, observer, census = std>
// CHECK-DAG: @_ZNKSt3__110shared_ptrI3ObjEdeEv({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, observer, census = std>
// CHECK-DAG: @_ZNKSt3__110shared_ptrI3ObjEptEv({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, observer, census = std>
// CHECK-DAG: @_ZNKSt3__110shared_ptrI3ObjEcvbEv({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, observer, census = std>
// A declaration only. It reads the number of owners, which removing a copy
// changes, so it is not a plain observer.
// CHECK-DAG: @_ZNKSt3__110shared_ptrI3ObjE9use_countEv({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, count_observer, census = std>
// Not const, so not an observer.
// CHECK-DAG: @_ZNSt3__110shared_ptrI3ObjE5resetEv({{.*}}cir.refcounted_member = #cir.refcounted_member<none, none, census = std>
// The owner's assignment operators, for the aggregate phase.
// CHECK-DAG: @_ZNSt3__110shared_ptrI3ObjEaSERKS2_({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, copy_assign, census = std>
// CHECK-DAG: @_ZNSt3__110shared_ptrI3ObjEaSEOS2_({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, move_assign, census = std>
// std::basic_string's destructor and operator delete, which the aggregate
// phase may run while a member borrows.
// CHECK-DAG: @_ZNSt3__112basic_stringIcED2Ev({{.*}}cir.refcounted_member = #cir.refcounted_member<none, pure_destroy, census = std|owning_container>
// CHECK-DAG: @_ZdlPvm({{.*}}cir.refcounted_member = #cir.refcounted_member<none, deallocate>
// CHECK-DAG: @_ZdaPv({{.*}}cir.refcounted_member = #cir.refcounted_member<none, deallocate>
// A control block's destructor releases a reference too.
// CHECK-DAG: @_ZNSt3__120__shared_ptr_emplaceI3ObjED2Ev({{.*}}cir.refcounted_member = #cir.refcounted_member<shared_ptr, destroy, census = std>

// An element-inserting member of a std owning container consumes an element
// taken by rvalue reference, not one taken by const reference.
// CHECK-DAG: @_ZNSt3__16vectorINS_10shared_ptrI3ObjEEE9push_backEOS3_({{.*}}cir.refcounted_member = #cir.refcounted_member<none, consume_sink, census = std|owning_container|sink_method|container_entry, label = "vector::push_back">
// CHECK-DAG: @_ZNSt3__16vectorINS_10shared_ptrI3ObjEEE9push_backERKS3_({{.*}}cir.refcounted_member = #cir.refcounted_member<none, none, census = std|owning_container|sink_method|container_entry, label = "vector::push_back">

// A shared_ptr outside std is not std::shared_ptr; its copy constructor only
// feeds the census of unregistered pointer-like types.
// CHECK-DAG: @_ZN2ns10shared_ptrI3ObjEC2ERKS2_({{.*}}cir.refcounted_member = #cir.refcounted_member<none, none, census = unregistered_pointer_like, label = "shared_ptr">
// CHECK-DAG: @_ZN2ns18IntrusiveRefCntPtrI3ObjEC2ERKS2_({{.*}}cir.refcounted_member = #cir.refcounted_member<intrusive_ref_cnt_ptr, copy>
// CHECK-DAG: @_ZN2ns18IntrusiveRefCntPtrI3ObjED2Ev({{.*}}cir.refcounted_member = #cir.refcounted_member<intrusive_ref_cnt_ptr, destroy>
// A census-only container entry point in another namespace.
// CHECK-DAG: @_ZN2ns10F14FastMapIiE6insertERKi({{.*}}cir.refcounted_member = #cir.refcounted_member<none, none, census = container_entry, label = "F14FastMap::insert">

namespace std {
inline namespace __1 {
template <class T> class shared_ptr {
  T *p;
  long *c;

public:
  explicit shared_ptr(T *x);
  shared_ptr(const shared_ptr &o) : p(o.p), c(o.c) { ++*c; }
  shared_ptr(shared_ptr &&o) : p(o.p), c(o.c) { o.p = nullptr; o.c = nullptr; }
  ~shared_ptr() { if (c && --*c == 0) delete p; }
  T *get() const { return p; }
  long use_count() const;
  T &operator*() const { return *p; }
  T *operator->() const { return p; }
  explicit operator bool() const { return p; }
  void reset() { p = nullptr; }
  shared_ptr &operator=(const shared_ptr &o) { p = o.p; c = o.c; return *this; }
  shared_ptr &operator=(shared_ptr &&o) { p = o.p; c = o.c; return *this; }
};
template <class C> class basic_string {
  C *d;

public:
  basic_string();
  ~basic_string() { delete[] d; }
};
template <class T> struct __shared_ptr_emplace {
  virtual ~__shared_ptr_emplace() {}
};
template <class T> class vector {
public:
  void push_back(const T &);
  void push_back(T &&);
};
} // namespace __1
} // namespace std

namespace ns {
template <class T> class shared_ptr {
  T *p;

public:
  shared_ptr(const shared_ptr &o) : p(o.p) {}
  ~shared_ptr() {}
  T *operator->() const { return p; }
};
template <class T> class IntrusiveRefCntPtr {
  T *p;

public:
  IntrusiveRefCntPtr(const IntrusiveRefCntPtr &o) : p(o.p) {}
  ~IntrusiveRefCntPtr() {}
};
template <class K> class F14FastMap {
public:
  void insert(const K &);
};
} // namespace ns

struct Obj { int v; };

int useStd(const std::shared_ptr<Obj> &p, std::vector<std::shared_ptr<Obj>> &v) {
  std::shared_ptr<Obj> a = p;
  std::shared_ptr<Obj> b = static_cast<std::shared_ptr<Obj> &&>(a);
  v.push_back(b);
  v.push_back(static_cast<std::shared_ptr<Obj> &&>(b));
  long n = p.use_count();
  if (p)
    n += (*p).v + p->v + (p.get() != nullptr);
  b.reset();
  a = p;
  a = static_cast<std::shared_ptr<Obj> &&>(b);
  std::__shared_ptr_emplace<Obj> e;
  std::basic_string<char> str;
  return n;
}

int useOther(const ns::shared_ptr<Obj> &p, const ns::IntrusiveRefCntPtr<Obj> &q,
             ns::F14FastMap<int> &m) {
  ns::shared_ptr<Obj> a = p;
  ns::IntrusiveRefCntPtr<Obj> b = q;
  m.insert(1);
  return a->v;
}
