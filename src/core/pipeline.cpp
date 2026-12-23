#include "core/passes.h"

#include <algorithm>

#include "core/verifier.h"

namespace wc {

const char *name(Pass pass) {
  switch (pass) {
  case Pass::Inline: return "inline";
  case Pass::ConstFold: return "constfold";
  case Pass::Cse: return "cse";
  case Pass::Licm: return "licm";
  case Pass::Dce: return "dce";
  }
  return "?";
}

std::vector<Pass> allPasses() {
  return {Pass::Inline, Pass::ConstFold, Pass::Cse, Pass::Licm, Pass::Dce};
}

std::optional<std::vector<Pass>> parsePasses(std::string_view list) {
  if (list == "all")
    return allPasses();
  std::vector<Pass> result;
  if (list == "none")
    return result;
  while (!list.empty()) {
    std::string_view item = list.substr(0, list.find(','));
    list.remove_prefix(std::min(list.size(), item.size() + 1));
    bool found = false;
    for (Pass p : allPasses())
      if (item == name(p)) {
        result.push_back(p);
        found = true;
      }
    if (!found)
      return std::nullopt;
  }
  return result;
}

std::string optimize(ir::Module &m, const std::vector<Pass> &enabled) {
  // Inlining exposes constants and redundancy to the later passes; hoisting
  // can expose more of both; dead code is swept up last.
  static constexpr Pass order[] = {Pass::Inline, Pass::ConstFold, Pass::Cse,
                                   Pass::Licm,   Pass::ConstFold, Pass::Cse,
                                   Pass::Dce};
  for (Pass pass : order) {
    if (std::find(enabled.begin(), enabled.end(), pass) == enabled.end())
      continue;
    if (pass == Pass::Inline) {
      inlineCalls(m);
    } else {
      for (auto &f : m.functions) {
        switch (pass) {
        case Pass::ConstFold: foldConstants(*f); break;
        case Pass::Cse: eliminateCommonSubexpressions(*f); break;
        case Pass::Licm: hoistLoopInvariants(*f); break;
        case Pass::Dce: eliminateDeadCode(*f); break;
        case Pass::Inline: break;
        }
      }
    }
    std::string error = ir::verify(m);
    if (!error.empty())
      return std::string("after ") + name(pass) + ": " + error;
  }
  return {};
}

} // namespace wc
