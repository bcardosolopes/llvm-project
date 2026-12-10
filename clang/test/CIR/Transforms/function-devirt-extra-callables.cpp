// Verify cir-function-devirt on the callable families beyond std::function:
// folly::Function, folly::FunctionRef,
// std::move_only_function -- all three transformed -- and unifex's sender
// vtable dispatch, which is measured only.
//
// Four properties are checked:
//   (1) a site that clears the funnel is REWRITTEN into a direct call to the
//       payload's operator(), for each of the three taught layouts;
//   (2) a site that fails any gate lands in exactly one funnel bucket with a
//       categorized missed remark, and is left alone;
//   (3) create() is analysis, never a missed devirtualization;
//   (4) the counters are IDENTICAL with and without
//       -fclangir-opt-evaluate-only (the evaluate-only invariant).
//
// The -print-stats counter dump needs an asserts build, so the STATS runs are
// gated on it; the remark runs are not.

//===----------------------------------------------------------------------===//
// Mocks. These reproduce the shapes the matcher keys on -- the namespace path,
// the record name, where operator() lives, and the inline-buffer field -- not
// the full upstream implementations. Deliberately header-free: the test never
// runs the code, and std::move_only_function is mocked into namespace std.
//===----------------------------------------------------------------------===//

namespace folly {

template <typename FunctionType> class Function;

namespace detail {
namespace function {

// folly's 48-byte inline buffer.
union Data {
  void *big;
  char tiny[6 * sizeof(void *)];
};

template <typename F> struct FunctionTraits;

// operator() lives on this private base of folly::Function, so an invocation's
// `this` operand reaches the object through a cir.base_class_addr.
template <typename R, typename... A> struct FunctionTraits<R(A...)> {
  using Call = R (*)(A..., Data &);
  R operator()(A... args);
};

} // namespace function
} // namespace detail

template <typename R, typename... A>
class Function<R(A...)> final
    : private detail::function::FunctionTraits<R(A...)> {
  using Data = detail::function::Data;
  using Call = typename detail::function::FunctionTraits<R(A...)>::Call;
  friend struct detail::function::FunctionTraits<R(A...)>;

  template <typename Fun> static R callSmall(A... args, Data &p) {
    auto &fn = *static_cast<Fun *>(static_cast<void *>(&p.tiny));
    // As in folly: the trampoline converts the payload's result to R, which is
    // how a void-returning signature discards a value-returning payload.
    return static_cast<R>(fn(static_cast<A &&>(args)...));
  }

  // data_ first, as in folly: the inline buffer is at offset 0 here.
  mutable Data data_{};
  Call call_{nullptr};

public:
  template <typename Fun> /* implicit */ Function(Fun &&fun) {
    __builtin_memcpy(&data_.tiny, &fun, sizeof(Fun));
    call_ = &callSmall<Fun>;
  }
  using detail::function::FunctionTraits<R(A...)>::operator();
};

namespace detail {
namespace function {
template <typename R, typename... A>
R FunctionTraits<R(A...)>::operator()(A... args) {
  auto &fn = *static_cast<::folly::Function<R(A...)> *>(this);
  return fn.call_(static_cast<A &&>(args)..., fn.data_);
}
} // namespace function
} // namespace detail

// Non-owning: no payload, so no inline-buffer bucket.
template <typename FunctionType> class FunctionRef;

template <typename R, typename... A> class FunctionRef<R(A...)> final {
  using Call = R (*)(void *, A...);

  template <typename Fun> static R callRef(void *object, A... args) {
    return (*static_cast<Fun *>(object))(static_cast<A &&>(args)...);
  }

  void *object_{nullptr};
  Call call_{nullptr};

public:
  template <typename Fun>
  /* implicit */ FunctionRef(Fun &fun)
      : object_(const_cast<void *>(static_cast<const void *>(&fun))),
        call_(&callRef<Fun>) {}
  R operator()(A... args) const {
    return call_(object_, static_cast<A &&>(args)...);
  }
};

} // namespace folly

