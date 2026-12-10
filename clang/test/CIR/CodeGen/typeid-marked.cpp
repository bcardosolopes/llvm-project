// -fmark-polymorphic-typeid under ClangIR. The RTTI read of each polymorphic
// typeid is cir.vtable.typeid_load, which names the operand's static type and
// lowers to llvm.intr.typeid.load, and then to the same llvm.typeid.load call
// that classic CodeGen emits. The module carries the Min module flag
// "Polymorphic Typeid Marked". The vtable pointer load, the null check and
// __cxa_bad_typeid stay. Without the flag nothing changes.
//
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fmark-polymorphic-typeid -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CIR,CIR-ABS
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fmark-polymorphic-typeid \
// RUN:   -fexperimental-relative-c++-abi-vtables -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CIR,CIR-REL
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fmark-polymorphic-typeid -fclangir -emit-mlir=llvm %s \
// RUN:   -o - | FileCheck %s --check-prefix=MLIR
//
// LLVM IR from ClangIR and from classic CodeGen, checked by the same lines:
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fmark-polymorphic-typeid -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir.ll
// RUN: FileCheck %s --input-file=%t-cir.ll --check-prefixes=LLVM,LLVM-ABS
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fmark-polymorphic-typeid -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-ogcg.ll
// RUN: FileCheck %s --input-file=%t-ogcg.ll --check-prefixes=LLVM,LLVM-ABS
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fmark-polymorphic-typeid \
// RUN:   -fexperimental-relative-c++-abi-vtables -fclangir -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-cir-rel.ll
// RUN: FileCheck %s --input-file=%t-cir-rel.ll --check-prefixes=LLVM,LLVM-REL
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fmark-polymorphic-typeid \
// RUN:   -fexperimental-relative-c++-abi-vtables -emit-llvm \
// RUN:   -disable-llvm-passes %s -o %t-ogcg-rel.ll
// RUN: FileCheck %s --input-file=%t-ogcg-rel.ll --check-prefixes=LLVM,LLVM-REL
//
// The two producers emit template instances and lambdas in different orders,
// so each of those is checked on its own:
// RUN: FileCheck %s --input-file=%t-cir.ll --check-prefix=TA
// RUN: FileCheck %s --input-file=%t-ogcg.ll --check-prefix=TA
// RUN: FileCheck %s --input-file=%t-cir.ll --check-prefix=TB
// RUN: FileCheck %s --input-file=%t-ogcg.ll --check-prefix=TB
// RUN: FileCheck %s --input-file=%t-cir.ll --check-prefix=LAMBDA
// RUN: FileCheck %s --input-file=%t-ogcg.ll --check-prefix=LAMBDA
// RUN: FileCheck %s --input-file=%t-cir.ll --check-prefix=CORO
// RUN: FileCheck %s --input-file=%t-ogcg.ll --check-prefix=CORO
//
// And the two producers make the same marks, as many of each:
// RUN: grep -o 'llvm.typeid.load(ptr %[^,]*, metadata ![^,]*, i1 [a-z]*)' \
// RUN:   %t-cir.ll | sed 's/(ptr %[^,]*,/(ptr,/' | sort > %t-cir.marks
// RUN: grep -o 'llvm.typeid.load(ptr %[^,]*, metadata ![^,]*, i1 [a-z]*)' \
// RUN:   %t-ogcg.ll | sed 's/(ptr %[^,]*,/(ptr,/' | sort > %t-ogcg.marks
// RUN: diff %t-cir.marks %t-ogcg.marks
// RUN: grep -o 'llvm.typeid.load(ptr %[^,]*, metadata ![^,]*, i1 [a-z]*)' \
// RUN:   %t-cir-rel.ll | sed 's/(ptr %[^,]*,/(ptr,/' | sort > %t-cir-rel.marks
// RUN: grep -o 'llvm.typeid.load(ptr %[^,]*, metadata ![^,]*, i1 [a-z]*)' \
// RUN:   %t-ogcg-rel.ll | sed 's/(ptr %[^,]*,/(ptr,/' | sort > %t-ogcg-rel.marks
// RUN: diff %t-cir-rel.marks %t-ogcg-rel.marks
//
// Without the flag:
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-cir %s -o - \
// RUN:   | FileCheck %s --check-prefix=CIR-OFF \
// RUN:       --implicit-check-not=typeid_load --implicit-check-not=typeid_marked
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android -fcxx-exceptions \
// RUN:   -fexceptions -fclangir -emit-llvm -disable-llvm-passes %s -o - \
// RUN:   | FileCheck %s --check-prefix=LLVM-OFF \
// RUN:       --implicit-check-not=llvm.typeid.load \
// RUN:       --implicit-check-not='Polymorphic Typeid Marked'

