// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -O1 \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -Rpass-missed=cir-make-shared-stack-promo \
// RUN:   -emit-cir \
// RUN:   -mmlir --mlir-print-ir-after=cir-make-shared-stack-promo \
// RUN:   %s -o %t.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --check-prefix=CIR < %t.cir
//
// MSSP regression test for the residual DuckDB benchmark_runner SEGV
// that survived the enable_shared_from_this fix.
//
// Pattern under test: a `make_shared<T>` call whose result is *loaded*
// from the temporary alloca and passed BY VALUE to a wrapper constructor
// (e.g. DuckDB's `shared_ptr<T>(std::shared_ptr<T> other) : internal(other)`,
// or a generic `Wrap(std::shared_ptr<T>)` taking the shared_ptr by value).
// The wrapper's body invokes std::shared_ptr's COPY ctor against the
// loaded value, which reads `_M_refcount._M_pi` from the just-promoted
// slot. After MSSP zeros that slot, the wrapper copies a NULL/garbage
// control-block pointer into its own member, and the eventual destructor
// walks the bad pointer to do `lock incl (%rax)` -> SIGSEGV at runtime.
//
// Before the fix, MSSP's `checkUsesAreSafe` LoadOp branch only rejected
// the loaded value if it was *returned* or stored to an alien address;
// every other consumer (by-value CallOp argument in particular) silently
// fell through and was wrongly classified as safe.
//
// After the fix, the loaded shared_ptr value is allowed to be consumed
// only by a no-op store back to the same alloca; everything else
// (by-value CallOp, ReturnOp, alien store, base_class_addr / cast on the
// loaded value, ...) rejects promotion.
//
// What this test exercises:
//   * `wraps_via_call`: std::make_shared returns a shared_ptr by value;
//     the result is stored to an `agg.tmp` alloca, then loaded and
//     passed by-value to the wrapper ctor `Wrap::Wrap(shared_ptr)`.
//     MSSP MUST reject the make_shared (otherwise: runtime SEGV).
//   * `plain_local`: the shared_ptr is held as a local (its alloca is
//     consumed only by destructor calls that take its *address*, not
//     by a load-then-call). Still promoted, so the gate is precise.

namespace std {
inline namespace __1 {

template <class T>
class shared_ptr {
public:
  shared_ptr() noexcept : ptr_(nullptr), cb_(nullptr) {}
  shared_ptr(const shared_ptr &other) noexcept
      : ptr_(other.ptr_), cb_(other.cb_) {}
  ~shared_ptr() {}
  T *get() const noexcept { return ptr_; }

private:
  T *ptr_;
  void *cb_;
};

// Stub returning shared_ptr<T> BY VALUE (no sret) so CIRGen emits the
// load-then-call sequence we want to exercise.
template <class T, class... Args>
__attribute__((noinline)) shared_ptr<T> make_shared(Args &&...args) {
  return shared_ptr<T>();
}

} // namespace __1

using __1::shared_ptr;
using __1::make_shared;

} // namespace std

struct Inner {
  int x;
  int y;
};

// The unsafe shape: the wrapper takes the shared_ptr BY VALUE and the
// inlined argument copy reads the just-zeroed control-block slot.
struct Wrap {
  std::shared_ptr<Inner> internal;
  Wrap(std::shared_ptr<Inner> other) : internal(other) {}
};

void wraps_via_call() {
  // The compiler emits:
  //   %tmp = alloca shared_ptr<Inner>
  //   %r   = call @make_shared            ; by-value return
  //   store %r, %tmp
  //   %v   = load %tmp                    ; <-- LoadOp
  //   call @Wrap::Wrap(this, %v)          ; by-value CallOp consumes %v
  // MSSP MUST reject: the load consumer is a CallOp that copies
  // `_M_refcount`.
  Wrap w(std::make_shared<Inner>());
  (void)w;
}

void plain_local() {
  // The shared_ptr alloca is consumed only by the dtor (which takes
  // its address); no load-then-call escape. Still promotable.
  std::make_shared<Inner>();
}

// REMARK: remark: cannot promote, shared_ptr escapes {{.*}}-Rpass-missed=cir-make-shared-stack-promo

// In `wraps_via_call` the make_shared call MUST still be present after
// the pass — i.e. no `__make_shared_promoted` alloca was created for it.
// CIR-LABEL: cir.func{{.*}}@_Z14wraps_via_callv
// CIR: cir.call {{.*}}make_sharedI5InnerJ
// CIR-NOT: cir.alloca {{.*}}["__make_shared_promoted"]

// `plain_local` is still promoted — the gate is precise, not a blanket
// disable on every load.
// CIR-LABEL: cir.func{{.*}}@_Z11plain_localv
// CIR: cir.alloca {{.*}}["__make_shared_promoted"]
