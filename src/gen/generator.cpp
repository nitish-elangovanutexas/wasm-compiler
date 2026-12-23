// Termination is by construction:
//  - every loop counts a counter the body cannot assign up to a small bound;
//  - a function calls only functions generated before it, except for the
//    "recursive" kind, which calls itself once with a depth that decreases;
//  - an estimated execution cost bounds the product of loops and calls.
#include "gen/generator.h"

#include <algorithm>
#include <random>
#include <vector>

namespace wc {
namespace {

struct Ty {
  enum Kind { Int, Float, Bool, Array, Struct } kind;
  int element = -1; // Array: type id.
  int length = 0;   // Array.
  std::vector<std::pair<std::string, int>> fields; // Struct.
  std::string name;
  int words = 1;
};

constexpr int kInt = 0, kFloat = 1, kBool = 2;
constexpr std::uint64_t kMaxCost = 4000;

struct Var {
  std::string name;
  int type;
  bool assignable;
};

struct Fn {
  std::string name;
  std::vector<int> params;
  int result; // -1 for void.
  std::uint64_t cost;
  bool recursive;
};

// One step from a value to a part of it: a field, or an array index.
struct Step {
  int field = -1; // -1: index into an array of `length`.
  int length = 0;
};

struct Place {
  int var;
  std::vector<Step> steps;
};

// C++ leaves the evaluation order of operands and arguments unspecified, so no
// expression here may draw from the random source twice.
class Generator {
public:
  explicit Generator(std::uint64_t seed) : rng_(seed) {}

  std::string run() {
    // How often a division or index is left unguarded, per thousand.
    hazard_ = chance(50) ? 90 : 0;
    types();
    int count = 2 + below(5);
    for (int i = 0; i < count; ++i)
      function("f" + std::to_string(i));
    main();
    return out_;
  }

private:
  // Distributions in <random> differ between standard libraries; this does not.
  int below(int n) { return static_cast<int>(rng_() % static_cast<unsigned>(n)); }
  bool chance(int percent) { return below(100) < percent; }
  template <typename T> const T &pick(const std::vector<T> &v) {
    return v[static_cast<std::size_t>(below(static_cast<int>(v.size())))];
  }

  // ---- Types ----

  const Ty &ty(int t) const { return types_[static_cast<std::size_t>(t)]; }

  int addType(Ty t) {
    types_.push_back(std::move(t));
    return static_cast<int>(types_.size()) - 1;
  }

  int arrayOf(int element, int length) {
    for (std::size_t i = 0; i < types_.size(); ++i)
      if (types_[i].kind == Ty::Array && types_[i].element == element &&
          types_[i].length == length)
        return static_cast<int>(i);
    Ty t{Ty::Array, element, length, {}, "", ty(element).words * length};
    t.name = "[" + ty(element).name + "; " + std::to_string(length) + "]";
    return addType(std::move(t));
  }

  void types() {
    addType({Ty::Int, -1, 0, {}, "int", 1});
    addType({Ty::Float, -1, 0, {}, "float", 1});
    addType({Ty::Bool, -1, 0, {}, "bool", 1});
    arrayOf(kInt, 1 + below(5));
    if (chance(50))
      arrayOf(kFloat, 1 + below(4));
    if (chance(40)) {
      int inner = arrayOf(kInt, 1 + below(3));
      arrayOf(inner, 1 + below(3));
    }
    int structs = below(3);
    for (int s = 0; s < structs; ++s) {
      Ty t{Ty::Struct, -1, 0, {}, "S" + std::to_string(s), 0};
      int fields = 1 + below(4);
      for (int f = 0; f < fields; ++f) {
        int type = chance(70) ? below(3) : below(static_cast<int>(types_.size()));
        if (ty(type).words > 16)
          type = kInt;
        t.fields.push_back({"m" + std::to_string(f), type});
        t.words += ty(type).words;
      }
      out_ += "struct " + t.name + " {";
      for (auto &[name, type] : t.fields)
        out_ += " " + name + ": " + ty(type).name + ",";
      out_ += " }\n";
      int id = addType(std::move(t));
      if (chance(30))
        arrayOf(id, 1 + below(3));
    }
  }

