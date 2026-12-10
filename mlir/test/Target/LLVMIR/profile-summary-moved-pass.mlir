// RUN: mlir-translate -mlir-to-llvmir -moved-pass-translation %s \
// RUN:   | FileCheck %s
// RUN: mlir-translate -mlir-to-llvmir %s | FileCheck %s --check-prefix=DEFAULT

// With -moved-pass-translation the detailed summary's cutoff and number of
// counts are i32, as ProfileSummary::getMD writes them; without it they are
// i64, as upstream's export writes them.

llvm.module_flags [#llvm.mlir.module_flag<error, "ProfileSummary",
                       #llvm.profile_summary<format = InstrProf, total_count = 263646, max_count = 86427,
                         max_internal_count = 86427, max_function_count = 4691,
                         num_counts = 3712, num_functions = 796,
                         is_partial_profile = 0,
                         partial_profile_ratio = 0.000000e+00 : f64,
                         detailed_summary =
                           <cut_off = 10000, min_count = 86427, num_counts = 1>,
                           <cut_off = 100000, min_count = 86427, num_counts = 1>
                  >>]

// CHECK: !{i32 10000, i64 86427, i32 1}
// CHECK: !{i32 100000, i64 86427, i32 1}
// DEFAULT: !{i64 10000, i64 86427, i64 1}
// DEFAULT: !{i64 100000, i64 86427, i64 1}
