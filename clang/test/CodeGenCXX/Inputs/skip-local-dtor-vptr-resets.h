struct Base {
  virtual ~Base();
  virtual void f();
};

namespace {
// Read from a PCH, this class could have subclasses that the translation unit
// never sees defined, so it keeps its stores.
struct InHeader : Base {
  ~InHeader() override;
};
} // namespace
