// Alias chains that end at an ifunc or pass through a weak alias lower as
// classic CodeGen emits them.
//
// An ifunc ends a chain: its aliasee is its resolver, so an alias of it that
// followed the chain one step further named the resolver, and a call through
// the alias ran the resolver instead of the function it picks. An alias of an
// ifunc, or a global holding an ifunc's address, also needs the ifunc to exist
// when the alias or global body is translated. An alias whose aliasee is a
// weak alias of the other kind (one name declared before it is defined, the
// other not) must point past it, as classic CodeGen's checkAliases does: an
// alias of an interposable alias does not verify.
//
// RUN: %clang_cc1 -triple aarch64-linux-android26 -fclangir -O2 \
// RUN:   -disable-llvm-passes -emit-llvm %s -o %t-cir.ll
// RUN: FileCheck --input-file=%t-cir.ll %s
// RUN: %clang_cc1 -triple aarch64-linux-android26 -O2 -disable-llvm-passes \
// RUN:   -emit-llvm %s -o %t.ll
// RUN: FileCheck --input-file=%t.ll %s

void impl_write(int *p) { *p = 1; }
void (*resolve(void))(int *) { return impl_write; }
void if_writer(int *) __attribute__((ifunc("resolve")));

// An alias of an ifunc that the unit never names otherwise.
__attribute__((visibility("hidden"))) void a_of_ifunc(int *)
    __attribute__((alias("if_writer")));
// CHECK-DAG: @a_of_ifunc = hidden alias void (ptr), ptr @if_writer

// A weak alias of an ifunc, as folly's memcpy_select_aarch64.cpp makes memcpy.
void w_of_ifunc(int *) __attribute__((weak, alias("if_writer")));
// CHECK-DAG: @w_of_ifunc = weak alias void (ptr), ptr @if_writer

// An alias of an ifunc that the unit calls before defining it.
void used_a_of_ifunc(int *);
void use_ifunc(int *p) { used_a_of_ifunc(p); if_writer(p); }
void used_a_of_ifunc(int *) __attribute__((alias("if_writer")));
// CHECK-DAG: @used_a_of_ifunc = alias void (ptr), ptr @if_writer

// A global that holds an ifunc's address.
void (*fp)(int *) = if_writer;
// CHECK-DAG: @fp = global ptr @if_writer

void impl(int *p) { *p += 1; }

// A strong alias of a weak alias that the unit calls first.
void w(int *);
void use_w(int *p) { w(p); }
void w(int *) __attribute__((weak, alias("impl")));
void a(int *) __attribute__((alias("w")));
// CHECK-DAG: @w = weak alias void (ptr), ptr @impl
// CHECK-DAG: @a = alias void (ptr), ptr @impl

// A strong alias, called first, of a weak alias that is not.
void b(int *);
void use_b(int *p) { b(p); }
void w2(int *) __attribute__((weak, alias("impl")));
void b(int *) __attribute__((alias("w2")));
// CHECK-DAG: @w2 = weak alias void (ptr), ptr @impl
// CHECK-DAG: @b = alias void (ptr), ptr @impl

// CHECK-DAG: @if_writer = ifunc void (ptr), ptr @resolve