  int anyType() {
    return chance(65) ? below(3) : below(static_cast<int>(types_.size()));
  }

  // ---- Places ----

  void placesIn(int var, int type, int wanted, std::vector<Step> &steps,
                std::vector<Place> &found) const {
    if (type == wanted)
      found.push_back({var, steps});
    const Ty &t = ty(type);
    if (t.kind == Ty::Array) {
      steps.push_back({-1, t.length});
      placesIn(var, t.element, wanted, steps, found);
      steps.pop_back();
    } else if (t.kind == Ty::Struct) {
      for (std::size_t f = 0; f < t.fields.size(); ++f) {
        steps.push_back({static_cast<int>(f), 0});
        placesIn(var, t.fields[f].second, wanted, steps, found);
        steps.pop_back();
      }
    }
  }

  std::vector<Place> places(int wanted, bool forWriting) const {
    std::vector<Place> found;
    std::vector<Step> steps;
    for (std::size_t i = 0; i < scope_.size(); ++i)
      if (!forWriting || scope_[i].assignable)
        placesIn(static_cast<int>(i), scope_[i].type, wanted, steps, found);
    return found;
  }

  std::string render(const Place &p, int depth) {
    const Var v = scope_[static_cast<std::size_t>(p.var)];
    std::string text = v.name;
    int type = v.type;
    for (const Step &s : p.steps) {
      if (s.field < 0) {
        text += "[" + index(s.length, depth) + "]";
        type = ty(type).element;
      } else {
        const auto &field = ty(type).fields[static_cast<std::size_t>(s.field)];
        text += "." + field.first;
        type = field.second;
      }
    }
    return text;
  }

  std::string index(int length, int depth) {
    if (below(1000) < hazard_)
      return expression(kInt, depth - 1); // Probably out of bounds.
    if (chance(55) || depth <= 0)
      return std::to_string(below(length));
    std::string n = std::to_string(length);
    return "((" + expression(kInt, depth - 1) + ") % " + n + " + " + n +
           ") % " + n;
  }

  // ---- Expressions ----

  std::string intLiteral() {
    static const std::vector<std::string> edges = {
        "0", "1", "-1", "2", "9223372036854775807", "-9223372036854775808",
        "4294967296", "3037000500"};
    if (chance(12))
      return pick(edges);
    return std::to_string(below(41) - 10);
  }

  std::string floatLiteral() {
    static const std::vector<std::string> edges = {
        "0.0", "-0.0", "1.0", "(1.0 / 0.0)", "(0.0 / 0.0)", "1e300", "0.1",
        "1e-7", "1e21", "9223372036854775807.0"};
    if (chance(30))
      return pick(edges);
    std::string whole = std::to_string(below(200) - 50);
    std::string fraction = std::to_string(below(100));
    return whole + "." + fraction;
  }

  // A call to an earlier function returning `type`, if one is affordable.
  std::string call(int type, int depth) {
    std::vector<int> usable;
    for (std::size_t i = 0; i < functions_.size(); ++i)
      if (functions_[i].result == type &&
          spent_ + multiplier_ * functions_[i].cost <= kMaxCost)
        usable.push_back(static_cast<int>(i));
    if (usable.empty())
      return {};
    const Fn f = functions_[static_cast<std::size_t>(pick(usable))];
    spent_ += multiplier_ * f.cost;
    std::string text = f.name + "(";
    for (std::size_t i = 0; i < f.params.size(); ++i) {
      if (i)
        text += ", ";
      // The first parameter of a recursive function is its depth.
      text += f.recursive && i == 0 ? std::to_string(below(7))
                                    : expression(f.params[i], depth - 1);
    }
    return text + ")";
  }

