// RUN: %clang %s -fclangir-refcount-opt-xfunc-clone -### -c %s 2>&1 | FileCheck --check-prefix=ENABLE %s
// ENABLE: "-fclangir-refcount-opt-xfunc-clone"
