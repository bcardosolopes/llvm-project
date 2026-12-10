// RUN: %clang -target aarch64-none-linux-android21 -std=c++20 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -I %S/Inputs -c %s -o %t.off.o
// RUN: %clang -target aarch64-none-linux-android21 -std=c++20 -fclangir \
// RUN:   -fclangir-fat-objects -O2 -I %S/Inputs -mllvm -cir-std-tags-fat \
// RUN:   -c %s -o %t.on.o
// RUN: llvm-objcopy --dump-section=.cir=%t.off.cir %t.off.o /dev/null
// RUN: llvm-objcopy --dump-section=.cir=%t.on.cir %t.on.o /dev/null
// RUN: cir-opt %t.off.cir | FileCheck %s --check-prefix=OFF
// RUN: cir-opt %t.on.cir | FileCheck %s
// RUN: llvm-objcopy --remove-section=.cir %t.off.o %t.off.code.o
// RUN: llvm-objcopy --remove-section=.cir %t.on.o %t.on.code.o
// RUN: cmp %t.off.code.o %t.on.code.o

// -mllvm -cir-std-tags-fat stamps a fat object's ClangIR with the std-library
// layer's identities (cir.std) and records (cir.std_records), for the whole-app
// stage, which has no AST: with the members only the stage uses (the compare
// overloads, the conversion to basic_string_view, the relational operators,
// basic_string_view, char_traits<char>::compare, the initializer_list
// constructors, and the associative constructors, insert and emplace). They are written after CXXABI lowering and
// LoweringPrepare, so they are on the functions the fat ClangIR holds,
// declarations included. Everything else in the object, the native code and
// the fat bitcode (.llvm.cir.bitcode) included, is the same with and without
// them. Off by default.

#include "std-stage.h"

std::string g_str("static");
std::vector<int> g_vec = {1, 2, 3};
std::map<int, int> g_map = {{1, 2}};
std::string g_strs[2];
struct Holder {
  int n;
  std::set<int> keys;
};
Holder g_holder;

// Defined elsewhere: only declared here.
int external(const std::string &s);

bool less_than(const std::string &a, const std::string &b) { return a < b; }
bool ge(const std::string &a, const std::string &b) { return a >= b; }
bool le_c(const std::string &a) { return a <= "x"; }
bool gt_c(const std::string &a) { return "x" > a; }
auto three_way(const std::string &a) { return a <=> "x"; }
int compare_all(const std::string &a, const std::string &b,
                std::string_view v) {
  return a.compare(b) + a.compare("x") + a.compare(v) + a.compare(0, 1, b) +
         a.compare(0, 1, "x") + external(a);
}
std::string_view view(const std::string &a) { return a; }
bool views(std::string_view a, std::string_view b) {
  return (a == b) + (a < b) + (a <= b) + (a > b) + (a >= b) +
         ((a <=> b).__v < 0) + a.size() + (a.data() != nullptr);
}
std::string make(const std::string &a) {
  std::string copy(a);
  std::string list = {'a', 'b'};
  std::string sized("abc", 2);
  return static_cast<std::string &&>(copy);
}
void fill(std::map<int, int> &m, std::set<int> &s,
          std::unordered_map<int, int> &u) {
  m.insert({3, 4});
  m.emplace(5, 6);
  m.try_emplace(7, 8);
  s.insert(9);
  u.emplace(1, 2);
}

// OFF-NOT: cir.std

// The records of every global, in arrays and members of records included.
// CHECK: cir.std_records = {
// CHECK-SAME: "std::__ndk2::basic_string<char, std::__ndk2::char_traits<char>, std::__ndk2::allocator<char>>" = {family = "basic_string"}
// CHECK-SAME: "std::__ndk2::map<int, int, std::__ndk2::less<int>, std::__ndk2::allocator<std::__ndk2::pair<const int, int>>>" = {family = "map"}
// CHECK-SAME: "std::__ndk2::set<int, std::__ndk2::less<int>, std::__ndk2::allocator<int>>" = {family = "set"}
// CHECK-SAME: "std::__ndk2::vector<int, std::__ndk2::allocator<int>>" = {family = "vector"}

