#include "lifegraph/project/expressions.hpp"
#include "lifegraph/analysis/constructors.hpp"

namespace lifegraph::project {
using namespace std;
using ctors::unwrap;
bool isMove(CXCursor x) {
  if (x.kind != CXCursor_CallExpr || clang_Cursor_getNumArguments(x) != 1)
    return false;
  auto f = clang_getCursorReferenced(x);
  return name(f) == "move" && systemDecl(f) &&
         qualified(f).starts_with("std::");
}

// Strip only a real shared_ptr copy/move constructor. A converting function
// might retain its argument and must remain visible as an unknown use.
CXCursor stripConstructor(CXCursor x) {
  x = unwrap(x);
  if (x.kind != CXCursor_CallExpr || clang_Cursor_getNumArguments(x) != 1)
    return x;
  auto ctor = clang_getCursorReferenced(x);
  if (ctor.kind == CXCursor_Constructor &&
      (clang_CXXConstructor_isCopyConstructor(ctor) ||
       clang_CXXConstructor_isMoveConstructor(ctor)) &&
      wrapperMode(clang_getCanonicalType(clang_getCursorType(x))) ==
          "shared_ptr")
    return unwrap(clang_Cursor_getArgument(x, 0));
  return x;
}

bool sharedFactory(CXCursor x) {
  auto f = clang_getCursorReferenced(x);
  return x.kind == CXCursor_CallExpr && name(f) == "make_shared" &&
         qualified(f).starts_with("std::") && systemDecl(f);
}
namespace memory_ir {
string mode(CXType type) {
  type = clang_getCanonicalType(type);
  if (type.kind == CXType_Void)
    return "void";
  if (clang_isVolatileQualifiedType(type))
    return "";
  if (type.kind == CXType_Pointer)
    return "raw";
  if (type.kind == CXType_Record) {
    auto w = wrapperMode(type);
    if (w == "shared_ptr")
      return "shared";
    if (w == "unique_ptr")
      return "unique";
  }
  if ((type.kind >= CXType_Bool && type.kind <= CXType_LongDouble) ||
      type.kind == CXType_Enum)
    return "scalar";
  return "";
}

} // namespace memory_ir

} // namespace lifegraph::project
