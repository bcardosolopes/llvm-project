// RUN: %clang -### --target=aarch64-linux-android -fmark-polymorphic-typeid \
// RUN:   -c %s 2>&1 | FileCheck %s
// RUN: %clang -### --target=aarch64-linux-android -fmark-polymorphic-typeid \
// RUN:   -fno-mark-polymorphic-typeid -c %s 2>&1 | FileCheck %s --check-prefix=NO
// RUN: %clang -### --target=aarch64-linux-android -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=NO

// CHECK: "-cc1"{{.*}} "-fmark-polymorphic-typeid"
// NO-NOT: "-fmark-polymorphic-typeid"
