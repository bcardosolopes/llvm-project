// cir.polymorphic_typeid_marked lowers to the "Polymorphic Typeid Marked"
// module flag, which LLVM merges by Min: a link says that every polymorphic
// typeid is marked only if every input does. So cir-link keeps the attribute
// when all inputs carry it and drops it, in any input order, when one does
// not. The marked input's reads stay marked either way.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O1 -fmark-polymorphic-typeid \
// RUN:     -c %t/marked.cpp -o %t/marked.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O1 -fmark-polymorphic-typeid \
// RUN:     -c %t/marked-c.c -o %t/marked-c.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O1 -c %t/unmarked.cpp -o %t/unmarked.o
//
// RUN: cir-link %t/marked.o %t/marked-c.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/all-marked.ll
// RUN: FileCheck --input-file=%t/all-marked.ll %s --check-prefix=MARKED
// RUN: cir-link %t/marked.o %t/unmarked.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/marked-first.ll
// RUN: FileCheck --input-file=%t/marked-first.ll %s --check-prefix=MIXED
// RUN: cir-link %t/unmarked.o %t/marked.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/unmarked-first.ll
// RUN: FileCheck --input-file=%t/unmarked-first.ll %s --check-prefix=MIXED
// RUN: cir-link %t/marked.o %t/unmarked.o %t/marked-c.o --emit-llvm \
// RUN:     --emit-llvm-text -o %t/three.ll
// RUN: FileCheck --input-file=%t/three.ll %s --check-prefix=MIXED
//
// MARKED: call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 false)
// MARKED: !{i32 8, !"Polymorphic Typeid Marked", i32 1}
// MIXED: call ptr @llvm.typeid.load(ptr %{{.*}}, metadata !"_ZTS1A", i1 false)
// MIXED-NOT: Polymorphic Typeid Marked

//--- marked.cpp
namespace std { class type_info; }
struct A { virtual ~A(); };
const std::type_info &marked(A *a) { return typeid(*a); }

//--- marked-c.c
int plain(int x) { return x + 1; }

//--- unmarked.cpp
namespace std { class type_info; }
struct B { virtual ~B(); };
const std::type_info &unmarked(B *b) { return typeid(*b); }
