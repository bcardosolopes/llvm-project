// A system header in a program's own `c++/v1` directory: not the libc++
// this compile reads. Uses HOLDER from the including test.
struct SystemPairArg {};
namespace std {
inline namespace __1 {
template <class T> struct pair<T, SystemPairArg *> {
  HOLDER(pair)
};
} // namespace __1
} // namespace std