namespace std {

template <typename FunctionType> class move_only_function;

template <typename R, typename... A> class move_only_function<R(A...)> {
  // libstdc++ names the inline buffer _M_storage (in _Mofunc_base); libc++
  // names it __buf_. The detector accepts either.
  union _Storage {
    void *_M_p;
    char _M_bytes[2 * sizeof(void *)];
  };
  using _Invoke = R (*)(_Storage &, A...);

  template <typename Fun> static R _S_invoke(_Storage &s, A... args) {
    return (*static_cast<Fun *>(static_cast<void *>(&s._M_bytes)))(
        static_cast<A &&>(args)...);
  }

  // The invoker sits BEFORE the buffer here, so _M_storage is at a non-zero
  // offset: the transform has to read the offset out of the layout rather than
  // assume the payload starts where the object does.
  _Invoke _M_invoke{nullptr};
  _Storage _M_storage{};

public:
  template <typename Fun> /* implicit */ move_only_function(Fun &&fun) {
    __builtin_memcpy(&_M_storage._M_bytes, &fun, sizeof(Fun));
    _M_invoke = &_S_invoke<Fun>;
  }
  R operator()(A... args) {
    return _M_invoke(_M_storage, static_cast<A &&>(args)...);
  }
};

} // namespace std

namespace unifex {
namespace detail {

template <typename CPO, typename Sig> struct vtable_entry;

template <typename CPO, typename R, typename... A>
struct vtable_entry<CPO, R(A...)> {
  using fn_t = R(void *, A...);

  explicit constexpr vtable_entry(fn_t *fn) noexcept : fn_(fn) {}

  // The dispatch site: get() hands back the erased function pointer that the
  // following indirect call jumps through.
  constexpr fn_t *get() const noexcept { return fn_; }

  // The construction site: one entry per erased type. NOT a dispatch site.
  template <typename T> static constexpr vtable_entry create() noexcept {
    return vtable_entry{&invoke<T>};
  }

  template <typename T> static R invoke(void *obj, A... args) {
    return (*static_cast<T *>(obj))(static_cast<A &&>(args)...);
  }

  fn_t *fn_;
};

} // namespace detail
} // namespace unifex

//===----------------------------------------------------------------------===//
// Sites that devirtualize.
//===----------------------------------------------------------------------===//

// Stateless lambda (1 byte, trivially copyable + destructible) in
// folly::Function's 48-byte buffer, whose offset in the object is 0.
int test_folly_function_devirt() {
  folly::Function<int(int)> fn = [](int x) { return x * 2; };
  return fn(21);
}

// Same, with a capture: the payload really is read out of the inline buffer,
// so the `this` the direct call is handed has to point at that buffer.
int test_folly_function_capture_devirt(int base) {
  folly::Function<int(int)> fn = [base](int x) { return x + base; };
  return fn(7);
}

// Non-owning: the referent's address is the ctor's second operand, and it
// dominates the dispatch site.
int test_folly_function_ref_devirt() {
  auto lambda = [](int x) { return x + 3; };
  folly::FunctionRef<int(int)> fn = lambda;
  return fn(4);
}

// The inline buffer is NOT at offset 0 in this mock, so a correct rewrite has
// to offset the object pointer before handing it over as the payload's `this`.
int test_move_only_function_devirt(int base) {
  std::move_only_function<int(int)> fn = [base](int x) { return x - base; };
  return fn(9);
}

// The wrapper's signature converts on both sides: short(int) holding a lambda
// that takes and returns int. The trampoline does
// `static_cast<short>(fun(static_cast<int&&>(x)))`, so a direct call has to
// reproduce both conversions rather than forward the operands untouched.
short test_folly_function_numeric_adapt(long base) {
  folly::Function<short(int)> fn = [base](long x) { return x + base; };
  return fn(11);
}

// A functor with an overload set behind one folly::Function. Only the dispatch
// site's argument types say which operator() runs, so taking the first
// declaration would devirtualize to a callee this site never calls.
struct Overloaded {
  int operator()() const { return 1; }
  int operator()(int x) const { return x + 1; }
};

int test_folly_function_overload_set() {
  folly::Function<int(int)> fn = Overloaded{};
  return fn(8);
}

// A void-returning signature over a value-returning payload: the trampoline
// discards the result, so the direct call simply leaves it unused.
void test_folly_function_discards_result() {
  folly::Function<void()> fn = [] { return 12; };
  fn();
}

//===----------------------------------------------------------------------===//
// Sites that must NOT devirtualize.
//===----------------------------------------------------------------------===//

