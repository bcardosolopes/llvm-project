// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -fclangir-refcount-opt -emit-cir -clangir-verify-diagnostics \
// RUN:     -clangir-verify-diagnostics-only-expected \
// RUN:     -fclangir-emit-pass-remarks %s -o /dev/null
// -fclangir-emit-pass-remarks is what turns cir-refcount-opt's missed remarks on
// at all (see clangir-emit-pass-remarks-flag.cpp); it now emits one at EVERY reject
// site, including dozens inside this file's own hand-rolled std::shared_ptr. The
// only-expected level checks that the expected-remark lines below matched and
// ignores the rest, so pinning a site here does not mean re-pinning that noise.

namespace std {

template <typename T>
class [[gsl::Owner(T)]] shared_ptr {
  T *ptr;
  int *refcount;

public:
  shared_ptr() : ptr(nullptr), refcount(nullptr) {}
  explicit shared_ptr(T *p) : ptr(p), refcount(new int(1)) {}

  // Copy constructor (non-trivial, generates a CallOp with CXXCtorAttr::Copy).
  shared_ptr(const shared_ptr &other) : ptr(other.ptr), refcount(other.refcount) {
    if (refcount)
      ++(*refcount);
  }

  // Move constructor.
  shared_ptr(shared_ptr &&other) : ptr(other.ptr), refcount(other.refcount) {
    other.ptr = nullptr;
    other.refcount = nullptr;
  }

  ~shared_ptr() {
    if (refcount && --(*refcount) == 0) {
      delete ptr;
      delete refcount;
    }
  }

  shared_ptr &operator=(const shared_ptr &other) {
    if (this != &other) {
      if (refcount && --(*refcount) == 0) {
        delete ptr;
        delete refcount;
      }
      ptr = other.ptr;
      refcount = other.refcount;
      if (refcount)
        ++(*refcount);
    }
    return *this;
  }

  T &operator*() const { return *ptr; }
  T *operator->() const { return ptr; }
  T *get() const { return ptr; }

  // Extended read-only accessors recognized by the conservativeness patch
  // (Tier-2: extend escape analysis in RefcountOpt). Pre-patch these would
  // have caused "copy has intervening use" rejections.
  long use_count() const { return refcount ? *refcount : 0; }
  bool unique() const { return refcount && *refcount == 1; }
  explicit operator bool() const { return ptr != nullptr; }
};

} // namespace std

// Test 1: Basic copy + immediate destroy (Phase 1 pattern).
// The copy is constructed and then immediately destroyed with no use in between.
void test_basic(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 2: Multiple independent copies from the same original.
void test_multi(const std::shared_ptr<int> &p) {
  auto c1 = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  auto c2 = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 3: request mutation pattern — multiple const& shared_ptr parameters.
struct User {};
struct Session {};
struct MutationResult {};
MutationResult applyMutation(const std::shared_ptr<User> &user,
                             const std::shared_ptr<Session> &session) {
  auto localUser = user;       // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  auto localSession = session; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return {};
}

// Test 4: Phase 2 — copy with *copy dereference (read-only accessor).
// The copy is used via operator*() which is a const read-only accessor.
// The pass should redirect operator*() to the original and eliminate the pair.
int test_deref(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return *copy;
}

// Test 5: Phase 2 — copy with operator-> access.
struct Widget {
  int value;
};
int test_arrow(const std::shared_ptr<Widget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy->value;
}

// Test 6: Phase 2 — copy with get() access.
int *test_get(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy.get();
}

// Test 6a: Phase 2 — copy with operator bool (Tier-2 extended accessor list).
// Pre-patch this rejected as "copy has intervening use" at the cvbEv call.
bool test_bool(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return static_cast<bool>(copy);
}

// Test 6b: use_count() of the copy counts the copy itself, so the copy stays:
// without it the call would return one owner fewer.
long test_use_count(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{refcount-opt: rejected: the function may observe the owners of an object}}
  return copy.use_count();
}

// Test 6c: unique() of the copy is false while p also owns, so the copy stays.
bool test_unique(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{refcount-opt: rejected: the function may observe the owners of an object}}
  return copy.unique();
}

