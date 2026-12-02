// RUN: %clang -### --target=x86_64-unknown-linux-gnu -fclangir -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ON --implicit-check-not=warning:
// RUN: %clang -### --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-mem2reg -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ON --implicit-check-not=warning:
// RUN: %clang -### --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fno-clangir-mem2reg -fclangir-mem2reg -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=ON --implicit-check-not=warning:
// RUN: %clang -### --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fno-clangir-mem2reg -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF --implicit-check-not=warning:
// RUN: %clang -### --target=x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-mem2reg -fno-clangir-mem2reg -c %s 2>&1 \
// RUN:   | FileCheck %s --check-prefix=OFF --implicit-check-not=warning:

// ON: "-cc1"
// ON-NOT: "-f{{(no-)?}}clangir-mem2reg"

// OFF: "-cc1"{{.*}} "-fno-clangir-mem2reg"