// A capture that is neither trivially copyable nor trivially destructible
// (the shape of a refcounted handle: shared_ptr, folly::IOBuf, ...).
struct NonTrivial {
  int *p;
  NonTrivial(int *q) : p(q) {}
  NonTrivial(const NonTrivial &o) : p(o.p) {}
  ~NonTrivial() {}
};

// NOT SBO-RESIDENT: the payload's copy ctor and destructor are non-trivial, so
// the pass cannot prove the bytes live in the inline buffer. This is the gate
// that must NOT be relaxed -- a past miscompile came from accepting a payload
// layout that did not actually fit.
int test_folly_function_not_sbo(int *q) {
  NonTrivial nt(q);
  folly::Function<int(int)> fn = [nt](int x) { return x + *nt.p; };
  return fn(1);
}

// A capture that is trivially copyable and trivially destructible, and small
// enough for the Data union, but more aligned than it (16 against Data's 8).
// folly's DispatchOf requires alignof(Fun) <= alignof(Data) as well as the
// size fit, so a payload like this is heap-allocated -- "fits" is not enough.
struct alignas(16) OverAligned {
  int v;
};

// NOT SBO-RESIDENT: over-aligned payload. It passes every other condition, so
// it is the case a size-only gate would wrongly wave through.
int test_folly_function_over_aligned(int v) {
  OverAligned oa{v};
  folly::Function<int(int)> fn = [oa](int x) { return x + oa.v; };
  return fn(2);
}

// A payload folly's converting ctor may decide is "empty": it is constructible
// from nullptr, so `IsNullptrCompatible<Fun> && isEmptyFunction(fun)` is a
// runtime branch that can leave the wrapper unset. An unset wrapper throws on
// dispatch, so the resolved operator() is not provably the callee.
struct Nullable {
  int (*fp)(int);
  Nullable(decltype(nullptr)) : fp(nullptr) {}
  Nullable(int (*f)(int)) : fp(f) {}
  int operator()(int x) const { return fp(x); }
};

int helper(int x);

int test_folly_function_nullable() {
  folly::Function<int(int)> fn = Nullable(&helper);
  return fn(5);
}

// The payload's operator() takes a reference where the dispatch site passes an
// int by value. Forwarding the operands unchanged would build a call whose
// operands do not match its callee, so the signature gate has to catch it.
int test_folly_function_sig_mismatch() {
  folly::Function<int(int)> fn = [](const int &x) { return x + 1; };
  return fn(6);
}

//===----------------------------------------------------------------------===//
// IPA: the callable is built here and only invoked inside the callee.
//===----------------------------------------------------------------------===//

// The gate that makes this safe is the same one the intra rewrite uses: a
// trivially-copyable, trivially-destructible payload that fits the inline
// buffer is copied into the callee's parameter byte-for-byte, at the same
// offset, so the proof carries across the call.
static int invoke_folly(folly::Function<int(int)> fn, int x) { return fn(x); }

int test_folly_ipa(int base) {
  return invoke_folly([base](int v) { return v * 2 + base; }, 21);
}

// Same, for the family whose inline buffer is NOT at offset 0: the clone has
// to offset the parameter before handing it over as the payload's `this`.
static int invoke_move_only(std::move_only_function<int(int)> fn, int x) {
  return fn(x);
}

int test_move_only_ipa(int base) {
  return invoke_move_only([base](int v) { return v - base; }, 9);
}

//===----------------------------------------------------------------------===//
// unifex: measured, never transformed.
//===----------------------------------------------------------------------===//

struct Cpo {};
struct Callable {
  int operator()(int x) const { return x * 3; }
};

// STATIC vtable: the entry is a constant global, so the erased target is
// resolvable in this TU.
static const unifex::detail::vtable_entry<Cpo, int(int)> kEntry =
    unifex::detail::vtable_entry<Cpo, int(int)>::create<Callable>();

int test_unifex_static_vtable(Callable &c) { return kEntry.get()(&c, 5); }

// PARAMETER vtable: the entry arrives as `this`. This is the shape of unifex's
// own accessor wrappers (vtable<CPOs...>::get<CPO>() forwards its `this` to
// vtable_entry::get()), so it is what essentially every real site looks like:
// resolvable by walking up to the caller, not by teaching a payload layout.
int test_unifex_param_vtable(
    const unifex::detail::vtable_entry<Cpo, int(int)> &entry, Callable &c) {
  return entry.get()(&c, 6);
}

