// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 \
// RUN:   -fclangir -fclangir-dead-moved-from-dtor -emit-cir \
// RUN:   -clangir-verify-diagnostics %s -o /dev/null
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 \
// RUN:   -fclangir -fclangir-dead-moved-from-dtor -emit-cir %s -o - \
// RUN:   | FileCheck %s
//
// dead-moved-from-dtor recognizes types STRUCTURALLY, not by name.
//
// The eligibility test is on the `cxx_special_member` attribute of the callees
// -- a CXXCtorAttr with CtorKind::Move for the source, a CXXDtorAttr of the
// same record type for the destructor -- plus the alloca-root, use-ordering and
// dominance conditions, plus the moved-from-state proof. There is no list of recognized library types, and no `std::` namespace
// check anywhere on the path. The one name-based test in the pass (`_ZSt` /
// `_ZNSt` in identityForwardArgIndex) gates the std::move/forward/addressof
// *forwarding-call walk*, not type eligibility.
//
// This test pins that property with types that carry no std:: heritage at all,
// so a future change cannot narrow the pass into a curated type list without a
// visible test failure. The fixtures mirror the shapes of folly's containers
// (fbstring, fbvector, small_vector, F14, Optional, Expected, Try, Function),
// which is the population the question was originally asked about.
//
// That proof is why every fixture below carries an inline move constructor
// that clears the source and an inline destructor whose one side effect is
// guarded by that null test. That is the *shape* the pass now requires; it is
// still not a *name* the pass requires, which is the point of this file. A
// declaration-only move constructor -- what these fixtures had before the proof --
// is now rejected as DmdtMoveCtorNotVisible, because the moved-from state is
// genuinely unknowable from this translation unit.

namespace std {
template <typename T> struct remove_reference {
  typedef T type;
};
template <typename T> struct remove_reference<T &> {
  typedef T type;
};
template <typename T> struct remove_reference<T &&> {
  typedef T type;
};
template <typename T> typename remove_reference<T>::type &&move(T &&t) noexcept;
} // namespace std

