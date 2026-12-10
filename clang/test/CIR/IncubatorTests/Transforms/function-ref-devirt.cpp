// RUN: %clang -fclangir -fclangir-function-devirt -std=c++17 -emit-cir -S %s \
// RUN:   -o - 2>&1 | FileCheck %s

// Minimal function_ref implementation mirroring llvm::function_ref.
namespace llvm {
template <typename Fn> class function_ref;
template <typename Ret, typename... Params>
class function_ref<Ret(Params...)> {
  Ret (*callback)(long callable, Params... params) = nullptr;
  long callable;

  template <typename Callable>
  static Ret callback_fn(long callable, Params... params) {
    return (*reinterpret_cast<Callable *>(callable))(
        static_cast<Params &&>(params)...);
  }

public:
  function_ref() = default;

  template <typename Callable>
  function_ref(Callable &&c)
      : callback(callback_fn<Callable>),
        callable(reinterpret_cast<long>(&c)) {}

  Ret operator()(Params... params) const {
    return callback(callable, static_cast<Params &&>(params)...);
  }
};
} // namespace llvm

// Positive test: local lambda wrapped in function_ref should be devirtualized.
int test_funcref_lambda(int x) {
  llvm::function_ref<int(int)> ref = [](int x) { return x * 2; };
  return ref(x);
}
// CHECK-LABEL: cir.func {{.*}}@_Z19test_funcref_lambdai
// The operator() call should be replaced with a direct call to the lambda.
// CHECK:         cir.call @_ZZ19test_funcref_lambdaiENK3$_0clEi
// CHECK:         cir.return

// Positive test: lambda with captures.
int test_funcref_capture(int x) {
  int offset = 10;
  llvm::function_ref<int(int)> ref = [&offset](int x) { return x + offset; };
  return ref(x);
}
// CHECK-LABEL: cir.func {{.*}}@_Z20test_funcref_capturei
// CHECK:         cir.call @_ZZ20test_funcref_captureiENK3$_0clEi
// CHECK:         cir.return

// Positive test: multiple calls to the same devirtualized function_ref.
int test_funcref_multi(int x) {
  llvm::function_ref<int(int)> ref = [](int x) { return x + 1; };
  int a = ref(x);
  int b = ref(x);
  return a + b;
}
// CHECK-LABEL: cir.func {{.*}}@_Z18test_funcref_multii
// Both calls should be devirtualized.
// CHECK:         cir.call @_ZZ18test_funcref_multiiENK3$_0clEi
// CHECK:         cir.call @_ZZ18test_funcref_multiiENK3$_0clEi