// UNKNOWN vtable: the entry pointer is loaded out of a member of an object this
// function did not build, so its origin is opaque here.
struct EntryHolder {
  const unifex::detail::vtable_entry<Cpo, int(int)> *entry;
};

int test_unifex_unknown_vtable(EntryHolder &h, Callable &c) {
  return h.entry->get()(&c, 7);
}

// The construction site, in a runtime context.
unifex::detail::vtable_entry<Cpo, int(int)> test_unifex_create() {
  return unifex::detail::vtable_entry<Cpo, int(int)>::create<Callable>();
}

//===----------------------------------------------------------------------===//
// (1) The taught layouts are rewritten: the trampoline call is gone and the
//     payload's operator() is called directly.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefix=XFORM-IR
//
// XFORM-IR-LABEL: cir.func{{.*}}@_Z26test_folly_function_devirtv
// XFORM-IR-NOT:     @_ZN5folly6detail8function14FunctionTraits
// XFORM-IR:         cir.call{{.*}}@_ZZ26test_folly_function_devirtvENK3$_0clEi
//
// XFORM-IR-LABEL: cir.func{{.*}}@_Z34test_folly_function_capture_devirti
// XFORM-IR-NOT:     @_ZN5folly6detail8function14FunctionTraits
// XFORM-IR:         cir.call{{.*}}@_ZZ34test_folly_function_capture_devirtiENK3$_0clEi
//
// XFORM-IR-LABEL: cir.func{{.*}}@_Z30test_folly_function_ref_devirtv
// XFORM-IR-NOT:     @_ZNK5folly11FunctionRefIFiiEEclEi
// XFORM-IR:         cir.call{{.*}}@_ZZ30test_folly_function_ref_devirtvENK3$_0clEi
//
// XFORM-IR-LABEL: cir.func{{.*}}@_Z30test_move_only_function_devirti
// XFORM-IR-NOT:     @_ZNSt18move_only_functionIFiiEEclEi
// XFORM-IR:         cir.call{{.*}}@_ZZ30test_move_only_function_devirtiENK3$_0clEi
//
// The argument is widened to the payload's parameter and the result narrowed
// back to the wrapper's return type, both with cir.cast integral.
// XFORM-IR-LABEL: cir.func{{.*}}@_Z33test_folly_function_numeric_adaptl
// XFORM-IR-NOT:     @_ZN5folly6detail8function14FunctionTraits
// XFORM-IR:         cir.cast integral %{{[0-9]+}} : !s32i -> !s64i
// XFORM-IR:         %[[RES:[0-9]+]] = cir.call{{.*}}@_ZZ33test_folly_function_numeric_adaptlENK3$_0clEl
// XFORM-IR:         cir.cast integral %[[RES]] : !s64i -> !s16i
//
// The overload set: the (int) member runs, not the first-declared () member.
// XFORM-IR-LABEL: cir.func{{.*}}@_Z32test_folly_function_overload_setv
// XFORM-IR-NOT:     @_ZNK10OverloadedclEv
// XFORM-IR:         cir.call{{.*}}@_ZNK10OverloadedclEi
//
// XFORM-IR-LABEL: cir.func{{.*}}@_Z35test_folly_function_discards_resultv
// XFORM-IR-NOT:     @_ZN5folly6detail8function14FunctionTraits
// XFORM-IR:         cir.call{{.*}}@_ZZ35test_folly_function_discards_resultvENK3$_0clEv

//===----------------------------------------------------------------------===//
// (2) Every rejected site reaches its expected funnel bucket, with the
//     fundamental/addressable marker from the shared taxonomy, and the
//     trampoline call is still there afterwards.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -fclangir-emit-pass-remarks -Rpass-missed=cir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=MISSED
//
// MISSED-DAG: remark: folly::Function invocation: payload is not provably inline-buffer resident{{.*}}{{\[}}fundamental{{\]}}
// MISSED-DAG: remark: folly::Function invocation: payload is nullptr-compatible{{.*}}{{\[}}addressable{{\]}}
// The reject names both signatures, so the next layout worth teaching is
// visible in the opportunity data.
// MISSED-DAG: remark: folly::Function invocation: no operator() of the payload takes what the dispatch site passes, up to a numeric conversion: (!cir.int<s, 32>) -> !cir.int<s, 32> vs (!cir.ptr<!cir.int<s, 32>>) -> !cir.int<s, 32>{{.*}}{{\[}}addressable{{\]}}
// MISSED-DAG: remark: unifex vtable_entry::get(): vtable is statically known{{.*}}{{\[}}addressable{{\]}}
// MISSED-DAG: remark: unifex vtable_entry::get(): vtable arrives as a parameter{{.*}}{{\[}}addressable{{\]}}
// MISSED-DAG: remark: unifex vtable_entry::get(): vtable pointer origin is unknown in this function{{.*}}{{\[}}fundamental{{\]}}
//
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefix=KEPT-IR
//
// KEPT-IR-LABEL: cir.func{{.*}}@_Z32test_folly_function_sig_mismatchv
// KEPT-IR:         cir.call{{.*}}@_ZN5folly6detail8function14FunctionTraits