namespace std {
class type_info {
public:
  virtual ~type_info();
  const char *name() const;
};
template <typename T, typename... Args> struct coroutine_traits;
template <typename Promise = void> struct coroutine_handle;
template <> struct coroutine_handle<void> {
  static coroutine_handle from_address(void *addr) noexcept { return {}; }
  void *address() const noexcept { return nullptr; }
};
template <typename Promise> struct coroutine_handle : coroutine_handle<void> {
  static coroutine_handle from_address(void *addr) noexcept { return {}; }
};
struct suspend_never {
  bool await_ready() const noexcept { return true; }
  void await_suspend(coroutine_handle<>) const noexcept {}
  void await_resume() const noexcept {}
};
} // namespace std

struct A {
  virtual ~A();
};
struct B : A {};
struct NotPolymorphic {
  int x;
};
namespace {
struct Local {
  virtual ~Local() {}
};
} // namespace

void use(const std::type_info &);

// CIR:  module {{.*}}cir.polymorphic_typeid_marked
// MLIR: module {{.*}}cir.polymorphic_typeid_marked

// typeid(*p) checks the pointer for null and throws std::bad_typeid.
// CIR-LABEL:   cir.func {{.*}}@_Z9ofPointerP1A(
// CIR:           cir.call @__cxa_bad_typeid()
// CIR:           cir.vtable.get_vptr
// CIR-ABS:       cir.vtable.typeid_load %{{.*}}, "_ZTS1A" : !cir.vptr -> !cir.ptr<!u8i>
// CIR-REL:       cir.vtable.typeid_load %{{.*}}, "_ZTS1A" relative_layout : !cir.vptr -> !cir.ptr<!u8i>
// CIR-NOT:       cir.ptr_stride
// CIR-NOT:       load.relative
// CIR:           cir.return
// MLIR-LABEL:  llvm.func @_Z9ofPointerP1A(
// MLIR:          llvm.call @__cxa_bad_typeid()
// MLIR:          llvm.intr.typeid.load %{{.*}} {type_name = "_ZTS1A"} : !llvm.ptr
// LLVM-LABEL:  define {{.*}}@_Z9ofPointerP1A(
// LLVM:          call void @__cxa_bad_typeid()
// LLVM-ABS:      call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 false)
// LLVM-REL:      call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 true)
// LLVM-NOT:      load.relative
// LLVM:          ret ptr
// CIR-OFF-LABEL: cir.func {{.*}}@_Z9ofPointerP1A(
// CIR-OFF:         cir.call @__cxa_bad_typeid()
// CIR-OFF:         cir.ptr_stride
// CIR-OFF:         cir.load
// LLVM-OFF-LABEL: define {{.*}}@_Z9ofPointerP1A(
// LLVM-OFF:         getelementptr inbounds ptr, ptr %{{.*}}, i64 -1
const std::type_info &ofPointer(A *a) { return typeid(*a); }

// typeid of a reference has no null check.
// CIR-LABEL:   cir.func {{.*}}@_Z11ofReferenceR1A(
// CIR-NOT:       __cxa_bad_typeid
// CIR:           cir.vtable.typeid_load %{{.*}}, "_ZTS1A"
// LLVM-LABEL:  define {{.*}}@_Z11ofReferenceR1A(
// LLVM-NOT:      __cxa_bad_typeid
// LLVM:          call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 {{false|true}})
const std::type_info &ofReference(A &a) { return typeid(a); }

