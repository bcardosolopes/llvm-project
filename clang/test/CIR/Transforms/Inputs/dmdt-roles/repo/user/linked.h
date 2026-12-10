// Reached through a symlink inside libc++'s tree; its real path is the
// program's. Uses HOLDER from the including test.
struct LinkedArg {};
namespace std {
inline namespace __1 {
template <class T> struct pair<T, LinkedArg *> {
  HOLDER(pair)
};
} // namespace __1
} // namespace std
