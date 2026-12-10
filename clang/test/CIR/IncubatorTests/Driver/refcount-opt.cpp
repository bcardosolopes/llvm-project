// RUN: %clang %s -fclangir-refcount-opt -### -c %s 2>&1 | FileCheck --check-prefix=ENABLE %s
// ENABLE: "-fclangir-refcount-opt"
