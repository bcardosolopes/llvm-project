// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android21 -emit-llvm %s -o - \
// RUN:   -mllvm -skip-local-dtor-vptr-resets \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ON,DROP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android21 -emit-llvm %s -o - \
// RUN:   | FileCheck %s --check-prefixes=CHECK,OFF,KEEP
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android21 -emit-llvm %s \
// RUN:   -o /dev/null -mllvm -skip-local-dtor-vptr-resets \
// RUN:   -mllvm -pass-remarks=skip-local-dtor-vptr-resets \
// RUN:   -Wno-final-dtor-non-final-class 2>&1 \
// RUN:   | FileCheck %s --check-prefix=REMARK --implicit-check-not=remark:
//
// A class read from a PCH keeps its stores.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android21 -x c++-header \
// RUN:   -emit-pch %S/Inputs/skip-local-dtor-vptr-resets.h -o %t.pch
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android21 -emit-llvm %s -o - \
// RUN:   -include-pch %t.pch -DUSE_PCH -mllvm -skip-local-dtor-vptr-resets \
// RUN:   | FileCheck %s --check-prefixes=CHECK,ON,KEEP
//
// So does every class of an incremental translation unit (clang-repl).
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-android21 -emit-llvm %s -o - \
// RUN:   -fincremental-extensions -mllvm -skip-local-dtor-vptr-resets \
// RUN:   | FileCheck %s --check-prefixes=CHECK,OFF,KEEP
//
// So does a class whose vtable pointers are signed.
// RUN: %clang_cc1 -std=c++20 -triple aarch64-linux-gnu -fptrauth-calls \
// RUN:   -emit-llvm %s -o - -mllvm -skip-local-dtor-vptr-resets \
// RUN:   | FileCheck %s --check-prefix=PAUTH

// A destructor stores its class's vtable address points into the object's
// vtable pointers before its body runs. With -skip-local-dtor-vptr-resets
// those stores are dropped for a class that no other translation unit can
// name and that no class of this translation unit derives from, because then
// every object of the class is a complete object whose constructor stored the
// same values.

#ifndef USE_PCH
#include "Inputs/skip-local-dtor-vptr-resets.h"
#endif

struct Other {
  virtual ~Other();
  virtual void g();
};

namespace {
InHeader::~InHeader() { f(); }

// No subclass: dropped.
struct Leaf : Base {
  ~Leaf() override;
};
Leaf::~Leaf() { f(); }

// Two vtable pointers, both dropped.
struct Multi : Base, Other {
  ~Multi() override;
};
Multi::~Multi() { f(); }

// A subclass defined after the destructor keeps the stores, also through a
// chain of subclasses. Only the last class drops them.
struct Parent : Base {
  ~Parent() override;
};
Parent::~Parent() { f(); }
struct Child : Parent {
  ~Child() override;
};
Child::~Child() { f(); }
struct GrandChild : Child {
  ~GrandChild() override;
};
GrandChild::~GrandChild() { f(); }

// Subclasses that exist only in template instantiations and local classes.
struct ByTemplate : Base {
  ~ByTemplate() override;
};
ByTemplate::~ByTemplate() { f(); }
struct ByLocal : Base {
  ~ByLocal() override;
};
ByLocal::~ByLocal() { f(); }
struct ByFunctionTemplate : Base {
  ~ByFunctionTemplate() override;
};
ByFunctionTemplate::~ByFunctionTemplate() { f(); }
struct ByGenericLambda : Base {
  ~ByGenericLambda() override;
};
ByGenericLambda::~ByGenericLambda() { f(); }

// A virtual base: the base destructor takes its vtable pointers from a VTT.
struct VirtualBase : virtual Base {
  ~VirtualBase() override;
};
VirtualBase::~VirtualBase() { f(); }

struct Tag {};
} // namespace

template <class B> struct Wrap : B {
  ~Wrap() override { this->f(); }
};
void useWrap() { Wrap<ByTemplate> W; }

void useLocal() {
  struct Local : ByLocal {
    ~Local() override { f(); }
  };
  Local L;
}

