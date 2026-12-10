// RUN: %clang %s -fclangir-dead-moved-from-dtor -### -c %s 2>&1 | FileCheck --check-prefix=ENABLE %s
// ENABLE: "-fclangir-dead-moved-from-dtor"
