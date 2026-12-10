; The loads Clang emits for typeid without -fmark-polymorphic-typeid; compared
; with ../typeid-load.ll.

define ptr @absolute(ptr %vtable) {
  %slot = getelementptr inbounds ptr, ptr %vtable, i64 -1
  %ti = load ptr, ptr %slot, align 8
  ret ptr %ti
}

define ptr @relative(ptr %vtable) {
  %proxy = call ptr @llvm.load.relative.i32(ptr %vtable, i32 -4)
  %ti = load ptr, ptr %proxy, align 8
  ret ptr %ti
}

define i1 @same_dynamic_type(ptr %a, ptr %b) {
  %va = load ptr, ptr %a, align 8
  %sa = getelementptr inbounds ptr, ptr %va, i64 -1
  %ta = load ptr, ptr %sa, align 8
  %vb = load ptr, ptr %b, align 8
  %sb = getelementptr inbounds ptr, ptr %vb, i64 -1
  %tb = load ptr, ptr %sb, align 8
  %c = icmp eq ptr %ta, %tb
  ret i1 %c
}

declare ptr @llvm.load.relative.i32(ptr, i32)
