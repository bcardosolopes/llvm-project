// A parameter that nothing reads, here `loc`, is stored by CallConvLowering's
// prolog into its slot through a bitcast, which mem2reg does not promote.
// cir-link lowers the fat object's ClangIR without the AST, and cir-dead-slots
// erases the slot: the store does not keep the argument alive, and the
// variable recorded on the slot gets the argument as its value. The code is
// the same with and without -g, and the parameter has a DWARF location.
//
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info -O2 -g \
// RUN:     -c %s -o %t.g.o
// RUN: %clang --target=aarch64-unknown-linux-android -fclangir \
// RUN:     -fclangir-fat-objects -fclangir-fat-objects-debug-info -O2 -g0 \
// RUN:     -c %s -o %t.g0.o
// RUN: cir-link %t.g.o --compile-unit-per-input --emit-llvm --emit-llvm-text \
// RUN:     -clangir-record-copies -o %t.g.ll
// RUN: cir-link %t.g0.o --compile-unit-per-input --emit-llvm \
// RUN:     --emit-llvm-text -clangir-record-copies -o %t.g0.ll
// RUN: FileCheck --input-file=%t.g.ll %s
// RUN: FileCheck --input-file=%t.g0.ll %s --check-prefix=CODE
// RUN: llc -O2 -filetype=obj %t.g.ll -o %t.g.obj
// RUN: llc -O2 -filetype=obj %t.g0.ll -o %t.g0.obj
// RUN: llvm-objdump -d --no-show-raw-insn %t.g.obj \
// RUN:     | sed -e '/file format/d' > %t.g.dis
// RUN: llvm-objdump -d --no-show-raw-insn %t.g0.obj \
// RUN:     | sed -e '/file format/d' > %t.g0.dis
// RUN: diff %t.g.dis %t.g0.dis
// RUN: llvm-dwarfdump --name=loc %t.g.obj | FileCheck %s --check-prefix=DWARF

// CHECK-LABEL: define {{.*}}@_Z5write8appenderPKcRK5specs10locale_ref(ptr %0, ptr noundef %1, ptr noundef {{.*}}%2, ptr %3)
// CHECK-NOT:     store ptr %3
// CHECK:         #dbg_value(ptr %3, ![[LOC:[0-9]+]], !DIExpression(),
// CHECK-NOT:     store ptr %3
// CHECK:         ret i64
// CHECK:       ![[LOC]] = !DILocalVariable(name: "loc", arg: 4,

// CODE-LABEL: define {{.*}}@_Z5write8appenderPKcRK5specs10locale_ref(
// CODE-NOT:     store ptr %3
// CODE:         ret i64

// DWARF:      DW_TAG_formal_parameter
// DWARF-NEXT:   DW_AT_location
// DWARF-NEXT:     DW_OP_reg3 W3
// DWARF:        DW_AT_name ("loc")

struct locale_ref {
  const void *locale_;
  locale_ref() : locale_(nullptr) {}
};
struct appender {
  void *container;
};
struct specs {
  int width, precision;
  char type;
};
struct string_view {
  const char *data;
  unsigned long size;
};
unsigned long my_strlen(const char *);
appender write_sv(appender out, string_view s, const specs &sp, locale_ref loc);
appender write_ptr(appender out, unsigned long v, const specs *sp);
bool check_cstring(char type);

appender write(appender out, const char *s, const specs &sp, locale_ref loc) {
  if (check_cstring(sp.type))
    return write_sv(out, string_view{s, my_strlen(s)}, sp, {});
  return write_ptr(out, (unsigned long)s, &sp);
}