  std::string expression(int type, int depth) {
    if (depth > 0 && chance(12)) {
      std::string c = call(type, depth);
      if (!c.empty())
        return c;
    }
    if (ty(type).kind == Ty::Array || ty(type).kind == Ty::Struct)
      return aggregate(type, depth);
    if (depth <= 0 || chance(35)) {
      std::vector<Place> found = places(type, false);
      if (!found.empty() && chance(75))
        return render(pick(found), depth);
      if (type == kInt)
        return intLiteral();
      if (type == kFloat)
        return floatLiteral();
      return chance(50) ? "true" : "false";
    }
    if (type == kInt)
      return intExpression(depth);
    if (type == kFloat)
      return floatExpression(depth);
    return boolExpression(depth);
  }

  // Two operands that are sometimes the same text, for CSE to find.
  std::pair<std::string, std::string> operands(int type, int depth) {
    std::string a = expression(type, depth - 1);
    std::string b = chance(15) ? a : expression(type, depth - 1);
    return {a, b};
  }

  std::string intExpression(int depth) {
    switch (below(10)) {
    case 0:
      return "(-" + expression(kInt, depth - 1) + ")";
    case 1:
      return "int(" + expression(kFloat, depth - 1) + ")";
    case 2: {
      // Constant subtree, for constant folding.
      std::string a = intLiteral();
      std::string b = intLiteral();
      std::string c = intLiteral();
      return "(" + a + " * " + b + " + " + c + ")";
    }
    case 3:
    case 4: {
      auto [a, b] = operands(kInt, depth);
      std::string op = chance(50) ? " / " : " % ";
      if (below(1000) < hazard_ && chance(30))
        return "(-9223372036854775808" + op + (chance(50) ? "-1" : b) + ")";
      if (below(1000) >= hazard_) {
        // Make the divisor nonzero, and not -1.
        b = chance(50) ? std::to_string(2 + below(9))
                       : "((" + b + ") % 5 + 7)";
      }
      return "(" + a + op + b + ")";
    }
    default: {
      auto [a, b] = operands(kInt, depth);
      static const std::vector<std::string> ops = {" + ", " - ", " * "};
      return "(" + a + pick(ops) + b + ")";
    }
    }
  }

  std::string floatExpression(int depth) {
    switch (below(7)) {
    case 0:
      return "(-" + expression(kFloat, depth - 1) + ")";
    case 1:
      return "float(" + expression(kInt, depth - 1) + ")";
    default: {
      auto [a, b] = operands(kFloat, depth);
      static const std::vector<std::string> ops = {" + ", " - ", " * ", " / "};
      return "(" + a + pick(ops) + b + ")";
    }
    }
  }

  std::string boolExpression(int depth) {
    static const std::vector<std::string> comparisons = {" == ", " != ", " < ",
                                                         " <= ", " > ", " >= "};
    switch (below(8)) {
    case 0:
      return "(!" + expression(kBool, depth - 1) + ")";
    case 1:
    case 2: {
      auto [a, b] = operands(kBool, depth);
      return "(" + a + (chance(50) ? " && " : " || ") + b + ")";
    }
    case 3: {
      auto [a, b] = operands(kFloat, depth);
      return "(" + a + pick(comparisons) + b + ")";
    }
    case 4: {
      auto [a, b] = operands(kBool, depth);
      return "(" + a + (chance(50) ? " == " : " != ") + b + ")";
    }
    default: {
      auto [a, b] = operands(kInt, depth);
      return "(" + a + pick(comparisons) + b + ")";
    }
    }
  }

  std::string aggregate(int type, int depth) {
    std::vector<Place> found = places(type, false);
    if (!found.empty() && (depth <= 0 || chance(60)))
      return render(pick(found), depth);
    const Ty t = ty(type);
    if (t.kind == Ty::Struct) {
      std::string text = t.name + " {";
      // Fields in a random order: evaluation follows the text.
      std::vector<std::size_t> order(t.fields.size());
      for (std::size_t i = 0; i < order.size(); ++i)
        order[i] = i;
      for (std::size_t i = order.size(); i > 1; --i)
        std::swap(order[i - 1],
                  order[static_cast<std::size_t>(below(static_cast<int>(i)))]);
      for (std::size_t i : order)
        text += " " + t.fields[i].first + ": " +
                expression(t.fields[i].second, depth - 1) + ",";
      return text + " }";
    }
    if (chance(30))
      return "[" + expression(t.element, depth - 1) + "; " +
             std::to_string(t.length) + "]";
    std::string text = "[";
    for (int i = 0; i < t.length; ++i)
      text += (i ? ", " : "") + expression(t.element, depth - 1);
    return text + "]";
  }

