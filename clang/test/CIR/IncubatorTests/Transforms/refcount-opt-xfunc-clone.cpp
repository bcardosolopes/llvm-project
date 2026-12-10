// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir -fclangir-refcount-opt -fclangir-refcount-opt-xfunc-clone -emit-cir -clangir-verify-diagnostics \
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

  shared_ptr(const shared_ptr &other)
      : ptr(other.ptr), refcount(other.refcount) {
    if (refcount)
      ++(*refcount);
  }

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
};

} // namespace std

struct Widget {
  int value;
};

// =====================================================================
// Test 1: Multi-caller to a guaranteed callee — Phase 2 clones the
// function and redirects all call sites. Phase 1 then eliminates the
// remaining intra-function copies.
// =====================================================================
namespace {
static int processWidget(std::shared_ptr<Widget> w) { // expected-remark {{[CIR-PASS:cir-refcount-opt] cloned function for guaranteed parameter elimination}}
  return w->value;
}
} // namespace

int caller_a(const std::shared_ptr<Widget> &w) {
  auto copy = w; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return processWidget(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] redirected call site to guaranteed clone}}
}

int caller_b(const std::shared_ptr<Widget> &w) {
  auto copy = w; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return processWidget(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] redirected call site to guaranteed clone}}
}

// =====================================================================
// Test 2: All callers from different functions — verifies that the
// clone has a distinct name.
// =====================================================================
namespace {
static int anotherCallee(std::shared_ptr<int> ptr) { // expected-remark {{[CIR-PASS:cir-refcount-opt] cloned function for guaranteed parameter elimination}}
  return *ptr;
}
} // namespace

int clone_name_a(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return anotherCallee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] redirected call site to guaranteed clone}}
}

int clone_name_b(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return anotherCallee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] redirected call site to guaranteed clone}}
}

// =====================================================================
// Test 3: Three callers — verifies multiple redirections.
// =====================================================================
namespace {
static int tripleCallee(std::shared_ptr<int> ptr) { // expected-remark {{[CIR-PASS:cir-refcount-opt] cloned function for guaranteed parameter elimination}}
  return *ptr;
}
} // namespace

int triple_a(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return tripleCallee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] redirected call site to guaranteed clone}}
}

int triple_b(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return tripleCallee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] redirected call site to guaranteed clone}}
}

int triple_c(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return tripleCallee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] redirected call site to guaranteed clone}}
}

// =====================================================================
// Test 4: Negative — callee stores parameter (NOT guaranteed), no clone.
// The copies of `p` stay as well: storesParam writes a global, which may be
// the shared_ptr `p` refers to.
// =====================================================================
namespace {
static std::shared_ptr<int> global_store;
static int storesParam(std::shared_ptr<int> ptr) {
  global_store = ptr;
  return *ptr;
}
} // namespace

int stores_a(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  return storesParam(copy); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

int stores_b(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] source alloca modified between copy and dtor}}
  return storesParam(copy); // expected-remark {{[CIR-PASS-MISSED:cir-refcount-opt] intervening use of copy alloca}}
}

// =====================================================================
// Test 5: Negative — single caller, Phase 1 handles (no clone needed).
// The single-caller function should NOT be cloned.
// =====================================================================
namespace {
static int singleCallerCallee(std::shared_ptr<int> ptr) {
  return *ptr;
}
} // namespace

int single_caller(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return singleCallerCallee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

// =====================================================================
// Test 6: Negative — external function (not internal linkage), no clone.
// The function is not in an anonymous namespace, so it has external
// linkage (linkonce_odr). Phase 2 should not clone it.
// Phase 1 still fires because the callee is guaranteed.
// =====================================================================
inline int externalCallee(std::shared_ptr<int> ptr) {
  return *ptr;
}

int ext_a(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return externalCallee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}

int ext_b(const std::shared_ptr<int> &p) {
  auto copy = p; // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
  return externalCallee(copy); // expected-remark {{[CIR-PASS:cir-refcount-opt] eliminated refcounted smart pointer copy/destroy pair}}
}
