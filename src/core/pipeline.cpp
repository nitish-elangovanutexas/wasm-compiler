#include "core/passes.h"

#include <algorithm>

#include "core/verifier.h"

namespace wc {

const char *name(Pass pass) {
  switch (pass) {
  case Pass::Inline: return "inline";
  case Pass::Promote: return "promote";
  case Pass::ConstFold: return "constfold";
  case Pass::Cse: return "cse";
  case Pass::Licm: return "licm";
  case Pass::Bce: return "bce";
  case Pass::Frames: return "frames";
  case Pass::Dce: return "dce";
  }
  return "?";
}

std::vector<Pass> allPasses() {
  return {Pass::Inline, Pass::Promote, Pass::ConstFold, Pass::Cse,
          Pass::Licm,   Pass::Bce,     Pass::Frames,    Pass::Dce};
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

std::string optimize(ir::Module &m, const std::vector<Pass> &enabled,
                     const std::function<void(Pass)> &after) {
  // Inlining turns parameter copies into local ones, which promotion can then
  // remove, and both expose constants and redundancy to the later passes.
  // Hoisting can expose more of both. Bounds checks go after everything that
  // moves code, since a proof holds only where it was made. Dead code is swept
  // up last.
  static constexpr Pass order[] = {
      Pass::Inline, Pass::Promote,   Pass::ConstFold, Pass::Cse, Pass::Licm,
      Pass::ConstFold, Pass::Cse,    Pass::Bce,       Pass::Frames,
      Pass::Dce};
  for (Pass pass : order) {
    if (std::find(enabled.begin(), enabled.end(), pass) == enabled.end())
      continue;
    if (pass == Pass::Inline) {
      inlineCalls(m);
    } else if (pass == Pass::Frames) {
      reduceFrameChecks(m);
    } else {
      for (auto &f : m.functions) {
        switch (pass) {
        case Pass::Promote: promoteSlots(m, *f); break;
        case Pass::ConstFold: foldConstants(*f); break;
        case Pass::Cse: eliminateCommonSubexpressions(*f); break;
        case Pass::Licm: hoistLoopInvariants(*f); break;
        case Pass::Bce: eliminateBoundsChecks(*f); break;
        case Pass::Dce: eliminateDeadCode(*f); break;
        case Pass::Inline:
        case Pass::Frames: break; // Work on the whole module.
        }
      }
    }
    std::string error = ir::verify(m);
    if (!error.empty())
      return std::string("after ") + name(pass) + ": " + error;
    if (after)
      after(pass);
  }
  return {};
}

} // namespace wc