  // ---- Statements ----

  void line(const std::string &text) {
    out_ += std::string(static_cast<std::size_t>(indent_) * 4, ' ') + text + "\n";
  }

  std::string freshName(const char *prefix) {
    return prefix + std::to_string(names_++);
  }

  void declare(int type) {
    std::string name = freshName("v");
    if (chance(12)) {
      // Declared first, assigned on both branches.
      line("var " + name + ": " + ty(type).name + ";");
      line("if (" + expression(kBool, 2) + ") {");
      line("    " + name + " = " + expression(type, 2) + ";");
      line("} else {");
      line("    " + name + " = " + expression(type, 2) + ";");
      line("}");
    } else {
      std::string init = expression(type, 3);
      line("var " + name + (chance(50) ? ": " + ty(type).name : "") + " = " +
           init + ";");
    }
    scope_.push_back({name, type, true});
  }

  void assign() {
    int type = anyType();
    std::vector<Place> targets = places(type, true);
    if (targets.empty())
      return declare(type);
    std::string target = render(pick(targets), 2);
    line(target + " = " + expression(type, 3) + ";");
  }

  void print() { line("print(" + expression(below(3), 3) + ");"); }

  void statements(int count, int nesting) {
    for (int i = 0; i < count; ++i)
      statement(nesting);
  }

  void block(int nesting) {
    std::size_t mark = scope_.size();
    ++indent_;
    statements(1 + below(3), nesting + 1);
    --indent_;
    scope_.resize(mark);
  }

  void loop(int nesting) {
    int bound = 1 + below(6);
    std::string counter = freshName("i");
    line("var " + counter + " = 0;");
    scope_.push_back({counter, kInt, false});
    std::string condition = counter + " < " + std::to_string(bound);
    // Short-circuit conditions put several blocks in the loop header.
    if (chance(25))
      condition = "(" + condition + ") && " + expression(kBool, 2);
    line("while (" + condition + ") {");
    std::uint64_t outer = multiplier_;
    multiplier_ *= static_cast<std::uint64_t>(bound);
    spent_ += multiplier_ * 4;
    std::size_t mark = scope_.size();
    ++indent_;
    statements(1 + below(4), nesting + 1);
    line(counter + " = " + counter + " + 1;");
    --indent_;
    scope_.resize(mark);
    line("}");
    multiplier_ = outer;
  }

  // A loop or guard whose counter indexes an array: what bounds-check
  // elimination acts on. Programs with hazards are sometimes off by one.
  void walk() {
    std::vector<std::size_t> arrays;
    for (std::size_t i = 0; i < scope_.size(); ++i)
      if (ty(scope_[i].type).kind == Ty::Array &&
          ty(ty(scope_[i].type).element).words == 1 &&
          ty(ty(scope_[i].type).element).kind <= Ty::Bool)
        arrays.push_back(i);
    if (arrays.empty())
      return print();
    const Var array = scope_[pick(arrays)];
    const Ty t = ty(array.type);
    bool sloppy = below(1000) < hazard_ * 3;
    int shape = below(5);
    std::string n = std::to_string(t.length);
    std::string k = freshName("k");

    std::string limit = n;
    if (shape == 3) {
      // A limit known only at run time, but never above the length.
      limit = freshName("m");
      std::string value = expression(kInt, 2);
      std::string above = std::to_string(t.length + 1);
      line("var " + limit + " = ((" + value + ") % " + above + " + " + above +
           ") % " + above + ";");
      scope_.push_back({limit, kInt, false});
    }

    std::string condition, step = k + " + 1", start = "0";
    std::vector<std::string> indices = {k};
    switch (shape) {
    case 0:
    case 3:
      condition = k + (sloppy ? " <= " : " < ") + limit;
      indices.push_back(n + " - 1 - " + k);
      break;
    case 1: // Downwards.
      start = sloppy ? n : n + " - 1";
      condition = k + " >= 0";
      step = k + " - 1";
      break;
    case 2: // Neighbours.
      condition = k + " < " + n + (sloppy ? "" : " - 1");
      indices.push_back(k + " + 1");
      step = k + " + " + std::to_string(1 + below(2));
      break;
    default: // A guard instead of a loop.
      start = expression(kInt, 2);
      condition = k + " >= 0 && " + k + (sloppy ? " <= " : " < ") + n;
      break;
    }

    line("var " + k + " = " + start + ";");
    scope_.push_back({k, kInt, false});
    bool loop = shape != 4;
    line(std::string(loop ? "while" : "if") + " (" + condition + ") {");
    std::uint64_t outer = multiplier_;
    if (loop)
      multiplier_ *= static_cast<std::uint64_t>(t.length);
    spent_ += multiplier_ * 4;
    ++indent_;
    for (int i = 1 + below(3); i > 0; --i) {
      std::string element = array.name + "[" + pick(indices) + "]";
      if (array.assignable && chance(50)) {
        std::string value = expression(t.element, 2);
        line(element + " = " + value + ";");
      } else {
        line("print(" + element + ");");
      }
    }
    if (loop)
      line(k + " = " + step + ";");
    --indent_;
    line("}");
    multiplier_ = outer;
  }