// The name is that of the unqualified static type.
// CIR-LABEL:   cir.func {{.*}}@_Z7ofConstPK1B(
// CIR:           cir.vtable.typeid_load %{{.*}}, "_ZTS1B"
// LLVM-LABEL:  define {{.*}}@_Z7ofConstPK1B(
// LLVM:          call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1B", i1 {{false|true}})
const std::type_info &ofConst(const B *b) { return typeid(*b); }

// A type with internal linkage is named by its mangled type name too.
// CIR-LABEL:   cir.func {{.*}}@_Z7ofLocalPv(
// CIR:           cir.vtable.typeid_load %{{.*}}, "_ZTSN12_GLOBAL__N_15LocalE"
// LLVM-LABEL:  define {{.*}}@_Z7ofLocalPv(
// LLVM:          call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTSN12_GLOBAL__N_15LocalE", i1 {{false|true}})
const std::type_info &ofLocal(void *p) {
  return typeid(*static_cast<Local *>(p));
}

// Inside a try, __cxa_bad_typeid is invoked; the read is still marked.
// CIR-LABEL:   cir.func {{.*}}@_Z5ofTryP1A(
// CIR:           cir.vtable.typeid_load %{{.*}}, "_ZTS1A"
// LLVM-LABEL:  define {{.*}}@_Z5ofTryP1A(
// LLVM:          invoke void @__cxa_bad_typeid()
// LLVM:          call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 {{false|true}})
const char *ofTry(A *a) {
  try {
    return typeid(*a).name();
  } catch (...) {
    return nullptr;
  }
}

// No vtable read, so no mark: typeid of a type, of a complete object, and of
// an expression whose type is not polymorphic.
// CIR-LABEL:   cir.func {{.*}}@_Z7noReadsP14NotPolymorphic(
// CIR-NOT:       cir.vtable.typeid_load
// CIR:           cir.return
// LLVM-LABEL:  define {{.*}}@_Z7noReadsP14NotPolymorphic(
// LLVM-NOT:      llvm.typeid.load
// LLVM:          ret void
void noReads(NotPolymorphic *np) {
  A complete;
  use(typeid(A));
  use(typeid(complete));
  use(typeid(*np));
}

// Template instances name the static type of their own instance.
// TA-LABEL:    define {{.*}}@_Z10ofTemplateI1AERKSt9type_infoPT_(
// TA:            call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 false)
// TA:            ret ptr
// TB-LABEL:    define {{.*}}@_Z10ofTemplateI1BERKSt9type_infoPT_(
// TB:            call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1B", i1 false)
// TB:            ret ptr
// CIR-DAG:     cir.func {{.*}}@_Z10ofTemplateI1AERKSt9type_infoPT_(
// CIR-DAG:     cir.func {{.*}}@_Z10ofTemplateI1BERKSt9type_infoPT_(
template <typename T> const std::type_info &ofTemplate(T *t) {
  return typeid(*t);
}
void instantiate(A *a, B *b) {
  use(ofTemplate(a));
  use(ofTemplate(b));
}

// A lambda's typeid names its operand's static type.
// LAMBDA-LABEL: define {{.*}}@"_ZZ8ofLambdaP1BENK3$_0clEv"(
// LAMBDA:         call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1B", i1 false)
// LAMBDA:         ret ptr
void ofLambda(B *b) {
  use([b]() -> const std::type_info & { return typeid(*b); }());
}

// A typeid in a coroutine body.
// CORO-LABEL:  define {{.*}}@_Z11ofCoroutineP1B(
// CORO:          {{call|invoke}} void @__cxa_bad_typeid()
// CORO:          call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1B", i1 false)
// CORO:          ret void
struct Task {
  struct promise_type {
    Task get_return_object() { return {}; }
    std::suspend_never initial_suspend() noexcept { return {}; }
    std::suspend_never final_suspend() noexcept { return {}; }
    void return_void() {}
    void unhandled_exception() {}
  };
};
template <> struct std::coroutine_traits<Task, B *> {
  using promise_type = Task::promise_type;
};
Task ofCoroutine(B *b) {
  use(typeid(*b));
  co_return;
}

// LLVM: !{i32 8, !"Polymorphic Typeid Marked", i32 1}
