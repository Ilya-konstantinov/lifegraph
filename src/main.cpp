#include "lifegraph/analysis/dependencies.hpp"
#include "lifegraph/analysis/extract.hpp"
#include "lifegraph/analysis/flow.hpp"
#include "lifegraph/project/index.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string_view>
#include <type_traits>

namespace {
using namespace lifegraph;
using namespace std;

template <class T, auto Release>
using ClangHandle = unique_ptr<remove_pointer_t<T>, decltype(Release)>;
using Index = ClangHandle<CXIndex, clang_disposeIndex>;
using Unit = ClangHandle<CXTranslationUnit, clang_disposeTranslationUnit>;
using Diagnostic = ClangHandle<CXDiagnostic, clang_disposeDiagnostic>;

bool reportDiagnostics(CXTranslationUnit tu) {
  bool errors = false;
  for (unsigned i = 0; i < clang_getNumDiagnostics(tu); ++i) {
    Diagnostic d(clang_getDiagnostic(tu, i), clang_disposeDiagnostic);
    errors |= clang_getDiagnosticSeverity(d.get()) >= CXDiagnostic_Error;
    cerr << str(clang_formatDiagnostic(d.get(),
                                       clang_defaultDiagnosticDisplayOptions()))
         << '\n';
  }
  return errors;
}

int dispatch(CXTranslationUnit primary, const ctors::Index &index,
             const char *target, const char *dot) {
  if (string_view(target) == "@project")
    return project::emit(primary, index);
  auto scope = clang_getTranslationUnitCursor(primary);
  vector<CXCursor> matches;
  roots(scope, target, matches);
  if (matches.size() != 1) {
    cerr << "Expected one definition of " << target << ", found "
         << matches.size() << "\n";
    return 2;
  }
  auto root = matches.front();
  auto fn = getenv("LIFEGRAPH_FLOW");
  if (!fn)
    return analyze(root, dot, index);
  if (auto candidate = getenv("LIFEGRAPH_PROVE"))
    return proof::extract(scope, root, fn, candidate);
  if (*dot) {
    cerr << "--dot cannot be used with --flow\n";
    return 2;
  }
  return flow::analyze(scope, root, index, fn);
}
} // namespace

int main(int argc, char **argv) {
  if (argc < 4) {
    cerr << "Use ./lifegraph SOURCE --root CLASS\n";
    return 2;
  }
  Index idx(clang_createIndex(0, 0), clang_disposeIndex);
  if (!idx) {
    cerr << "Clang: failed to create index\n";
    return 2;
  }
  ctors::Index index;
  Unit primary(nullptr, clang_disposeTranslationUnit);
  int pos = 4;
  do {
    const char *source = argv[1];
    string cwd;
    vector<const char *> args;
    if (primary) {
      if (argc - pos < 3) {
        cerr
            << "Expected a source and working directory after --lifegraph-tu\n";
        return 2;
      }
      ++pos;
      source = argv[pos++];
      cwd = string("-working-directory=") + argv[pos++];
      args.push_back(cwd.c_str());
    }
    while (pos < argc && string_view(argv[pos]) != "--lifegraph-tu")
      args.push_back(argv[pos++]);
    Unit tu(clang_parseTranslationUnit(idx.get(), source, args.data(),
                                       args.size(), nullptr, 0, 0),
            clang_disposeTranslationUnit);
    if (!tu) {
      cerr << "Clang: failed to parse " << source << "\n";
      return 2;
    }
    if (reportDiagnostics(tu.get()))
      return 2;
    ctors::collect(clang_getTranslationUnitCursor(tu.get()), index);
    // Secondary units contribute summaries only. Keep the primary AST for
    // dispatch.
    if (!primary)
      primary = std::move(tu);
  } while (pos < argc);
  return dispatch(primary.get(), index, argv[2], argv[3]);
}
