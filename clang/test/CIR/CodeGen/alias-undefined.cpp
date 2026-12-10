// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-cir -verify %s -o /dev/null
// RUN: %clang_cc1 -triple aarch64-linux-android29 -fclangir -emit-llvm -verify %s -o /dev/null
// RUN: %clang_cc1 -triple aarch64-linux-android29 -emit-llvm -verify %s -o /dev/null

// An alias names its aliasee by its mangled name. ClangIR reports an alias
// to a name with no definition in the module, or to a cycle of aliases, as
// classic CodeGen does; before, it emitted the alias and lowering asserted
// on the undefined symbol.

// A static function in extern "C" is mangled, so its plain name is not
// defined, whether or not the function is used.
extern "C" {
static void sf() {}
void a1() __attribute__((alias("sf"))); // expected-error {{alias must point to a defined variable or function}} \
                                        // expected-note {{the function or variable specified in an alias must refer to its mangled name}} \
                                        // expected-note {{function by that name is mangled as "_ZL2sfv"}}
static void su() {}
void a2() __attribute__((alias("su"))); // expected-error {{alias must point to a defined variable or function}} \
                                        // expected-note {{the function or variable specified in an alias must refer to its mangled name}} \
                                        // expected-note {{function by that name is mangled as "_ZL2suv"}}
void use() { su(); }
}

// A name with no declaration, and a function that is only declared.
extern "C" void a3() __attribute__((alias("nonexistent"))); // expected-error {{alias must point to a defined variable or function}} \
                                                             // expected-note {{the function or variable specified in an alias must refer to its mangled name}}
extern "C" void declared();
extern "C" void a4() __attribute__((alias("declared"))); // expected-error {{alias must point to a defined variable or function}} \
                                                          // expected-note {{the function or variable specified in an alias must refer to its mangled name}}

// A cycle of aliases.
extern "C" void c1() __attribute__((alias("c2"))); // expected-error {{alias definition is part of a cycle}}
extern "C" void c2() __attribute__((alias("c1"))); // expected-error {{alias definition is part of a cycle}}

// An alias to an invalid ifunc gets no error of its own.
extern "C" void *undefined_resolver();
extern "C" void bad_ifunc() __attribute__((ifunc("undefined_resolver"))); // expected-error {{ifunc must point to a defined function}} \
                                                                           // expected-note {{the function specified in an ifunc must refer to its mangled name}}
extern "C" void to_bad_ifunc() __attribute__((alias("bad_ifunc")));

// Valid aliases: to a function, to a variable, and through another alias.
extern "C" void defined() {}
extern "C" void ok1() __attribute__((alias("defined")));
extern "C" void ok2() __attribute__((alias("ok1")));
extern "C" int var = 1;
extern "C" int okv __attribute__((alias("var")));
