// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir -O1 \
// RUN:   -fclangir-make-shared-stack-promo \
// RUN:   -Rpass-missed=cir-make-shared-stack-promo \
// RUN:   -emit-cir \
// RUN:   -mmlir --mlir-print-ir-after=cir-make-shared-stack-promo \
// RUN:   %s -o %t.cir 2>&1 | FileCheck %s --check-prefix=REMARK
// RUN: FileCheck %s --check-prefix=CIR < %t.cir
//
// MSSP regression test for the DuckDB benchmark_runner runtime miscompile
// Previously, the pass would happily promote
// std::make_shared<T>() even when T derived from
// std::enable_shared_from_this. After promotion, the implicit __weak_this_
// member of T was never initialised (no control block exists for a stack
// alloca), and the first call to T::shared_from_this() — or to any wrapper
// (e.g. duckdb::shared_ptr's converting ctor) that invoked
// __enable_weak_this(internal.get(), internal.get()) — would dereference a
// NULL/garbage control-block pointer and SEGV at runtime.
//
// The fix in MakeSharedStackPromo.cpp:canPromote() rejects promotion when
// the managed type T (or any base) inherits from a class named
// "enable_shared_from_this". This catches std::enable_shared_from_this
// (across all libc++/libstdc++ inline-namespace flavours) and any
// vendored look-alike, including duckdb::enable_shared_from_this.
//
// What this test exercises:
//   * Holder derives from std::enable_shared_from_this<Holder>: rejection.
//   * Plain Trivial does NOT: still promoted (so the gate is precise, not
//     a sledgehammer).

namespace std {
inline namespace __1 {

template <class T>
class enable_shared_from_this {
protected:
  enable_shared_from_this() noexcept {}
  enable_shared_from_this(enable_shared_from_this const &) noexcept {}
  enable_shared_from_this &operator=(enable_shared_from_this const &) noexcept {
    return *this;
  }
  ~enable_shared_from_this() {}
};

template <class T>
class shared_ptr {
public:
  shared_ptr() noexcept {}
  ~shared_ptr() {}
  T *get() const noexcept { return nullptr; }
private:
  T *ptr_;
  void *cb_;
};

template <class T, class... Args>
shared_ptr<T> make_shared(Args &&...args);

} // namespace __1

using __1::enable_shared_from_this;
using __1::shared_ptr;
using __1::make_shared;

} // namespace std

struct Holder : public std::enable_shared_from_this<Holder> {
  int x;
  int y;
};

struct Trivial {
  int a;
  int b;
};

void uses_holder() {
  // Must NOT be promoted (Holder : enable_shared_from_this) — runtime SEGV.
  auto sp = std::make_shared<Holder>();
  (void)sp;
}

void uses_trivial() {
  // Eligible for promotion (Trivial does not inherit ESFT).
  auto sp = std::make_shared<Trivial>();
  (void)sp;
}

// The type has a base, so the transform cannot build it and refuses on that
// before it reaches the enable_shared_from_this check.
// REMARK: remark: cannot promote, constructing the managed object needs its constructor or allocator{{.*}}-Rpass-missed=cir-make-shared-stack-promo

// In uses_holder() we must still see the make_shared CallOp present after the
// pass (i.e. NOT promoted).
// CIR-LABEL: cir.func{{.*}}@_Z11uses_holderv
// CIR: cir.call {{.*}}make_sharedI6Holder
// CIR-NOT: cir.alloca {{.*}}["__make_shared_promoted"]

// In uses_trivial() the promotion should still happen — verifies the gate
// is precise, not a blanket disable.
// CIR-LABEL: cir.func{{.*}}@_Z12uses_trivialv
// CIR: cir.alloca {{.*}}["__make_shared_promoted"]
