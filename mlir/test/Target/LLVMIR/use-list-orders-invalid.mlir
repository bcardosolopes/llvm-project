// RUN: mlir-translate -verify-diagnostics -split-input-file -mlir-to-llvmir \
// RUN:   -moved-pass-translation %s

// expected-error @below{{expected a dense i32 array for llvm.use_list_orders}}
llvm.func @not_an_array(%arg0: i32) attributes {llvm.use_list_orders = 1 : i32} {
  llvm.return
}

// -----

// expected-error @below{{malformed llvm.use_list_orders}}
llvm.func @empty(%arg0: i32) attributes {llvm.use_list_orders = array<i32>} {
  llvm.return
}

// -----

// expected-error @below{{malformed llvm.use_list_orders}}
llvm.func @no_such_value(%arg0: i32) attributes {
    llvm.use_list_orders = array<i32: 2, 7, 1, 0>} {
  llvm.return
}

// -----

// expected-error @below{{malformed llvm.use_list_orders}}
llvm.func @truncated(%arg0: i32) attributes {
    llvm.use_list_orders = array<i32: 2, 0, 2, 1>} {
  llvm.return
}

// -----

// expected-error @below{{expected a permutation in llvm.use_list_orders}}
llvm.func @not_a_permutation(%arg0: i32) -> i32 attributes {
    llvm.use_list_orders = array<i32: 3, 0, 2, 1, 1>} {
  %0 = llvm.add %arg0, %arg0 : i32
  llvm.return %0 : i32
}
