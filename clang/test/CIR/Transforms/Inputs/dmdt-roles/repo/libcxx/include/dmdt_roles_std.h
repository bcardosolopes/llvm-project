// A stand-in for a libc++ header, in the directory of the `__config` this
// compile reads.
// Uses HOLDER from the including test.
#include <__config>
namespace std {
inline namespace __1 {
template <class T> T &&move(T &t) noexcept { return static_cast<T &&>(t); }
struct exception {};
struct runtime_error : exception {
  HOLDER(runtime_error)
};
template <class A, class B> struct pair {
  A first;
  B second;
  HOLDER(pair)
};
template <class T> struct optional {
  HOLDER(optional)
};
template <class F> struct function;
template <class R> struct function<R()> {
  HOLDER(function)
};
pair<int, int> library_make_pair();
} // namespace __1
} // namespace std