  void statement(int nesting) {
    spent_ += multiplier_;
    int choice = below(22);
    if (choice >= 20 && multiplier_ < 40)
      return walk();
    if (choice < 4)
      return declare(anyType());
    if (choice < 9)
      return assign();
    if (choice < 13)
      return print();
    if (choice < 15 && nesting < 3) {
      line("if (" + expression(kBool, 3) + ") {");
      block(nesting);
      while (chance(20)) {
        line("} else if (" + expression(kBool, 2) + ") {");
        block(nesting);
      }
      if (chance(40)) {
        line("} else {");
        block(nesting);
      }
      line("}");
      return;
    }
    if (choice < 17 && nesting < 3 && multiplier_ < 40)
      return loop(nesting);
    if (choice == 17) {
      std::string c = call(-1, 3);
      if (!c.empty())
        return line(c + ";");
    }
    if (choice == 18 && nesting > 0 && result_ != kNoReturn) {
      // An early return, always under a condition so later code is reachable.
      std::string value = result_ < 0 ? "" : " " + expression(result_, 2);
      line("if (" + expression(kBool, 2) + ") {");
      line("    return" + value + ";");
      line("}");
      return;
    }
    if (choice == 19 && nesting < 3) {
      line("{");
      block(nesting);
      line("}");
      return;
    }
    print();
  }

  // ---- Functions ----

  void header(const std::string &name, const std::vector<int> &params,
              int result) {
    std::string text = "fn " + name + "(";
    for (std::size_t i = 0; i < params.size(); ++i) {
      std::string p = "p" + std::to_string(i);
      text += (i ? ", " : "") + p + ": " + ty(params[i]).name;
      scope_.push_back({p, params[i], true});
    }
    text += ")";
    if (result >= 0)
      text += " -> " + ty(result).name;
    line(text + " {");
    indent_ = 1;
  }

  void finish() {
    indent_ = 0;
    line("}");
  }

  void reset(int result) {
    scope_.clear();
    names_ = 0;
    spent_ = 1;
    multiplier_ = 1;
    result_ = result;
  }

  void function(const std::string &name) {
    if (chance(20))
      return recursiveFunction(name);
    // Small helpers are what gets inlined.
    bool small = chance(40);
    int result = chance(15) ? -1 : anyType();
    reset(result);
    std::vector<int> params;
    for (int i = below(4); i > 0; --i)
      params.push_back(anyType());
    header(name, params, result);
    statements(small ? below(2) : 2 + below(5), 0);
    if (result >= 0)
      line("return " + expression(result, small ? 2 : 3) + ";");
    finish();
    functions_.push_back({name, params, result, spent_, false});
  }

