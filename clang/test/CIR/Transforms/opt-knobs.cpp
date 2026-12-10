// Tuning knobs for the CIR optimization passes: -fclangir-opt-knobs=<file.json>.
//
// Two failure modes this file exists to catch, both of which have really
// happened in this tree:
//
//  (1) The driver accepts the flag and never renders it into the -cc1 line.
//      Declaring an option CC1Option with MarshallingInfo generates the PARSER,
//      not the driver-side renderer, so the flag silently does nothing and the
//      only trace is an "argument unused during compilation" warning -- which
//      the LLVM test-suite's -w hides. That is how
//      -fno-clangir-call-conv-lowering did nothing through a 900-object survey,
//      and this flag had the identical bug before it was fixed.
//
//      NOTE the CHECK below anchors on the "-cc1" invocation. Grepping the
//      whole -### output is NOT sufficient: it also echoes the original driver
//      command line, so a naive check passes even when forwarding is broken.
//
//  (2) A mistyped pass or knob name is ignored. A knob that is silently dropped
//      gives you a sweep that measured nothing and reported a clean null, which
//      is worse than an error because it looks like a result.

// RUN: %clang -### -fclangir -fclangir-opt-knobs=%S/Inputs/opt-knobs-ok.json \
// RUN:     -c %s 2>&1 | FileCheck %s --check-prefix=FORWARD

// FORWARD: "-cc1"
// FORWARD-SAME: "-fclangir-opt-knobs={{.*}}opt-knobs-ok.json"

// A well-formed file compiles cleanly and warns about nothing.
// RUN: %clang -fclangir -fclangir-opt-knobs=%S/Inputs/opt-knobs-ok.json \
// RUN:     -c %s -o %t.o 2>&1 | FileCheck %s --check-prefix=OK --allow-empty
// OK-NOT: error
// OK-NOT: argument unused

// An unknown knob name is an error, and names the valid alternatives.
// RUN: not %clang -fclangir -fclangir-opt-knobs=%S/Inputs/opt-knobs-badknob.json \
// RUN:     -c %s -o %t.o 2>&1 | FileCheck %s --check-prefix=BADKNOB
// BADKNOB: invalid -fclangir-opt-knobs file: unknown knob 'MaxPointsToSize'
// BADKNOB-SAME: for pass 'cir-points-to-analysis'
// BADKNOB-SAME: known knobs:
// BADKNOB-SAME: MaxPointsToSetSize

// An unknown pass name is an error, and names the valid alternatives.
// RUN: not %clang -fclangir -fclangir-opt-knobs=%S/Inputs/opt-knobs-badpass.json \
// RUN:     -c %s -o %t.o 2>&1 | FileCheck %s --check-prefix=BADPASS
// BADPASS: invalid -fclangir-opt-knobs file: unknown pass 'cir-refcount-op'
// BADPASS-SAME: known passes:
// BADPASS-SAME: cir-points-to-analysis

// Out of range is an error rather than a clamp: a value silently changed to
// something the user did not write is a measurement whose label is wrong.
// RUN: not %clang -fclangir -fclangir-opt-knobs=%S/Inputs/opt-knobs-range.json \
// RUN:     -c %s -o %t.o 2>&1 | FileCheck %s --check-prefix=RANGE
// RANGE: invalid -fclangir-opt-knobs file: knob 'cir-points-to-analysis.MaxPointsToSetSize'
// RANGE-SAME: out of range

// A non-integer is rejected rather than truncated, for the same reason.
// RUN: not %clang -fclangir -fclangir-opt-knobs=%S/Inputs/opt-knobs-type.json \
// RUN:     -c %s -o %t.o 2>&1 | FileCheck %s --check-prefix=TYPE
// TYPE: invalid -fclangir-opt-knobs file: knob 'cir-points-to-analysis.MaxPointsToSetSize'
// TYPE-SAME: must be an integer

// A missing file is an error, not a shrug.
// RUN: not %clang -fclangir -fclangir-opt-knobs=%S/Inputs/does-not-exist.json \
// RUN:     -c %s -o %t.o 2>&1 | FileCheck %s --check-prefix=NOFILE
// NOFILE: invalid -fclangir-opt-knobs file: {{.*}}does-not-exist.json

void f(int *p) { *p = 1; }