//===----------------------------------------------------------------------===//
// (2b) IPA specializes the callee for the widened owning families, and the
//      specialization calls the payload directly.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefix=IPA-IR
//
// IPA-IR: cir.func{{.*}}@_ZL12invoke_follyN5folly8FunctionIFiiEEEi.devirt._ZZ14test_folly_ipaiENK3$_0clEi.p0
// IPA-IR-NOT:  @_ZN5folly6detail8function14FunctionTraits
// IPA-IR:      cir.call{{.*}}@_ZZ14test_folly_ipaiENK3$_0clEi
//
// The move_only_function clone offsets the parameter to reach its buffer.
// IPA-IR: cir.func{{.*}}@_ZL16invoke_move_onlySt18move_only_functionIFiiEEi.devirt._ZZ18test_move_only_ipaiENK3$_0clEi.p0
// IPA-IR:      cir.ptr_stride
// IPA-IR:      cir.call{{.*}}@_ZZ18test_move_only_ipaiENK3$_0clEi
//
// Both call sites are redirected to their specialization. Separate prefix: the
// callers are emitted between the two clones, so this cannot be one ordered
// sequence with the block above.
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-function-devirt-ipa \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir %s -o - 2>/dev/null \
// RUN:   | FileCheck %s --check-prefix=IPA-CALL
//
// IPA-CALL-DAG: cir.call{{.*}}@_ZL12invoke_folly{{.*}}.devirt._ZZ14test_folly_ipaiENK3$_0clEi.p0
// IPA-CALL-DAG: cir.call{{.*}}@_ZL16invoke_move_only{{.*}}.devirt._ZZ18test_move_only_ipaiENK3$_0clEi.p0

//===----------------------------------------------------------------------===//
// (3) create() is reported as ANALYSIS, never as a missed devirtualization:
//     it is a construction site, so its census count is not a devirt ceiling.
//===----------------------------------------------------------------------===//
// RUN: %clang -fclangir -fclangir-function-devirt \
// RUN:   -fclangir-emit-pass-remarks -Rpass-analysis=cir-function-devirt \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=ANALYSIS
//
// ANALYSIS: remark: unifex vtable_entry::create(): type-erasure construction site, not a dispatch site

//===----------------------------------------------------------------------===//
// (4) The counters are IDENTICAL with and without evaluate-only, firings
//     included. Each STATS prefix runs against BOTH command lines.
//===----------------------------------------------------------------------===//
// REQUIRES: asserts
//
// RUN: %clang -fclangir -fclangir-function-devirt -Xclang -print-stats \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STATS
// RUN: %clang -fclangir -fclangir-function-devirt -fclangir-opt-evaluate-only \
// RUN:   -Xclang -print-stats \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STATS
//
// STATS-DAG: {{^ *}}7 cir-function-devirt {{.*}}intra-procedural type-erased call sites devirtualized
// STATS-DAG: {{^ *}}2 cir-function-devirt {{.*}}folly::Function invocation whose payload is not provably inline-buffer resident
// STATS-DAG: {{^ *}}2 cir-function-devirt {{.*}}folly::Function invocation whose payload cleared the safety gate but could not be placed
// STATS-DAG: {{^ *}}1 cir-function-devirt {{.*}}unifex vtable_entry::get() dispatch whose vtable is statically known
// STATS-DAG: {{^ *}}1 cir-function-devirt {{.*}}unifex vtable_entry::get() dispatch whose vtable arrives as a parameter
// STATS-DAG: {{^ *}}1 cir-function-devirt {{.*}}unifex vtable_entry::get() dispatch whose vtable origin is unknown in the function
