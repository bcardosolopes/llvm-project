// Regression: refcount-opt rejection remarks must not serialize the entire
// CIR op into stderr. The previous implementation used `op->emitRemark(...)`
// which (with mlir's default printOpOnDiagnostic=true) attaches a
// "see current operation: <full op IR>" note to every rejection. On large
// real-world TUs (gRPC) this produced 600+ MB of stderr and OOM-killed the
// compiler with exit 134.
//
// This test compiles a small TU with cir-refcount-opt enabled, captures
// stderr, and asserts that:
//   (a) the build doesn't crash, AND
//   (b) stderr contains no "see current operation" note (the load-bearing
//       indicator that op IR is being serialized into a remark).
//
// We don't enable `-Rpass*` so the [CIR-PASS-MISSED:...] prefixed remarks
// are silently dropped by the CIRPassRemarkHandler. If the regression
// reappears (any pass code switches back to bare `op->emitRemark(...)`),
// the "see current operation" string would leak through and this test
// would FAIL.

// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -std=c++17 -fclangir \
// RUN:     -fclangir-refcount-opt -emit-llvm -o /dev/null %s 2>%t.err
// RUN: FileCheck %s --input-file=%t.err --allow-empty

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
    if (refcount) ++(*refcount);
  }
  ~shared_ptr() {
    if (refcount && --(*refcount) == 0) { delete ptr; delete refcount; }
  }
  T *get() const { return ptr; }
};
} // namespace std

struct Foo { int x; };

void sink(std::shared_ptr<Foo>);

// A function pattern that is known to trigger the refcount-opt rejection
// path (the call-site forms a copy + sink + dtor where the source can be
// modified between the copy and the dtor). The exact details don't matter;
// what matters is that we exercise the rejection-remark code path.
void test_many_rejections(std::shared_ptr<Foo> &slot) {
  for (int i = 0; i < 10; ++i) {
    std::shared_ptr<Foo> tmp = slot;
    sink(tmp);
  }
}

// Stderr must NOT contain a "see current operation" note. Its presence
// indicates the OOM-prone op-serialization path is back.
// CHECK-NOT: see current operation