template <class B> void makeLocal() {
  struct InFunctionTemplate : B {
    ~InFunctionTemplate() override { this->f(); }
  };
  InFunctionTemplate I;
}
void useFunctionTemplate() { makeLocal<ByFunctionTemplate>(); }

template <class T> struct TypeTag {
  using type = T;
};
void useGenericLambda() {
  auto L = [](auto Tag) {
    struct InGenericLambda : decltype(Tag)::type {
      ~InGenericLambda() override { this->f(); }
    };
    InGenericLambda I;
  };
  L(TypeTag<ByGenericLambda>());
}

// A class with external linkage keeps the stores.
struct External : Base {
  ~External() override;
};
External::~External() { f(); }

// A specialization on a type with internal linkage drops them; one on a type
// with external linkage keeps them.
template <class T> struct Box : Base {
  ~Box() override;
};
template <class T> Box<T>::~Box() { f(); }
void useBox() {
  Box<Tag> Local;
  Box<int> Shared;
}

// An internal_linkage attribute gives a class internal linkage, but every
// translation unit that includes its definition names the same class. So the
// class keeps its stores, and so does a specialization on such a class.
struct __attribute__((internal_linkage)) AttrInternal : Base {
  ~AttrInternal() override;
};
AttrInternal::~AttrInternal() { f(); }
void useAttrInternal() { AttrInternal A; }
struct __attribute__((internal_linkage)) AttrTag {};
void useAttrBox() { Box<AttrTag> B; }

// A lambda of a function that is not inline is unique to this translation
// unit, and so is a specialization on its type. A lambda of an inline
// function is not.
template <class F> struct Call : Base {
  F Fn;
  Call(F Fn) : Fn(Fn) {}
  ~Call() override { Fn(); }
};
void useCall() {
  auto L = [] {};
  Call<decltype(L)> C(L);
}
inline void inlineCall() {
  auto L = [] {};
  Call<decltype(L)> C(L);
}
void useInlineCall() { inlineCall(); }

// Nor does a type that only looks unique to this translation unit: a
// specialization on a lambda of an inline variable and an internal_linkage
// class; a local class of an inline function with an internal_linkage
// class in its signature; a specialization on a member of an
// internal_linkage class; a local class of a lambda in a class; and, to be
// safe, a lambda at namespace scope.
inline auto SharedLambda = [] {};
template <class T, class U> struct Pair : Base {
  ~Pair() override;
};
template <class T, class U> Pair<T, U>::~Pair() { f(); }
void usePair() { Pair<decltype(SharedLambda), AttrTag> P; }
inline auto makeInline(AttrTag *) {
  struct InInlineSignature : Base {
    ~InInlineSignature() override { f(); }
  };
  return InInlineSignature();
}
void useMakeInline() { makeInline(nullptr); }
struct __attribute__((internal_linkage)) AttrHolder {
  int X;
};
template <int AttrHolder::*P> struct ByMember : Base {
  ~ByMember() override { f(); }
};
void useByMember() { ByMember<&AttrHolder::X> M; }
struct AliasHolder {
  using L = decltype([] {
    struct InClassLambda : Base {
      ~InClassLambda() override { f(); }
    };
    return InClassLambda();
  }());
};
void useAliasHolder() { AliasHolder::L A; }
auto NamespaceLambda = [] {};
void useNamespaceCall() { Call<decltype(NamespaceLambda)> C(NamespaceLambda); }

// A local class of a static function is unique to this translation unit,
// even when the function is inline.
static inline void staticLocal() {
  struct InStatic : Base {
    ~InStatic() override { f(); }
  };
  InStatic S;
}
void useStaticLocal() { staticLocal(); }

// A class without a name at namespace scope is a different type in each
// translation unit, so it drops them. A class without a name inside a class
// with external linkage is not, so it keeps them.
struct NonTrivial {
  ~NonTrivial();
};
struct : Base {
  NonTrivial N;
} UnnamedGlobal;
struct Holder {
  struct : Base {
    NonTrivial N;
  } Member;
};
Holder HolderGlobal;

