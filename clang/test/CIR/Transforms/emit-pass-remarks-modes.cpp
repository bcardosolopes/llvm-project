// Verify that -fclangir-emit-pass-remarks takes an optional =<mode> value and
// that the bare flag, =stream, and =embed behave correctly:
//   - bare == =stream (back-compat): route the applied/missed records through
//     clang's -Rpass / -Rpass-missed infrastructure (stderr).
//   - =embed: emit NO stderr remark and instead serialize the SAME per-site
//     records into the .cir_opportunity object-file section as JSON.
//
// The two transports carry the identical payload; only the destination differs.

// --- back-compat: the bare flag behaves as =stream -------------------------
// RUN: %clang -fclangir -O1 -fclangir-function-devirt \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-emit-pass-remarks \
// RUN:   -Rpass=cir -Rpass-missed=cir \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STREAM

// --- explicit =stream is identical to the bare flag ------------------------
// RUN: %clang -fclangir -O1 -fclangir-function-devirt \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-emit-pass-remarks=stream \
// RUN:   -Rpass=cir -Rpass-missed=cir \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -emit-cir -S %s -o /dev/null \
// RUN:   2>&1 | FileCheck %s --check-prefix=STREAM

// STREAM-DAG: remark: promoted to stack allocation{{.*}}-Rpass=cir-make-shared-stack-promo
// STREAM-DAG: remark: {{.*}}std::function alloca used as non-this operand{{.*}}{{\[}}addressable{{\]}}{{.*}}-Rpass-missed=cir-function-devirt

// --- =embed: no stderr remark; records land in the .cir_opportunity section -
// RUN: %clang -fclangir -O1 -fclangir-function-devirt \
// RUN:   -fclangir-make-shared-stack-promo -fclangir-emit-pass-remarks=embed \
// RUN:   -std=c++17 -fcxx-exceptions -fexceptions -c %s -o %t.o \
// RUN:   2>&1 | FileCheck %s --allow-empty --check-prefix=EMBED-QUIET
// RUN: llvm-objcopy --dump-section .cir_opportunity=%t.sect %t.o
// RUN: FileCheck %s --check-prefix=EMBED-JSON --input-file=%t.sect

// EMBED-QUIET-NOT: remark:

// The section holds the JSON document: an applied record for the make_shared
// promotion and a categorized missed record for the function-devirt reject.
// EMBED-JSON: "version": 2
// EMBED-JSON-DAG: "pass": "cir-make-shared-stack-promo"
// EMBED-JSON-DAG: "kind": "applied"
// EMBED-JSON-DAG: "message": "promoted to stack allocation"
// EMBED-JSON-DAG: "pass": "cir-function-devirt"
// EMBED-JSON-DAG: "kind": "missed"
// EMBED-JSON-DAG: "category": "addressable"
// EMBED-JSON-DAG: "file": "{{.*}}emit-pass-remarks-modes.cpp"
// Every record names the mangled function it sits in -- the key that joins
// these records to the -fstd-lib-stats API census.
// EMBED-JSON-DAG: "func": "_Z16test_make_sharedv"
// EMBED-JSON-DAG: "func": "_Z14fd_addressablev"

// --- the driver forwards the bare flag and the =<mode> form to -cc1 ---------
// RUN: %clang -fclangir -fclangir-emit-pass-remarks=embed -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=DRIVER-EMBED
// DRIVER-EMBED: "-fclangir-emit-pass-remarks=embed"

// RUN: %clang -fclangir -fclangir-emit-pass-remarks -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=DRIVER-BARE
// DRIVER-BARE: "-fclangir-emit-pass-remarks"

// -fno-clangir-emit-pass-remarks (last) suppresses forwarding.
// RUN: %clang -fclangir -fclangir-emit-pass-remarks=embed \
// RUN:   -fno-clangir-emit-pass-remarks -### -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=DRIVER-OFF
// DRIVER-OFF-NOT: "-fclangir-emit-pass-remarks

#include <functional>
#include <memory>

// cir-make-shared-stack-promo firing site (APPLIED): a non-escaping make_shared
// whose managed object never leaves the frame is promoted to a stack alloca.
int test_make_shared() {
  auto p = std::make_shared<int>(42);
  return *p;
}

// cir-function-devirt reject site (MISSED, addressable): the std::function local
// is passed (copied) to another function -- an escaping / non-'this' use the
// pass does not model yet.
int consume(std::function<int(int)> g);
int fd_addressable() {
  std::function<int(int)> fn = [](int x) { return x + 1; };
  return consume(fn);
}