// char_traits<char>::compare and the libc++ helper it calls.
// CHECK-DAG: @_ZNSt6__ndk211char_traitsIcE7compareEPKcS3_m({{.*}}cir.std = "char_traits.traits_compare"
// CHECK-DAG: @_ZNSt6__ndk218__constexpr_memcmpIccEEiPKT_PKT0_m({{.*}}cir.std = "char_traits.traits_memcmp"

// Every compare overload, the declared one included.
// CHECK-DAG: @_ZNKSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareERKS5_({{.*}}cir.std = "basic_string.compare_str"
// CHECK-DAG: @_ZNKSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEPKc({{.*}}cir.std = "basic_string.compare_cstr"
// CHECK-DAG: @_ZNKSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareINS_17basic_string_viewIcS2_EEEEiRKT_({{.*}}cir.std = "basic_string.compare_view"
// CHECK-DAG: @_ZNKSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEmmRKS5_({{.*}}cir.std = "basic_string.compare_sub"
// CHECK-DAG: cir.func private @_ZNKSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEE7compareEmmPKc({{.*}}cir.std = "basic_string.compare_sub"
// CHECK-DAG: @_ZNKSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEcvNS_17basic_string_viewIcS2_EEEv({{.*}}cir.std = "basic_string.to_view"

// The relational operators.
// CHECK-DAG: @_ZNSt6__ndk2ltIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EESB_({{.*}}cir.std = "basic_string.less_str_str"
// CHECK-DAG: @_ZNSt6__ndk2geIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EESB_({{.*}}cir.std = "basic_string.greater_eq_str_str"
// CHECK-DAG: @_ZNSt6__ndk2leIcNS_11char_traitsIcEENS_9allocatorIcEEEEbRKNS_12basic_stringIT_T0_T1_EEPKS6_({{.*}}cir.std = "basic_string.less_eq_str_cstr"
// CHECK-DAG: @_ZNSt6__ndk2gtIcNS_11char_traitsIcEENS_9allocatorIcEEEEbPKT_RKNS_12basic_stringIS5_T0_T1_EE({{.*}}cir.std = "basic_string.greater_cstr_str"
// CHECK-DAG: @_ZNSt6__ndk2ssIcNS_11char_traitsIcEENS_9allocatorIcEEEESt15strong_orderingRKNS_12basic_stringIT_T0_T1_EEPKS7_({{.*}}cir.std = "basic_string.three_way_str_cstr"
// CHECK-DAG: @_ZNSt6__ndk2eqIcNS_11char_traitsIcEEEEbNS_17basic_string_viewIT_T0_EES6_({{.*}}cir.std = "string_view.equal_view_view"
// CHECK-DAG: @_ZNSt6__ndk2ltIcNS_11char_traitsIcEEEEbNS_17basic_string_viewIT_T0_EES6_({{.*}}cir.std = "string_view.less_view_view"
// CHECK-DAG: @_ZNSt6__ndk2leIcNS_11char_traitsIcEEEEbNS_17basic_string_viewIT_T0_EES6_({{.*}}cir.std = "string_view.less_eq_view_view"
// CHECK-DAG: @_ZNSt6__ndk2gtIcNS_11char_traitsIcEEEEbNS_17basic_string_viewIT_T0_EES6_({{.*}}cir.std = "string_view.greater_view_view"
// CHECK-DAG: @_ZNSt6__ndk2geIcNS_11char_traitsIcEEEEbNS_17basic_string_viewIT_T0_EES6_({{.*}}cir.std = "string_view.greater_eq_view_view"
// CHECK-DAG: @_ZNSt6__ndk2ssIcNS_11char_traitsIcEEEESt15strong_orderingNS_17basic_string_viewIT_T0_EES7_({{.*}}cir.std = "string_view.three_way_view_view"