// A local class of an inline function can be named by other translation
// units through the function, so it keeps the stores.
inline void inlineLocal() {
  struct InInline : Base {
    ~InInline() override { f(); }
  };
  InInline I;
}
void useInlineLocal() { inlineLocal(); }

// A final class or a final destructor makes no store, with or without the
// option.
struct Final final : Base {
  ~Final() override;
};
Final::~Final() { f(); }
struct FinalDtor : Base {
  ~FinalDtor() final;
};
FinalDtor::~FinalDtor() { f(); }

void useAll() {
  InHeader H;
  Leaf A;
  Multi B;
  GrandChild C;
  VirtualBase D;
}

// CHECK-LABEL: define dso_local void @_ZN8ExternalD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTV8External
// CHECK:         ret void

// CHECK-LABEL: define dso_local void @_ZN5FinalD2Ev(
// CHECK-NOT:     @_ZTV5Final
// CHECK:         ret void

// CHECK-LABEL: define dso_local void @_ZN9FinalDtorD2Ev(
// CHECK-NOT:     @_ZTV9FinalDtor
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_110ByTemplateD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_110ByTemplateE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_17ByLocalD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_17ByLocalE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZZ8useLocalvEN5LocalD2Ev(
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTVZ8useLocalvE5Local
// ON-NOT:        @_ZTVZ8useLocalvE5Local
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_115ByGenericLambdaD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_115ByGenericLambdaE
// CHECK:         ret void

// CHECK-LABEL: define internal void @"_ZZZ16useGenericLambdavENK3$_0clI7TypeTagIN12_GLOBAL__N_115ByGenericLambdaEEEEDaT_EN15InGenericLambdaD2Ev"(
// OFF:           store ptr getelementptr inbounds {{.*}}@"_ZTVZZ16useGenericLambdavENK3$_0clI7TypeTagIN12_GLOBAL__N_115ByGenericLambdaEEEEDaT_E15InGenericLambda"
// ON-NOT:        @"_ZTVZZ16useGenericLambdavENK3$_0clI7TypeTagIN12_GLOBAL__N_115ByGenericLambdaEEEEDaT_E15InGenericLambda"
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZNL12AttrInternalD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVL12AttrInternal
// CHECK:         ret void

// CHECK-LABEL: define linkonce_odr void @_ZN4CallIZ10inlineCallvEUlvE_ED2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTV4CallIZ10inlineCallvEUlvE_E
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZZ10makeInlinePL7AttrTagEN17InInlineSignatureD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVZ10makeInlinePL7AttrTagE17InInlineSignature
// CHECK:         ret void

// CHECK-LABEL: define internal void @"_ZZNK11AliasHolder3$_2clEvEN13InClassLambdaD2Ev"(
// CHECK:         store ptr getelementptr inbounds {{.*}}@"_ZTVZNK11AliasHolder3$_2clEvE13InClassLambda"
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZZL11staticLocalvEN8InStaticD2Ev(
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTVZL11staticLocalvE8InStatic
// ON-NOT:        @_ZTVZL11staticLocalvE8InStatic
// CHECK:         ret void

// CHECK-LABEL: define internal void @"_ZN3$_4D2Ev"(
// OFF:           store ptr getelementptr inbounds {{.*}}@"_ZTV3$_4"
// ON-NOT:        @"_ZTV3$_4"
// CHECK:         ret void

// CHECK-LABEL: define linkonce_odr void @_ZZ11inlineLocalvEN8InInlineD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVZ11inlineLocalvE8InInline
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_16ParentD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_16ParentE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_15ChildD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_15ChildE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_111VirtualBaseD2Ev(
// CHECK:         store ptr %{{.*}}, ptr %this1
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_110GrandChildD2Ev(
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_110GrandChildE
// ON-NOT:        @_ZTVN12_GLOBAL__N_110GrandChildE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_15MultiD2Ev(
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_15MultiE, i32 0, i32 0, i32 2), ptr %this1
// OFF:           %add.ptr = getelementptr inbounds i8, ptr %this1, i64 8
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_15MultiE, i32 0, i32 1, i32 2), ptr %add.ptr
// ON-NOT:        @_ZTVN12_GLOBAL__N_15MultiE
// ON-NOT:        %add.ptr
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_14LeafD2Ev(
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_14LeafE
// ON-NOT:        @_ZTVN12_GLOBAL__N_14LeafE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_18InHeaderD2Ev(
// KEEP:          store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_18InHeaderE
// DROP-NOT:      @_ZTVN12_GLOBAL__N_18InHeaderE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN4WrapIN12_GLOBAL__N_110ByTemplateEED2Ev(
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTV4WrapIN12_GLOBAL__N_110ByTemplateEE
// ON-NOT:        @_ZTV4WrapIN12_GLOBAL__N_110ByTemplateEE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN12_GLOBAL__N_118ByFunctionTemplateD2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN12_GLOBAL__N_118ByFunctionTemplateE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZZ9makeLocalIN12_GLOBAL__N_118ByFunctionTemplateEEvvEN18InFunctionTemplateD2Ev(
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTVZ9makeLocalIN12_GLOBAL__N_118ByFunctionTemplateEEvvE18InFunctionTemplate
// ON-NOT:        @_ZTVZ9makeLocalIN12_GLOBAL__N_118ByFunctionTemplateEEvvE18InFunctionTemplate
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN3BoxIN12_GLOBAL__N_13TagEED2Ev(
// OFF:           store ptr getelementptr inbounds {{.*}}@_ZTV3BoxIN12_GLOBAL__N_13TagEE
// ON-NOT:        @_ZTV3BoxIN12_GLOBAL__N_13TagEE
// CHECK:         ret void

// CHECK-LABEL: define linkonce_odr void @_ZN3BoxIiED2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTV3BoxIiE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN3BoxIL7AttrTagED2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTV3BoxIL7AttrTagE
// CHECK:         ret void

// CHECK-LABEL: define internal void @"_ZN4CallIZ7useCallvE3$_0ED2Ev"(
// OFF:           store ptr getelementptr inbounds {{.*}}@"_ZTV4CallIZ7useCallvE3$_0E"
// ON-NOT:        @"_ZTV4CallIZ7useCallvE3$_0E"
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN4PairIN12SharedLambdaMUlvE_EL7AttrTagED2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTV4PairIN12SharedLambdaMUlvE_EL7AttrTagE
// CHECK:         ret void

// CHECK-LABEL: define internal void @_ZN8ByMemberIXadL_ZNL10AttrHolder1XEEEED2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTV8ByMemberIXadL_ZNL10AttrHolder1XEEEE
// CHECK:         ret void

// CHECK-LABEL: define internal void @"_ZN4CallI3$_3ED2Ev"(
// CHECK:         store ptr getelementptr inbounds {{.*}}@"_ZTV4CallI3$_3E"
// CHECK:         ret void

// CHECK-LABEL: define linkonce_odr void @_ZN6HolderUt_D2Ev(
// CHECK:         store ptr getelementptr inbounds {{.*}}@_ZTVN6HolderUt_E
// CHECK:         ret void

// PAUTH-LABEL: define internal void @_ZN12_GLOBAL__N_14LeafD2Ev(
// PAUTH:         call i64 @llvm.ptrauth.sign(
// PAUTH:         store ptr {{.*}}, ptr %this1
// PAUTH:         ret void

// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of Local{{$}}
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of {{.*}}InGenericLambda
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of (anonymous namespace)::GrandChild
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of (anonymous namespace)::Multi
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of (anonymous namespace)::Multi
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of (anonymous namespace)::Leaf
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of (anonymous namespace)::InHeader
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of Wrap<(anonymous namespace)::ByTemplate>
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of {{.*}}InFunctionTemplate
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of Box<(anonymous namespace)::Tag>
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of (unnamed struct at {{.*}})
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of Call<(lambda at {{.*}})>
// REMARK-DAG: remark: {{.*}}: dropped a vtable pointer reset in the destructor of InStatic
