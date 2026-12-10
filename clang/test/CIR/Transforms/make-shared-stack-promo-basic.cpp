// RUN: %clang_cc1 -triple x86_64-unknown-linux-gnu -fclangir \
// RUN:   -fclangir-make-shared-stack-promo -emit-cir %s -o /dev/null
//
// Test that the MakeSharedStackPromo pass runs without crashing on code
// that does not contain make_shared calls. Phase 1 is detection-only.

void test_no_make_shared() {
  int x = 42;
  (void)x;
}
