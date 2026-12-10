// cir-link names, on each constructor and on each non-constant variable of
// external or local linkage, the input that defined it; lowered, that is
// !static_init_unit. With -globalopt-static-init-units, GlobalOpt then
// evaluates b.cpp's constructors, which touch only b.cpp's variables, even
// though a.cpp's constructor of priority 102 calls out of the module and
// cannot be evaluated. Optimized TU by TU, as classic codegen is before the
// link, b.cpp's constructors were evaluated whatever a.cpp did; merged
// unoptimized, they were left to run at load time. c.cpp's constructor reads
// a.cpp's variable, so it still runs.
//
// RUN: rm -rf %t && split-file %s %t
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -c %t/a.cpp -o %t/a.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -c %t/b.cpp -o %t/b.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -O2 -c %t/c.cpp -o %t/c.o
// RUN: cir-link %t/a.o %t/b.o %t/c.o --emit-llvm --emit-llvm-text \
// RUN:     -o %t/abc.ll
// RUN: FileCheck --input-file=%t/abc.ll %s --check-prefix=TAGS
// RUN: opt -passes='lto<O2>' -globalopt-static-init-units %t/abc.ll -S \
// RUN:     -o - | FileCheck %s --check-prefix=OPT
// RUN: opt -passes='lto<O2>' %t/abc.ll -S -o - | FileCheck %s --check-prefix=OFF
//
// The tags survive lowering in pieces, and the pieces linked back together
// evaluate the same way.
// RUN: cir-link %t/a.o %t/b.o %t/c.o --partitions=2 --emit-llvm -o %t/p.bc
// RUN: llvm-link %t/p.bc %t/p.bc.1 -o %t/p-linked.bc
// RUN: opt -passes='lto<O2>' -globalopt-static-init-units %t/p-linked.bc \
// RUN:     -S -o - | FileCheck %s --check-prefix=OPT
//
// And the CIR that cir-link writes carries them, so that cir-translate lowers
// it the same way.
// RUN: cir-link %t/a.o %t/b.o %t/c.o --emit-bytecode -o %t/abc.cir
// RUN: cir-translate %t/abc.cir -cir-to-llvmir -o %t/abc-separate.ll
// RUN: diff %t/abc.ll %t/abc-separate.ll
//
// TAGS-DAG: @early = {{.*}}, !static_init_unit ![[A:[0-9]+]]
// TAGS-DAG: @cache = {{.*}}, !static_init_unit ![[B:[0-9]+]]
// TAGS-DAG: @kName = {{.*}}, !static_init_unit ![[B]]
// TAGS-DAG: @names = {{.*}}, !static_init_unit ![[B]]
// TAGS-DAG: @c_copy = {{.*}}, !static_init_unit ![[C:[0-9]+]]
// A constant needs no unit.
// TAGS-DAG: @kTable = {{.*}}constant {{[^!]*$}}
// TAGS-DAG: define internal void @_GLOBAL__I_000102() {{.*}}!static_init_unit ![[A]]
// TAGS-DAG: define internal void @_GLOBAL__sub_I_b.cpp() {{.*}}!static_init_unit ![[B]]
// TAGS-DAG: define internal void @_GLOBAL__sub_I_c.cpp() {{.*}}!static_init_unit ![[C]]
// TAGS-DAG: ![[A]] = !{!"{{.*}}a.o"}
// TAGS-DAG: ![[B]] = !{!"{{.*}}b.o"}
// TAGS-DAG: ![[C]] = !{!"{{.*}}c.o"}
//
// OPT-DAG: @llvm.global_ctors = {{.*}}[2 x {{.*}}{ i32 102, ptr @_GLOBAL__I_000102, ptr null }, {{.*}}{ i32 65535, ptr @_GLOBAL__sub_I_c.cpp, ptr null }]
// OPT-DAG: @cache = {{.*}}global %struct.Cache { i32 2, i32 0 }
// OPT-DAG: @names = {{.*}}global %struct.Names { ptr @.str }
// OPT-DAG: @c_copy = {{.*}}global i32 0
// Without it (the default), a.cpp's failure stops the evaluation of every
// constructor of a later priority.
// OFF-DAG: @llvm.global_ctors = {{.*}}[3 x {{.*}}{ i32 102, ptr @_GLOBAL__I_000102, ptr null }, {{.*}}{ i32 65535, ptr @_GLOBAL__sub_I_b.cpp, ptr null }, {{.*}}{ i32 65535, ptr @_GLOBAL__sub_I_c.cpp, ptr null }]
// OFF-DAG: @cache = {{.*}}global %struct.Cache zeroinitializer

//--- a.cpp
extern "C" int setup();
struct Early {
  Early() : v(setup()) {}
  int v;
};
__attribute__((init_priority(102))) Early early;
extern const int kTable[2] = {1, 2};

//--- b.cpp
struct Cache {
  Cache() : state(2) {}
  int state;
  int pid;
};
Cache cache;
const char *kName = "b";
struct Names {
  Names() : first(kName) {}
  const char *first;
};
Names names;

//--- c.cpp
struct Early {
  Early();
  int v;
};
extern Early early;
int c_copy = early.v;