namespace folly {

struct fbstring {
  fbstring() {}
  fbstring(fbstring &&o) noexcept : heap_(o.heap_) { o.heap_ = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~fbstring() { if (heap_) delete heap_; }
  char storage[24];
  char *heap_;
};

template <typename T> struct fbvector {
  fbvector() {}
  fbvector(fbvector &&o) noexcept : b_(o.b_) { o.b_ = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~fbvector() { if (b_) delete b_; }
  T *b_, *e_, *z_;
};

template <typename T, unsigned N> struct small_vector {
  small_vector() {}
  small_vector(small_vector &&o) noexcept : heap_(o.heap_) { o.heap_ = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~small_vector() { if (heap_) delete heap_; }
  unsigned char inlineStorage[sizeof(T) * N];
  unsigned size_;
  T *heap_;
};

template <typename K, typename V> struct F14FastMap {
  F14FastMap() {}
  F14FastMap(F14FastMap &&o) noexcept : chunks_(o.chunks_) {
    o.chunks_ = nullptr;
  } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~F14FastMap() { if (chunks_) delete chunks_; }
  V *chunks_;
  unsigned long size_;
};

template <typename T> struct Optional {
  Optional() {}
  Optional(Optional &&o) noexcept : value_(o.value_) { o.value_ = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Optional() { if (value_) delete value_; }
  bool has_;
  T *value_;
};

template <typename T, typename E> struct Expected {
  Expected() {}
  Expected(Expected &&o) noexcept : v_(o.v_) { o.v_ = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Expected() { if (v_) delete v_; }
  T *v_;
  int which_;
};

template <typename T> struct Try {
  Try() {}
  Try(Try &&o) noexcept : value_(o.value_) { o.value_ = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Try() { if (value_) delete value_; }
  int contains_;
  T *value_;
};

template <typename Sig> struct Function;
template <typename R, typename... A> struct Function<R(A...)> {
  Function() {}
  Function(Function &&o) noexcept : data_(o.data_) { o.data_ = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Function() { if (data_) delete data_; }
  char *data_;
  void *call_;
};

} // namespace folly

void sink_fbstring(folly::fbstring);
void sink_fbvector(folly::fbvector<int>);
void sink_small_vector(folly::small_vector<int, 4>);
void sink_f14(folly::F14FastMap<int, int>);
void sink_optional(folly::Optional<int>);
void sink_expected(folly::Expected<int, int>);
void sink_try(folly::Try<int>);
void sink_function(folly::Function<void()>);

// =====================================================================
// Every folly-shaped type below fires, exactly as a std:: one would.
//
// Each function starts with two destructor calls -- one for the by-value
// argument temporary, one for the moved-from source local -- and the pass
// deletes the second. So each CHECK-LABEL block must contain exactly one
// remaining call: CHECK matches it, CHECK-NOT rules out a second.
// =====================================================================

void test_fbstring() {
  // CHECK-LABEL: cir.func {{.*}}@_Z13test_fbstringv
  // CHECK: cir.call @_ZN5folly8fbstringD1Ev
  // CHECK-NOT: cir.call @_ZN5folly8fbstringD1Ev
  folly::fbstring s;
  sink_fbstring(std::move(s));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

void test_fbvector() {
  // CHECK-LABEL: cir.func {{.*}}@_Z13test_fbvectorv
  // CHECK: cir.call @_ZN5folly8fbvectorIiED1Ev
  // CHECK-NOT: cir.call @_ZN5folly8fbvectorIiED1Ev
  folly::fbvector<int> v;
  sink_fbvector(std::move(v));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

void test_small_vector() {
  // CHECK-LABEL: cir.func {{.*}}@_Z17test_small_vectorv
  // CHECK: cir.call @_ZN5folly12small_vectorIiLj4EED1Ev
  // CHECK-NOT: cir.call @_ZN5folly12small_vectorIiLj4EED1Ev
  folly::small_vector<int, 4> v;
  sink_small_vector(std::move(v));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

void test_f14() {
  // CHECK-LABEL: cir.func {{.*}}@_Z8test_f14v
  // CHECK: cir.call @_ZN5folly10F14FastMapIiiED1Ev
  // CHECK-NOT: cir.call @_ZN5folly10F14FastMapIiiED1Ev
  folly::F14FastMap<int, int> m;
  sink_f14(std::move(m));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

void test_optional() {
  // CHECK-LABEL: cir.func {{.*}}@_Z13test_optionalv
  // CHECK: cir.call @_ZN5folly8OptionalIiED1Ev
  // CHECK-NOT: cir.call @_ZN5folly8OptionalIiED1Ev
  folly::Optional<int> o;
  sink_optional(std::move(o));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

void test_expected() {
  // CHECK-LABEL: cir.func {{.*}}@_Z13test_expectedv
  // CHECK: cir.call @_ZN5folly8ExpectedIiiED1Ev
  // CHECK-NOT: cir.call @_ZN5folly8ExpectedIiiED1Ev
  folly::Expected<int, int> e;
  sink_expected(std::move(e));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

void test_try() {
  // CHECK-LABEL: cir.func {{.*}}@_Z8test_tryv
  // CHECK: cir.call @_ZN5folly3TryIiED1Ev
  // CHECK-NOT: cir.call @_ZN5folly3TryIiED1Ev
  folly::Try<int> t;
  sink_try(std::move(t));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

void test_function() {
  // CHECK-LABEL: cir.func {{.*}}@_Z13test_functionv
  // CHECK: cir.call @_ZN5folly8FunctionIFvvEED1Ev
  // CHECK-NOT: cir.call @_ZN5folly8FunctionIFvvEED1Ev
  folly::Function<void()> f;
  sink_function(std::move(f));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}

// A type in no library namespace at all, to make the point unambiguous: the
// pass never looks at the name.
namespace myapp {
struct Widget {
  Widget() {}
  Widget(Widget &&o) noexcept : data(o.data) { o.data = nullptr; } // expected-remark {{dead-moved-from-dtor: rejected: move source is a loaded reference}}
  ~Widget() { if (data) delete data; }
  int *data;
};
} // namespace myapp

void sink_widget(myapp::Widget);

void test_user_type() {
  // CHECK-LABEL: cir.func {{.*}}@_Z14test_user_typev
  // CHECK: cir.call @_ZN5myapp6WidgetD1Ev
  // CHECK-NOT: cir.call @_ZN5myapp6WidgetD1Ev
  myapp::Widget w;
  sink_widget(std::move(w));
} // expected-remark {{[CIR-PASS:cir-dead-moved-from-dtor] eliminated dead moved-from destructor}}
