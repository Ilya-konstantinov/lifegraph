#pragma once
#include "lifegraph/frontend/fields.hpp"
#include <map>
#include <utility>

namespace lifegraph {
using Bindings = std::map<std::pair<std::string, std::string>,
                          std::map<std::string, std::string>>;
Bindings bindings(CXCursor root);
// Cursors are local to a translation unit. Store only strings and parameter
// indices in the index.
namespace ctors {
enum class Form { address, reference, shared };
struct Transfer {
  int slot;
  Form form;
  bool operator==(const Transfer &) const = default;
};
struct Summary {
  std::map<std::string, Transfer> fields;
  std::string location;
  bool conflict = false;
};
struct Index {
  std::map<std::string, Summary> summaries;
  // Direct writes to receiver.field, indexed by declarations, not by spelling.
  std::map<std::pair<std::string, std::string>, std::set<std::string>> writes;
  std::map<std::string, std::set<std::string>> localWrites;
};

struct Result {
  Bindings known;
  std::set<std::pair<std::string, std::string>> unresolved;
};
CXCursor unwrap(CXCursor x);
CXCursor sharedCopy(CXCursor x);
Summary summarize(CXCursor ctor);
void collect(CXCursor scope, Index &index);
std::string actual(CXCursor x, Form form, CXCursor root);
Result instantiate(CXCursor root, const Index &index);
template <class Visit> void initializers(CXCursor ctor, Visit emit) {
  CXCursor member = clang_getNullCursor();
  for (auto c : children(ctor)) {
    if (c.kind == CXCursor_CompoundStmt)
      break;
    if (c.kind == CXCursor_MemberRef)
      member = clang_getCursorReferenced(c);
    else if (member.kind == CXCursor_FieldDecl && clang_isExpression(c.kind)) {
      emit(member, unwrap(c));
      member = clang_getNullCursor();
    }
  }
}

} // namespace ctors

} // namespace lifegraph
