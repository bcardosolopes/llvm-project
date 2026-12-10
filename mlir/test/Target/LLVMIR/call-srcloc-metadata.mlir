// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s
// RUN: mlir-opt %s --verify-roundtrip -o /dev/null

// A call or an invoke of a function with the `error` or `warning` attribute
// carries one `!srcloc` cookie, which the export writes again. A call
// without the attribute gets no `!srcloc`.

llvm.func @warn()
llvm.func @__gxx_personality_v0(...) -> i32

// CHECK-LABEL: define void @call_srcloc
llvm.func @call_srcloc() attributes {personality = @__gxx_personality_v0} {
  // CHECK: call void @warn(), !srcloc ![[CALL:[0-9]+]]
  llvm.call @warn() {srcloc = array<i64: 42>} : () -> ()
  // CHECK: call void @warn(){{$}}
  llvm.call @warn() : () -> ()
  // CHECK: invoke void @warn()
  // CHECK-NEXT: to label %{{.*}} unwind label %{{.*}}, !srcloc ![[INVOKE:[0-9]+]]
  llvm.invoke @warn() to ^bb1 unwind ^bb2 {srcloc = array<i64: 77>} : () -> ()
^bb1:
  llvm.return
^bb2:
  %0 = llvm.landingpad cleanup : !llvm.struct<(ptr, i32)>
  llvm.return
}

// CHECK-DAG: ![[CALL]] = !{i64 42}
// CHECK-DAG: ![[INVOKE]] = !{i64 77}