  // fn f(depth, x) { if (depth <= 0) {..} ... return ... f(depth - 1, ..) }
  void recursiveFunction(const std::string &name) {
    int result = below(3);
    reset(kNoReturn);
    // A small leaf called at the bottom of the recursion. It is inlined, and
    // near the depth limit that call, not the recursive one, must trap.
    std::string leaf;
    if (chance(50)) {
      leaf = name + "_leaf";
      line("fn " + leaf + "(x: int) -> int {");
      line("    return x * 3 + 1;");
      line("}");
    }
    std::vector<int> params = {kInt, anyType()};
    header(name, params, result);
    scope_[0].assignable = false;
    line("if (p0 <= 0) {");
    std::string base = expression(result, 2);
    if (!leaf.empty()) {
      std::string value = leaf + "(p0)";
      if (result == kInt)
        base = "(" + base + " + " + value + ")";
      else if (result == kFloat)
        base = "(" + base + " + float(" + value + "))";
      else
        base = "(" + value + " > 0 && " + base + ")";
    }
    line("    return " + base + ";");
    line("}");
    if (chance(30)) {
      // A large frame, so deep calls can exhaust the word limit.
      int big = 500 * (1 + below(4));
      std::string local = freshName("big");
      line("var " + local + " = [p0; " + std::to_string(big) + "];");
      line("print(" + local + "[p0 % " + std::to_string(big) + " * (p0 % 2)]);");
    }
    statements(below(3), 3);
    std::string argument = expression(params[1], 2);
    std::string self = name + "(p0 - 1, " + argument + ")";
    static const std::vector<std::string> ints = {" + ", " - ", " * "};
    std::string other = expression(result, 2);
    std::string op = result == kBool ? (chance(50) ? " && " : " || ")
                                     : pick(ints);
    line("return " + (chance(50) ? self + op + other : other + op + self) + ";");
    finish();
    // Callers pass a depth of at most 6.
    functions_.push_back({name, params, result, spent_ * 7, true});
  }

  void main() {
    reset(-1);
    line("fn main() {");
    indent_ = 1;
    for (int i = 2 + below(3); i > 0; --i)
      declare(anyType());
    statements(4 + below(8), 0);
    // Occasionally recurse very deep, to meet the recursion limits.
    if (chance(10))
      for (const Fn &f : functions_)
        if (f.recursive) {
          // main plus `depth + 1` frames: 4998 fits, but not a further call.
          int depth = chance(25)   ? 1500 + below(1000)
                      : chance(40) ? 4990 + below(20)
                                   : 4996 + below(4);
          line("print(" + f.name + "(" + std::to_string(depth) + ", " +
               expression(f.params[1], 1) + "));");
          break;
        }
    // Dump the state at the end, so wrong stores show up.
    std::vector<Place> scalars;
    for (int type : {kInt, kFloat, kBool})
      for (const Place &p : places(type, false))
        scalars.push_back(p);
    for (std::size_t i = 0; i < scalars.size() && i < 24; ++i) {
      std::string text = scope_[static_cast<std::size_t>(scalars[i].var)].name;
      int type = scope_[static_cast<std::size_t>(scalars[i].var)].type;
      for (const Step &s : scalars[i].steps) {
        if (s.field < 0) {
          text += "[" + std::to_string(below(s.length)) + "]";
          type = ty(type).element;
        } else {
          const auto &field = ty(type).fields[static_cast<std::size_t>(s.field)];
          text += "." + field.first;
          type = field.second;
        }
      }
      line("print(" + text + ");");
    }
    finish();
  }

  static constexpr int kNoReturn = -2;

  std::mt19937_64 rng_;
  std::string out_;
  std::vector<Ty> types_;
  std::vector<Fn> functions_;
  std::vector<Var> scope_;
  int hazard_ = 0;
  int indent_ = 0;
  int names_ = 0;
  int result_ = -1;
  std::uint64_t spent_ = 1;      // Estimated cost of the current function.
  std::uint64_t multiplier_ = 1; // Product of the enclosing loop bounds.
};

} // namespace

std::string generateProgram(std::uint64_t seed) { return Generator(seed).run(); }

} // namespace wc