// Negative test 1: Copy has intervening use (address taken).
// The remark anchors on the blocking USE, not on the copy: every reject in this
// pass now routes through emitMissedRemark, which is called with the intervening
// op. Elsewhere in this file the use sits on the copy's own line so the
// distinction is invisible; here it is a line below.
void test_escape_address(const std::shared_ptr<int> &p) {
  auto copy = p;
  std::shared_ptr<int> *ptr = &copy; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
  (void)ptr;
}

// =====================================================================
// Cross-function refcount elimination tests
// =====================================================================

// Test: Cross-function basic — static callee that only reads through
// the parameter. The copy+dtor pair at the call site should be eliminated
// because the callee's parameter is "guaranteed" (only read through).
// Two copy ctors are created: one for "auto copy = p", and one for the
// implicit temporary passed to the function. Both should be eliminated.
namespace {
static int cross_func_read_only(std::shared_ptr<int> ptr) {
  return *ptr;
}
} // namespace

int test_cross_func_basic(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return cross_func_read_only(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test: Cross-function with operator-> access in callee.
namespace {
static int cross_func_arrow(std::shared_ptr<Widget> ptr) {
  return ptr->value;
}
} // namespace

int test_cross_func_arrow(const std::shared_ptr<Widget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return cross_func_arrow(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Negative test: Cross-function — callee stores the parameter (escapes).
// The optimization must NOT fire for the temp copy passed to the function.
// The first copy (auto copy = p) stays too: the callee writes a global, which
// may be the shared_ptr `p` refers to, and the copy keeps the object alive
// across that call.
namespace {
static std::shared_ptr<int> stored_ptr;
static int cross_func_stores(std::shared_ptr<int> ptr) {
  stored_ptr = ptr; // stores the parameter — not guaranteed
  return *ptr;
}
} // namespace

int test_cross_func_stores(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  return cross_func_stores(copy); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// Negative test: Cross-function — callee is declaration only (no body).
// Cannot analyze the callee, so the optimization must NOT fire for the temp,
// nor for the first copy: the unknown callee may reset the shared_ptr `p`
// refers to, and the copy keeps the object alive across the call.
int cross_func_decl_only(std::shared_ptr<int> ptr);

int test_cross_func_no_body(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  return cross_func_decl_only(copy); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// =====================================================================
// IntrusiveRefCntPtr tests
// =====================================================================

namespace llvm {

template <class Derived> class ThreadSafeRefCountedBase {
  mutable int RefCount = 0;

protected:
  ThreadSafeRefCountedBase() = default;
  ThreadSafeRefCountedBase(const ThreadSafeRefCountedBase &) {}
  ThreadSafeRefCountedBase &operator=(const ThreadSafeRefCountedBase &) = delete;

public:
  void Retain() const { ++RefCount; }
  void Release() const {
    if (--RefCount == 0)
      delete static_cast<const Derived *>(this);
  }
};

template <typename T> struct IntrusiveRefCntPtrInfo {
  static void retain(T *obj) { obj->Retain(); }
  static void release(T *obj) { obj->Release(); }
};

template <typename T> class IntrusiveRefCntPtr {
  T *Obj = nullptr;

public:
  using element_type = T;

  explicit IntrusiveRefCntPtr() = default;
  IntrusiveRefCntPtr(T *obj) : Obj(obj) { retain(); }
  IntrusiveRefCntPtr(const IntrusiveRefCntPtr &S) : Obj(S.Obj) { retain(); }
  IntrusiveRefCntPtr(IntrusiveRefCntPtr &&S) : Obj(S.Obj) { S.Obj = nullptr; }

  ~IntrusiveRefCntPtr() { release(); }

  IntrusiveRefCntPtr &operator=(IntrusiveRefCntPtr S) {
    swap(S);
    return *this;
  }

  T &operator*() const { return *Obj; }
  T *operator->() const { return Obj; }
  T *get() const { return Obj; }

  void swap(IntrusiveRefCntPtr &other) {
    T *tmp = other.Obj;
    other.Obj = Obj;
    Obj = tmp;
  }

private:
  void retain() {
    if (Obj)
      IntrusiveRefCntPtrInfo<T>::retain(Obj);
  }

  void release() {
    if (Obj)
      IntrusiveRefCntPtrInfo<T>::release(Obj);
  }
};

} // namespace llvm

struct MyObj : llvm::ThreadSafeRefCountedBase<MyObj> {
  int value;
  MyObj(int v) : value(v) {}
};

// Test 7: IntrusiveRefCntPtr basic copy + destroy.
void test_intrusive_basic(const llvm::IntrusiveRefCntPtr<MyObj> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 8: IntrusiveRefCntPtr with operator-> read (Phase 2).
int test_intrusive_arrow(const llvm::IntrusiveRefCntPtr<MyObj> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy->value;
}

// Test 9: IntrusiveRefCntPtr with get() access.
MyObj *test_intrusive_get(const llvm::IntrusiveRefCntPtr<MyObj> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy.get();
}

// =====================================================================
// scoped_refptr tests (Chromium-style)
// =====================================================================

namespace base {

class RefCountedBase {
  mutable int ref_count_ = 0;

public:
  void AddRef() const { ++ref_count_; }
  bool Release() const {
    if (--ref_count_ == 0) {
      delete this;
      return true;
    }
    return false;
  }

protected:
  virtual ~RefCountedBase() = default;
};

} // namespace base

template <class T>
class scoped_refptr {
  T *ptr_ = nullptr;

public:
  scoped_refptr() = default;
  scoped_refptr(T *p) : ptr_(p) {
    if (ptr_)
      ptr_->AddRef();
  }
  scoped_refptr(const scoped_refptr &r) : ptr_(r.ptr_) {
    if (ptr_)
      ptr_->AddRef();
  }
  scoped_refptr(scoped_refptr &&r) : ptr_(r.ptr_) { r.ptr_ = nullptr; }
  ~scoped_refptr() {
    if (ptr_)
      ptr_->Release();
  }

  scoped_refptr &operator=(const scoped_refptr &r) {
    if (ptr_ != r.ptr_) {
      if (ptr_)
        ptr_->Release();
      ptr_ = r.ptr_;
      if (ptr_)
        ptr_->AddRef();
    }
    return *this;
  }

  T &operator*() const { return *ptr_; }
  T *operator->() const { return ptr_; }
  T *get() const { return ptr_; }
};

struct ChromiumWidget : base::RefCountedBase {
  int value;
  ChromiumWidget(int v) : value(v) {}
};

// Test 10: scoped_refptr basic copy + destroy.
void test_scoped_refptr_basic(const scoped_refptr<ChromiumWidget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 11: scoped_refptr with operator-> read (Phase 2).
int test_scoped_refptr_arrow(const scoped_refptr<ChromiumWidget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy->value;
}

// Test 12: scoped_refptr with get() access.
ChromiumWidget *test_scoped_refptr_get(const scoped_refptr<ChromiumWidget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy.get();
}

// =====================================================================
// RefPtr tests (Mozilla/WebKit-style)
// =====================================================================

template <class T>
class RefPtr {
  T *ptr_ = nullptr;

public:
  RefPtr() = default;
  RefPtr(T *p) : ptr_(p) {
    if (ptr_)
      ptr_->AddRef();
  }
  RefPtr(const RefPtr &r) : ptr_(r.ptr_) {
    if (ptr_)
      ptr_->AddRef();
  }
  RefPtr(RefPtr &&r) : ptr_(r.ptr_) { r.ptr_ = nullptr; }
  ~RefPtr() {
    if (ptr_)
      ptr_->Release();
  }

  RefPtr &operator=(const RefPtr &r) {
    if (ptr_ != r.ptr_) {
      if (ptr_)
        ptr_->Release();
      ptr_ = r.ptr_;
      if (ptr_)
        ptr_->AddRef();
    }
    return *this;
  }

  T &operator*() const { return *ptr_; }
  T *operator->() const { return ptr_; }
  T *get() const { return ptr_; }
};

struct MozillaWidget : base::RefCountedBase {
  int data;
  MozillaWidget(int d) : data(d) {}
};

// Test 13: RefPtr basic copy + destroy.
void test_refptr_basic(const RefPtr<MozillaWidget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 14: RefPtr with operator-> read (Phase 2).
int test_refptr_arrow(const RefPtr<MozillaWidget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy->data;
}

// Test 15: RefPtr with get() access.
MozillaWidget *test_refptr_get(const RefPtr<MozillaWidget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy.get();
}

// =====================================================================
// boost::intrusive_ptr tests
// =====================================================================

namespace boost {

template <class T>
class intrusive_ptr {
  T *px = nullptr;

public:
  intrusive_ptr() = default;
  intrusive_ptr(T *p, bool add_ref = true) : px(p) {
    if (px && add_ref)
      intrusive_ptr_add_ref(px);
  }
  intrusive_ptr(const intrusive_ptr &r) : px(r.px) {
    if (px)
      intrusive_ptr_add_ref(px);
  }
  intrusive_ptr(intrusive_ptr &&r) : px(r.px) { r.px = nullptr; }
  ~intrusive_ptr() {
    if (px)
      intrusive_ptr_release(px);
  }

  intrusive_ptr &operator=(const intrusive_ptr &r) {
    if (px != r.px) {
      if (px)
        intrusive_ptr_release(px);
      px = r.px;
      if (px)
        intrusive_ptr_add_ref(px);
    }
    return *this;
  }

  T &operator*() const { return *px; }
  T *operator->() const { return px; }
  T *get() const { return px; }
};

} // namespace boost

struct BoostRefCounted {
  mutable int ref_count_ = 0;
  int value;
  BoostRefCounted(int v) : value(v) {}
};

inline void intrusive_ptr_add_ref(const BoostRefCounted *p) {
  ++p->ref_count_;
}
inline void intrusive_ptr_release(const BoostRefCounted *p) {
  if (--p->ref_count_ == 0)
    delete p;
}

// Test 16: boost::intrusive_ptr basic copy + destroy.
void test_boost_intrusive_basic(const boost::intrusive_ptr<BoostRefCounted> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 17: boost::intrusive_ptr with operator-> read (Phase 2).
int test_boost_intrusive_arrow(const boost::intrusive_ptr<BoostRefCounted> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy->value;
}

// Test 18: boost::intrusive_ptr with get() access.
BoostRefCounted *test_boost_intrusive_get(const boost::intrusive_ptr<BoostRefCounted> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return copy.get();
}

// =====================================================================
// Cross-function refcount elimination: transitive and advanced tests
// =====================================================================

// Test 19: Transitive 2-deep — callee forwards to another guaranteed callee.
namespace {
static int deep_leaf(std::shared_ptr<int> ptr) {
  return *ptr;
}
static int deep_middle(std::shared_ptr<int> ptr) {
  return deep_leaf(ptr); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}
} // namespace

int test_transitive_2deep(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return deep_middle(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 20: Transitive 3-deep — three levels of guaranteed callees.
namespace {
static int chain_c(std::shared_ptr<int> ptr) {
  return *ptr;
}
static int chain_b(std::shared_ptr<int> ptr) {
  return chain_c(ptr); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}
static int chain_a(std::shared_ptr<int> ptr) {
  return chain_b(ptr); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}
} // namespace

int test_transitive_3deep(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return chain_a(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 21: Multi-caller to same guaranteed callee.
namespace {
static int shared_callee(std::shared_ptr<int> ptr) {
  return *ptr;
}
} // namespace

int test_multi_caller_a(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return shared_callee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

int test_multi_caller_b(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return shared_callee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 22: No-op callee (empty body, parameter destroyed on exit).
namespace {
static void noop_callee(std::shared_ptr<int> ptr) {
  // does nothing
}
} // namespace

void test_noop_callee(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  noop_callee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 23: Callee with multiple parameters, only one is a smart pointer.
namespace {
static int multi_param(int x, std::shared_ptr<int> ptr, int y) {
  return x + *ptr + y;
}
} // namespace

int test_multi_param(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return multi_param(1, copy, 2); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Negative test: Callee returns the parameter (escapes via return).
namespace {
static std::shared_ptr<int> returns_param(std::shared_ptr<int> ptr) {
  return ptr;
}
} // namespace

std::shared_ptr<int> test_returns_param(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  return returns_param(copy); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// Test: Callee passes to an unknown function (external, no body).
// The callee's parameter is not guaranteed: the unknown function receives a
// copy of the same object and may read its owner count, which would be one
// lower without the caller's copy.
void unknown_sink(std::shared_ptr<int> ptr);
namespace {
static void forwards_to_unknown(std::shared_ptr<int> ptr) {
  unknown_sink(ptr); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}
} // namespace

void test_forwards_to_unknown(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  forwards_to_unknown(copy); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] loaded copy value passed to non-guaranteed callee}}
}

// Test 24: Cross-function with IntrusiveRefCntPtr.
namespace {
static int cross_func_intrusive(llvm::IntrusiveRefCntPtr<MyObj> ptr) {
  return ptr->value;
}
} // namespace

int test_cross_func_intrusive(const llvm::IntrusiveRefCntPtr<MyObj> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return cross_func_intrusive(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 25: Cross-function with scoped_refptr.
namespace {
static int cross_func_scoped(scoped_refptr<ChromiumWidget> ptr) {
  return ptr->value;
}
} // namespace

int test_cross_func_scoped(const scoped_refptr<ChromiumWidget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return cross_func_scoped(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 26: Cross-function with RefPtr.
namespace {
static int cross_func_refptr(RefPtr<MozillaWidget> ptr) {
  return ptr->data;
}
} // namespace

int test_cross_func_refptr(const RefPtr<MozillaWidget> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return cross_func_refptr(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 27: Cross-function with boost::intrusive_ptr.
namespace {
static int cross_func_boost(boost::intrusive_ptr<BoostRefCounted> ptr) {
  return ptr->value;
}
} // namespace

int test_cross_func_boost(const boost::intrusive_ptr<BoostRefCounted> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return cross_func_boost(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// =====================================================================
// Cross-function elimination in loops (exercises sourceModifiedBetween
// different-block path with source ctor/dtor outside the copy+dtor range)
// =====================================================================

// Test 28: Cross-function with IntrusiveRefCntPtr in a loop. The copy and
// dtor are in different blocks (inside the loop body), and the source's
// initial constructor and scope-exit destructor are outside the loop.
// sourceModifiedBetween's conservative different-block path must recognize
// these as safe (ctors/dtors are not value modifications).
namespace {
static int cross_func_intrusive_loop(llvm::IntrusiveRefCntPtr<MyObj> ptr) {
  return ptr->value;
}
} // namespace

void test_cross_func_intrusive_loop(const llvm::IntrusiveRefCntPtr<MyObj> &p) {
  for (int i = 0; i < 10; ++i)
    cross_func_intrusive_loop(p); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 29: Cross-function with scoped_refptr in a loop.
namespace {
static int cross_func_scoped_loop(scoped_refptr<ChromiumWidget> ptr) {
  return ptr->value;
}
} // namespace

void test_cross_func_scoped_loop(const scoped_refptr<ChromiumWidget> &p) {
  for (int i = 0; i < 10; ++i)
    cross_func_scoped_loop(p); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Test 30: Cross-function with RefPtr in a loop.
namespace {
static int cross_func_refptr_loop(RefPtr<MozillaWidget> ptr) {
  return ptr->data;
}
} // namespace

void test_cross_func_refptr_loop(const RefPtr<MozillaWidget> &p) {
  for (int i = 0; i < 10; ++i)
    cross_func_refptr_loop(p); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Negative test: Callee stores parameter to a global variable.
namespace {
static std::shared_ptr<int> global_store;
static void stores_to_global(std::shared_ptr<int> ptr) {
  global_store = ptr;
}
} // namespace

void test_stores_to_global(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  stores_to_global(copy); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// =====================================================================
// Mutual recursion tests (must not crash from infinite recursion in
// getOrComputeSummary)
// =====================================================================

// Test: Mutually recursive functions that pass refcounted types to each
// other. This must not cause a stack overflow during cross-function
// analysis. Each function's parameter is only used as the source of a
// copy ctor (operand 1, read-only), so both are guaranteed-safe and
// all copy+dtor pairs are eliminated.
namespace {
static void mutual_a(std::shared_ptr<int> p);
static void mutual_b(std::shared_ptr<int> p) {
  mutual_a(p); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}
static void mutual_a(std::shared_ptr<int> p) {
  mutual_b(p); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}
} // namespace

int test_mutual_recursion(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  mutual_a(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return *p;
}

// Test: Self-recursive function with refcounted parameter.
// Must not crash from direct self-recursion in the analysis.
// The parameter is used as copy source (read-only) and via operator*
// (read accessor), so it is guaranteed-safe.
namespace {
static int self_recursive(std::shared_ptr<int> p, int depth) {
  if (depth > 0)
    return self_recursive(p, depth - 1); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return *p;
}
} // namespace

int test_self_recursion(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  return self_recursive(copy, 5); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// =====================================================================
// "Consume by value" sink pattern (move-ctor source-position recognition)
// =====================================================================
//
// CIR materializes every pass-by-value parameter into a local alloca via a
// move-ctor (the source is the parameter's local "field" alloca, the
// destination is an "agg.tmp" alloca that's then loaded and forwarded).
//
// SAFETY: a callee whose body moves from its by-value parameter (e.g.,
// `void f(T x) { sink(std::move(x)); }`) is classified as a SINK PARAM,
// NOT a guaranteed param. Reason: if the caller eliminates its caller-side
// copy+dtor pair (treating x as "guaranteed"), the callee's std::move
// would move from the CALLER'S source pointer directly, leaving the
// caller's source in a moved-from state. That's a use-after-move bug
// whenever the caller's source has subsequent reads (e.g. yaml-cpp's
// `node::equals(rhs, pMemory)` called repeatedly inside a find_if
// predicate).
//
// The eliminations below are therefore REJECTED: the source for each
// caller-site copy is `*p` (a const-ref dereference), which is NOT a local
// alloca, so the source-liveness gate (`isSourceDeadAfter`) refuses to
// authorize the sink-path elimination. This is the correct behavior — the
// caller's `p` is observably alive after the call returns to its caller.
namespace {
// Leaf: by-value parameter, dtor only — definitely guaranteed-safe.
static int leaf_consumer(std::shared_ptr<int> y) {
  return *y;
}
// Inner sink: takes by-value, then re-moves into another by-value sink.
// Body moves from `x` -> classified as sink-param only.
static int inner_sink(std::shared_ptr<int> x) {
  return leaf_consumer(static_cast<std::shared_ptr<int> &&>(x));
}
} // namespace

int test_consume_by_value(const std::shared_ptr<int> &p) {
  return inner_sink(p); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// =====================================================================
// Source lifetime, not source liveness
// =====================================================================

// The gate on the source is "is it still THERE when the copy is destroyed",
// which is a lifetime question. LiveObjectAnalysis answers a different one --
// "is it read again after this point" -- and the last read of a copy's source
// is normally the copy itself, so gating on liveness alone rejected the most
// ordinary shape there is: forward a by-value parameter to another function.
namespace {
static int lifetime_leaf(std::shared_ptr<int> y) { return *y; }

// The source is the by-value parameter's own alloca, declared in the function
// body region; the copy and its dtor live in a nested cir.scope. The parameter
// outlives that scope, so the pair goes.
static int lifetime_forward(std::shared_ptr<int> p) {
  return lifetime_leaf(p); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}
} // namespace

int test_lifetime_forward(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return lifetime_forward(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// Negative: a hand-managed slot. `src` is constructed in a buffer, copied
// from, then destroyed explicitly -- no automatic destructor ever runs on it,
// so this is well-defined C++ -- and the copy is used after its source is
// gone. Neither of the two signals the gate used to rely on catches this:
// region containment describes only the destructor at scope exit, and the
// buffer is escaped, so LiveObjectAnalysis reports its STORAGE live long after
// the object in it was destroyed. Redirecting the copy's reads onto the source
// here would read a destroyed object.
inline void *operator new(unsigned long, void *p) noexcept { return p; }

namespace {
static int lifetime_sink(std::shared_ptr<int> y) { return *y; }
} // namespace

int test_source_destroyed_early(int *raw) {
  alignas(std::shared_ptr<int>) char buf[sizeof(std::shared_ptr<int>)];
  auto *slot = new (buf) std::shared_ptr<int>(raw);
  std::shared_ptr<int> copy = *slot; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  slot->~shared_ptr();
  return lifetime_sink(copy);
}
