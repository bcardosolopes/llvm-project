; RUN: mlir-translate -import-llvm %s | FileCheck %s --check-prefix=IMPORT
; RUN: mlir-translate -import-llvm %s | mlir-translate -mlir-to-llvmir | FileCheck %s

; `captures(none)` stays `llvm.nocapture`; every other capture info comes back
; as `llvm.captures`, so a parameter that only escapes through the return
; value, or whose address is only compared with null, keeps saying so.

; IMPORT-LABEL: llvm.func @ext
; IMPORT-SAME: (!llvm.ptr {llvm.nocapture}, !llvm.ptr {llvm.captures = {{[0-9]+}} : i64}, !llvm.ptr {llvm.captures = {{[0-9]+}} : i64}, !llvm.ptr {llvm.captures = {{[0-9]+}} : i64}, !llvm.ptr {llvm.captures = {{[0-9]+}} : i64}, !llvm.ptr {llvm.captures = {{[0-9]+}} : i64}, !llvm.ptr)
; CHECK: declare void @ext(ptr captures(none), ptr captures(address), ptr captures(address_is_null), ptr captures(ret: address, provenance), ptr captures(provenance), ptr captures(read_provenance), ptr)
declare void @ext(ptr captures(none), ptr captures(address), ptr captures(address_is_null), ptr captures(ret: address, provenance), ptr captures(provenance), ptr captures(read_provenance), ptr)

; IMPORT-LABEL: llvm.func @returns_arg
; IMPORT-SAME: (%{{.*}}: !llvm.ptr {llvm.captures = {{[0-9]+}} : i64}, %{{.*}}: !llvm.ptr {llvm.nocapture}, %{{.*}}: !llvm.ptr {llvm.captures = {{[0-9]+}} : i64})
; CHECK: define ptr @returns_arg(ptr captures(ret: address, provenance) %{{.*}}, ptr captures(none) %{{.*}}, ptr captures(address_is_null) %{{.*}})
define ptr @returns_arg(ptr captures(ret: address, provenance) %p, ptr captures(none) %q, ptr captures(address_is_null) %r) {
  ; CHECK: call void @ext(ptr captures(none) %{{.*}}, ptr captures(address) %{{.*}}, ptr %{{.*}}, ptr captures(ret: address, provenance) %{{.*}}, ptr %{{.*}}, ptr %{{.*}}, ptr %{{.*}})
  call void @ext(ptr captures(none) %q, ptr captures(address) %q, ptr %r, ptr captures(ret: address, provenance) %p, ptr %p, ptr %p, ptr %p)
  ret ptr %p
}
