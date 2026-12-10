; A bundle input that is metadata has no dialect representation, so the
; import fails and names the call and the bundle.

declare void @callee()

define void @metadata() {
  call void @callee() [ "md"(metadata !"x") ]
  ret void
}
