// RUN: split-file %s %t
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats %t/elide.cpp \
// RUN:   -o %t/elide.cir 2>&1 | FileCheck %s --check-prefix=ELIDE-STATS
// RUN: FileCheck --input-file=%t/elide.cir %s --check-prefix=ELIDE-CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats %t/load.cpp \
// RUN:   -o %t/load.cir 2>&1 | FileCheck %s --check-prefix=LOAD-STATS
// RUN: FileCheck --input-file=%t/load.cir %s --check-prefix=LOAD-CIR
// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++20 -O1 -fexceptions \
// RUN:   -fcxx-exceptions -fclangir -emit-cir -mllvm -cir-std-model-libstdcxx \
// RUN:   -mllvm -cir-std-models-audited=libc++,libstdc++ \
// RUN:   -mllvm -cir-std-containers -mllvm -cir-std-containers-stats %t/atomic.cpp \
// RUN:   -o %t/atomic.cir 2>&1 | FileCheck %s --check-prefix=ATOMIC-STATS
// RUN: FileCheck --input-file=%t/atomic.cir %s --check-prefix=ATOMIC-CIR

// Verifies that when a nested specialized helper simplifies to a strictly
// total, non-trapping, non-throwing, effect-free void function (as libstdc++
// basic_string::_M_dispose() does for short strings), FactSpecializer erases
// the call and its now-empty synthetic cir.try wrapper, enabling full
// destructor elision of short libstdc++ strings under -fexceptions. Also
// verifies a nested helper that still performs an external pointer load (which
// could fault) stays specialized and is NOT erased as a total no-op.

//--- elide.cpp
using size_t = __SIZE_TYPE__;
namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {
  allocator() noexcept = default;
  ~allocator() noexcept {}
};
inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider : Alloc {
    C *_M_p;
    _Alloc_hider(C *p) : _M_p(p) {}
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 };
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };
  bool _M_is_local() const noexcept { return _M_dataplus._M_p == _M_local_buf; }
  void _M_destroy(size_t) noexcept;
  // Intentionally non-noexcept (matching libstdc++ bits/basic_string.h:237).
  void _M_dispose() {
    if (!_M_is_local())
      _M_destroy(_M_allocated_capacity);
  }
public:
  basic_string(const C *s);
  ~basic_string() noexcept { _M_dispose(); }
  size_t size() const noexcept { return _M_string_length; }
  void reserve();
  void reserve(size_t);
};
using string = basic_string<char>;
} // namespace __cxx11
} // namespace std

size_t short_string_dtor_elided() {
  std::string s("hello");
  return s.size();
}

//--- load.cpp
using size_t = __SIZE_TYPE__;
namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {
  allocator() noexcept = default;
  ~allocator() noexcept {}
};
inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider : Alloc {
    C *_M_p;
    _Alloc_hider(C *p) : _M_p(p) {}
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 };
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };
  bool _M_is_local() const noexcept { return _M_dataplus._M_p == _M_local_buf; }
  void _M_destroy(size_t) noexcept;
  // Non-local load remains after folding !_M_is_local(): must NOT be erased.
  void _M_dispose() {
    if (!_M_is_local())
      _M_destroy(_M_allocated_capacity);
    C ch = *_M_dataplus._M_p;
    (void)ch;
  }
public:
  basic_string(const C *s);
  ~basic_string() noexcept { _M_dispose(); }
  size_t size() const noexcept { return _M_string_length; }
  void reserve();
  void reserve(size_t);
};
using string = basic_string<char>;
} // namespace __cxx11
} // namespace std

size_t neg_loading_dispose_not_erased() {
  std::string s("hello");
  return s.size();
}

//--- atomic.cpp
using size_t = __SIZE_TYPE__;
namespace std {
template <class C> struct char_traits {};
template <class T> struct allocator {
  allocator() noexcept = default;
  ~allocator() noexcept {}
};
inline namespace __cxx11 {
template <class C, class Traits = char_traits<C>, class Alloc = allocator<C>>
class basic_string {
  struct _Alloc_hider : Alloc {
    C *_M_p;
    _Alloc_hider(C *p) : _M_p(p) {}
  } _M_dataplus;
  size_t _M_string_length;
  enum { _S_local_capacity = 15 };
  union {
    C _M_local_buf[16];
    size_t _M_allocated_capacity;
  };
  bool _M_is_local() const noexcept { return _M_dataplus._M_p == _M_local_buf; }
  void _M_destroy(size_t) noexcept;
  // Atomic seq_cst store on local stack slot participates in global SC order:
  // must NOT be erased by isNoopVoidFunction.
  void _M_dispose() {
    if (!_M_is_local())
      _M_destroy(_M_allocated_capacity);
    int local_atomic = 0;
    __atomic_store_n(&local_atomic, 1, __ATOMIC_SEQ_CST);
  }
public:
  basic_string(const C *s);
  ~basic_string() noexcept { _M_dispose(); }
  size_t size() const noexcept { return _M_string_length; }
  void reserve();
  void reserve(size_t);
};
using string = basic_string<char>;
} // namespace __cxx11
} // namespace std

size_t neg_atomic_dispose_not_erased() {
  std::string s("hello");
  return s.size();
}

// ELIDE-STATS: CIR-STD-STATS {"clones":0,
// ELIDE-STATS-SAME: "xform.dtor_elided":1
// ELIDE-STATS-NOT: "xform.dtor_specialized"

// ELIDE-CIR-LABEL: cir.func dso_local @_Z24short_string_dtor_elidedv()
// ELIDE-CIR-NOT: cir.call @_ZNSt7__cxx1112basic_stringIc{{.*}}D1Ev
// ELIDE-CIR-NOT: cir.call @_ZNSt7__cxx1112basic_stringIc{{.*}}D2Ev
// ELIDE-CIR: cir.return

// LOAD-STATS: CIR-STD-STATS {"clones":3,
// LOAD-STATS-SAME: "xform.dtor_specialized":1
// LOAD-STATS-NOT: "xform.dtor_elided"

// LOAD-CIR-LABEL: cir.func dso_local @_Z30neg_loading_dispose_not_erasedv()
// LOAD-CIR: cir.call @_ZNSt7__cxx1112basic_stringIc{{.*}}D1Ev.spec.
// LOAD-CIR: cir.return

// ATOMIC-STATS: CIR-STD-STATS {"clones":3,
// ATOMIC-STATS-SAME: "xform.dtor_specialized":1
// ATOMIC-STATS-NOT: "xform.dtor_elided"

// ATOMIC-CIR-LABEL: cir.func dso_local @_Z29neg_atomic_dispose_not_erasedv()
// ATOMIC-CIR: cir.call @_ZNSt7__cxx1112basic_stringIc{{.*}}D1Ev.spec.
// ATOMIC-CIR: cir.return