// basic_string_view's members.
// CHECK-DAG: @_ZNKSt6__ndk217basic_string_viewIcNS_11char_traitsIcEEE4sizeEv({{.*}}cir.std = "string_view.size"
// CHECK-DAG: @_ZNKSt6__ndk217basic_string_viewIcNS_11char_traitsIcEEE4dataEv({{.*}}cir.std = "string_view.data"
// CHECK-DAG: @_ZNKSt6__ndk217basic_string_viewIcNS_11char_traitsIcEEE7compareES3_({{.*}}cir.std = "string_view.compare_view"
// CHECK-DAG: @_ZNKSt6__ndk217basic_string_viewIcNS_11char_traitsIcEEE7compareEmmS3_({{.*}}cir.std = "string_view.compare_sub"

// The constructing members.
// CHECK-DAG: @_ZNSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC2ERKS5_({{.*}}cir.std = "basic_string.ctor_copy"
// CHECK-DAG: @_ZNSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC2EOS5_({{.*}}cir.std = "basic_string.ctor_move"
// CHECK-DAG: @_ZNSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC2ESt16initializer_listIcE({{.*}}cir.std = "basic_string.ctor_init_list"
// CHECK-DAG: @_ZNSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC2EPKc({{.*}}cir.std = "basic_string.ctor_cstr"
// CHECK-DAG: @_ZNSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEC2EPKcm({{.*}}cir.std = "basic_string.ctor_cstr_len"
// CHECK-DAG: @_ZNSt6__ndk26vectorIiNS_9allocatorIiEEEC2ESt16initializer_listIiE({{.*}}cir.std = "vector.ctor_init_list"
// CHECK-DAG: @_ZNSt6__ndk23mapIiiNS_4lessIiEENS_9allocatorINS_4pairIKiiEEEEEC2ESt16initializer_listIS6_E({{.*}}cir.std = "map.ctor_init_list"
// CHECK-DAG: @_ZNSt6__ndk23setIiNS_4lessIiEENS_9allocatorIiEEEC2Ev({{.*}}cir.std = "set.ctor_default"

// The associative insert and emplace members.
// CHECK-DAG: @_ZNSt6__ndk23mapIiiNS_4lessIiEENS_9allocatorINS_4pairIKiiEEEEE6insertERKS6_({{.*}}cir.std = "map.insert"
// CHECK-DAG: @_ZNSt6__ndk23mapIiiNS_4lessIiEENS_9allocatorINS_4pairIKiiEEEEE7emplaceIJiiEEEvDpOT_({{.*}}cir.std = "map.emplace"
// CHECK-DAG: @_ZNSt6__ndk23mapIiiNS_4lessIiEENS_9allocatorINS_4pairIKiiEEEEE11try_emplaceIJiEEEvRS5_DpOT_({{.*}}cir.std = "map.try_emplace"
// CHECK-DAG: @_ZNSt6__ndk23setIiNS_4lessIiEENS_9allocatorIiEEE6insertERKi({{.*}}cir.std = "set.insert"
// CHECK-DAG: @_ZNSt6__ndk213unordered_mapIiiNS_4hashIiEENS_8equal_toIiEENS_9allocatorINS_4pairIKiiEEEEE7emplaceIJiiEEEvDpOT_({{.*}}cir.std = "unordered_map.emplace"

// A function defined elsewhere is not a library function.
// CHECK-DAG: cir.func private @_Z8externalRKNSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE(
// CHECK-NOT: @_Z8externalRKNSt6__ndk212basic_stringIcNS_11char_traitsIcEENS_9allocatorIcEEEE({{.*}}cir.std
// No callee summaries are written.
// CHECK-NOT: cir.std_readonly_nocapture
// CHECK-NOT: cir.std_write_free
