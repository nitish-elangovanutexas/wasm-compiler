#include "core/checker.h"

#include <optional>
#include <unordered_map>

#include "core/limits.h"

namespace wc {
namespace {

class Checker {
public:
  Checker(Program &program, Diagnostics &diags)
      : program_(program), types_(*program.types), diags_(diags) {}

  void run() {
    declareStructs();
    for (std::size_t i = 0; i < program_.structs.size(); ++i)
      layoutStruct(static_cast<std::uint32_t>(i), 1);
    declareFunctions();
    checkMain();
    for (FunctionDecl &f : program_.functions)
      checkFunction(f);
  }

private:
  void error(Span span, const char *code, std::string message) {
    diags_.error(span, code, std::move(message));
  }

  // ---- Types ----

  void declareStructs() {
    // Duplicates still get a slot, so struct indices match declaration indices.
    for (std::size_t i = 0; i < program_.structs.size(); ++i) {
      StructDecl &s = program_.structs[i];
      auto index = types_.declareStruct(s.name);
      if (!structNames_.emplace(s.name, index).second)
        error(s.nameSpan, "E0304", "struct '" + s.name + "' is already defined");
    }
    layoutState_.assign(program_.structs.size(), Layout::Pending);
  }

  // Resolves field types and computes the size, depth first through the structs
  // it contains.
  void layoutStruct(std::uint32_t index, std::uint32_t recursion) {
    if (layoutState_[index] != Layout::Pending)
      return;
    layoutState_[index] = Layout::Active;
    StructDecl &decl = program_.structs[index];
    std::uint64_t words = 0;
    std::uint32_t depth = 1;
    for (FieldDecl &field : decl.fields) {
      const Type *type = resolve(*field.type, recursion);
      for (const StructField &other : types_.structAt(index).fields)
        if (other.name == field.name)
          error(field.span, "E0304",
                "field '" + field.name + "' is already defined");
      types_.structAt(index).fields.push_back({field.name, type});
      words += type->words;
      depth = std::max(depth, type->depth + 1);
      if (words > kMaxTypeWords) {
        error(decl.nameSpan, "E0410",
              "struct '" + decl.name + "' is larger than " +
                  std::to_string(kMaxTypeWords) + " words");
        words = 1;
        break;
      }
    }
    if (depth > kMaxNesting) {
      error(decl.nameSpan, "E0410",
            "struct '" + decl.name + "' is nested too deeply");
      depth = 1;
    }
    Type &type = *types_.structAt(index).type;
    type.words = words;
    type.depth = depth;
    layoutState_[index] = Layout::Done;
  }

  // `recursion` is non-zero while laying out structs.
  const Type *resolve(const TypeExpr &t, std::uint32_t recursion = 0) {
    switch (t.kind) {
    case TypeExpr::Kind::Int:
      return types_.intType();
    case TypeExpr::Kind::Float:
      return types_.floatType();
    case TypeExpr::Kind::Bool:
      return types_.boolType();
    case TypeExpr::Kind::Named: {
      auto it = structNames_.find(t.name);
      if (it == structNames_.end()) {
        error(t.span, "E0303", "unknown type '" + t.name + "'");
        return types_.errorType();
      }
      if (recursion != 0) {
        if (layoutState_[it->second] == Layout::Active) {
          error(t.span, "E0409",
                "struct '" + t.name + "' contains itself, so it has no size");
          return types_.errorType();
        }
        if (recursion >= kMaxNesting) {
          error(t.span, "E0410", "structs are nested too deeply");
          return types_.errorType();
        }
        layoutStruct(it->second, recursion + 1);
      }
      return types_.structAt(it->second).type;
    }
    case TypeExpr::Kind::Array: {
      const Type *element = resolve(*t.element, recursion);
      if (element->kind == TypeKind::Error)
        return element;
      return arrayOf(element, t.length, t.span);
    }
    }
    return types_.errorType();
  }

  const Type *arrayOf(const Type *element, std::uint64_t length, Span span) {
    if (length > kMaxArrayLength || element->words * length > kMaxTypeWords ||
        element->depth >= kMaxNesting) {
      error(span, "E0410", "array type exceeds the implementation limits");
      return types_.errorType();
    }
    return types_.array(element, static_cast<std::uint32_t>(length));
  }

  // ---- Declarations ----

  void declareFunctions() {
    for (std::size_t i = 0; i < program_.functions.size(); ++i) {
      FunctionDecl &f = program_.functions[i];
      if (f.name == "print")
        error(f.nameSpan, "E0306", "'print' is built in");
      else if (!functionNames_.emplace(f.name, static_cast<int>(i)).second)
        error(f.nameSpan, "E0304",
              "function '" + f.name + "' is already defined");
      f.result = f.returnType ? resolve(*f.returnType) : types_.voidType();
      for (ParamDecl &p : f.params)
        f.vars.push_back({p.name, resolve(*p.type), p.span});
    }
  }

  void checkMain() {
    auto it = functionNames_.find("main");
    if (it == functionNames_.end()) {
      error({0, 0}, "E0307", "program needs 'fn main()'");
      return;
    }
    program_.mainIndex = it->second;
    const FunctionDecl &main =
        program_.functions[static_cast<std::size_t>(it->second)];
    if (!main.params.empty() || main.returnType)
      error(main.nameSpan, "E0307",
            "'main' takes no parameters and returns nothing");
  }

  // ---- Functions and statements ----

  // Definite initialisation: one bit per variable.
  using State = std::vector<bool>;

  void checkFunction(FunctionDecl &f) {
    function_ = &f;
    scopes_.assign(1, {});
    init_.assign(f.vars.size(), true);
    frameWords_ = 0;
    for (std::size_t i = 0; i < f.vars.size(); ++i) {
      if (!scopes_.back().emplace(f.vars[i].name, static_cast<int>(i)).second)
        error(f.vars[i].span, "E0304",
              "parameter '" + f.vars[i].name + "' is already defined");
      addFrame(f.vars[i].type);
    }

    // Parameters live in the outermost block of the body.
    bool fallsThrough = statements(*f.body);

    if (fallsThrough && f.result->kind != TypeKind::Void)
      error({f.body->span.end - 1, f.body->span.end}, "E0502",
            "function '" + f.name + "' can reach the end without returning");
    f.frameWords = frameWords_;
    if (frameWords_ > kMaxFrameWords)
      error(f.nameSpan, "E0410",
            "frame of '" + f.name + "' is larger than " +
                std::to_string(kMaxFrameWords) + " words");
  }

  void addFrame(const Type *type) { frameWords_ += type->words; }

  bool block(BlockStmt &b) {
    scopes_.emplace_back();
    bool fallsThrough = statements(b);
    scopes_.pop_back();
    return fallsThrough;
  }

  // Returns whether control can reach the end of the list.
  bool statements(BlockStmt &b) {
    bool fallsThrough = true;
    bool reported = false;
    for (StmtPtr &s : b.statements) {
      if (!fallsThrough && !reported) {
        error(s->span, "E0503", "unreachable statement");
        reported = true;
        // Avoid follow-on initialisation errors in dead code.
        init_.assign(init_.size(), true);
      }
      bool falls = statement(*s);
      fallsThrough = fallsThrough && falls;
    }
    return fallsThrough;
  }

  bool statement(Stmt &s) {
    switch (s.kind) {
    case StmtKind::Block:
      return block(static_cast<BlockStmt &>(s));
    case StmtKind::VarDecl:
      varDecl(static_cast<VarDeclStmt &>(s));
      return true;
    case StmtKind::Assign:
      assign(static_cast<AssignStmt &>(s));
      return true;
    case StmtKind::Call:
      expression(*static_cast<CallStmt &>(s).call);
      return true;
    case StmtKind::If:
      return ifStatement(static_cast<IfStmt &>(s));
    case StmtKind::While: {
      auto &w = static_cast<WhileStmt &>(s);
      require(*w.condition, types_.boolType());
      State before = init_;
      block(*w.body);
      // The body may run zero times.
      init_ = std::move(before);
      return !w.isInfinite();
    }
    case StmtKind::Return: {
      auto &r = static_cast<ReturnStmt &>(s);
      const Type *result = function_->result;
      if (r.value && result->kind == TypeKind::Void) {
        value(*r.value);
        error(r.value->span, "E0401",
              "function '" + function_->name + "' returns nothing");
      } else if (r.value) {
        require(*r.value, result);
      } else if (result->kind != TypeKind::Void &&
                 result->kind != TypeKind::Error) {
        error(r.span, "E0401", "expected a value of type " + result->name);
      }
      return false;
    }
    }
    return true;
  }

  bool ifStatement(IfStmt &s) {
    for (IfArm &arm : s.arms)
      require(*arm.condition, types_.boolType());

    const State before = init_;
    // The meet over every branch that falls through.
    std::optional<State> after;
    auto merge = [&](bool fallsThrough) {
      if (!fallsThrough)
        return;
      init_.resize(before.size()); // Drop variables local to the branch.
      if (!after) {
        after = init_;
        return;
      }
      for (std::size_t i = 0; i < before.size(); ++i)
        (*after)[i] = (*after)[i] && init_[i];
    };
    auto branch = [&](BlockStmt &body) {
      // Variables declared in earlier branches keep their slots in init_.
      std::size_t declared = function_->vars.size();
      init_ = before;
      init_.resize(declared, false);
      merge(block(body));
    };

    for (IfArm &arm : s.arms)
      branch(*arm.body);
    if (s.elseBody) {
      branch(*s.elseBody);
    } else {
      init_ = before;
      merge(true);
    }

    bool fallsThrough = after.has_value();
    init_ = after ? *after : before;
    init_.resize(function_->vars.size(), false);
    return fallsThrough;
  }

  void varDecl(VarDeclStmt &s) {
    const Type *declared = s.typeExpr ? resolve(*s.typeExpr) : nullptr;
    // The initialiser is checked before the name is in scope.
    if (s.init) {
      if (declared)
        require(*s.init, declared);
      else
        declared = value(*s.init);
    } else if (!declared) {
      error(s.nameSpan, "E0408",
            "'" + s.name + "' needs a type or an initialiser");
      declared = types_.errorType();
    }

    int index = static_cast<int>(function_->vars.size());
    if (!scopes_.back().emplace(s.name, index).second) {
      error(s.nameSpan, "E0304",
            "'" + s.name + "' is already defined in this block");
      scopes_.back()[s.name] = index;
    }
    s.var = index;
    function_->vars.push_back({s.name, declared, s.nameSpan});
    init_.resize(function_->vars.size(), false);
    init_[static_cast<std::size_t>(index)] = s.init != nullptr;
    addFrame(declared);
  }

  void assign(AssignStmt &s) {
    // Plain "x = e" initialises x; "x[i] = e" and "x.f = e" read x first.
    VarExpr *whole = s.target->kind == ExprKind::Var
                         ? static_cast<VarExpr *>(s.target.get())
                         : nullptr;
    const Type *target = whole ? lookup(*whole) : value(*s.target);
    if (whole)
      whole->type = target;
    require(*s.value, target);
    if (whole && whole->var >= 0)
      init_[static_cast<std::size_t>(whole->var)] = true;
  }

  // ---- Expressions ----

  // Resolves a name without the initialisation check.
  const Type *lookup(VarExpr &v) {
    for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
      auto it = scope->find(v.name);
      if (it != scope->end()) {
        v.var = it->second;
        return function_->vars[static_cast<std::size_t>(v.var)].type;
      }
    }
    error(v.span, "E0301", "unknown variable '" + v.name + "'");
    return types_.errorType();
  }

  // An expression that must produce a value.
  const Type *value(Expr &e) {
    const Type *t = expression(e);
    if (t->kind == TypeKind::Void) {
      error(e.span, "E0407", "this call has no value");
      return types_.errorType();
    }
    return t;
  }

  void require(Expr &e, const Type *expected) {
    const Type *actual = value(e);
    if (actual != expected && actual->kind != TypeKind::Error &&
        expected->kind != TypeKind::Error)
      error(e.span, "E0401",
            "expected " + expected->name + ", found " + actual->name);
  }

  const Type *expression(Expr &e) {
    e.type = infer(e);
    return e.type;
  }

  const Type *infer(Expr &e) {
    switch (e.kind) {
    case ExprKind::IntLit:
      return types_.intType();
    case ExprKind::FloatLit:
      return types_.floatType();
    case ExprKind::BoolLit:
      return types_.boolType();
    case ExprKind::Var: {
      auto &v = static_cast<VarExpr &>(e);
      const Type *t = lookup(v);
      if (v.var >= 0 && !init_[static_cast<std::size_t>(v.var)])
        error(v.span, "E0501",
              "'" + v.name + "' may be used before it is assigned");
      return t;
    }
    case ExprKind::Unary:
      return unary(static_cast<UnaryExpr &>(e));
    case ExprKind::Binary:
      return binary(static_cast<BinaryExpr &>(e));
    case ExprKind::Call:
      return call(static_cast<CallExpr &>(e));
    case ExprKind::Convert: {
      auto &c = static_cast<ConvertExpr &>(e);
      const Type *from = c.toFloat ? types_.intType() : types_.floatType();
      const Type *to = c.toFloat ? types_.floatType() : types_.intType();
      const Type *actual = value(*c.operand);
      if (actual != from && actual->kind != TypeKind::Error)
        error(c.operand->span, "E0411",
              to->name + "() converts from " + from->name + ", found " +
                  actual->name);
      return to;
    }
    case ExprKind::Index: {
      auto &i = static_cast<IndexExpr &>(e);
      const Type *base = value(*i.base);
      require(*i.index, types_.intType());
      if (base->kind == TypeKind::Array)
        return base->element;
      if (base->kind != TypeKind::Error)
        error(i.base->span, "E0404", "cannot index a value of type " + base->name);
      return types_.errorType();
    }
    case ExprKind::Field: {
      auto &f = static_cast<FieldExpr &>(e);
      const Type *base = value(*f.base);
      if (base->kind == TypeKind::Struct) {
        const StructInfo &s = types_.structAt(base->structIndex);
        f.fieldIndex = s.fieldIndex(f.field);
        if (f.fieldIndex >= 0)
          return s.fields[static_cast<std::size_t>(f.fieldIndex)].type;
        error(f.fieldSpan, "E0305",
              "struct '" + s.name + "' has no field '" + f.field + "'");
      } else if (base->kind != TypeKind::Error) {
        error(f.fieldSpan, "E0405", "type " + base->name + " has no fields");
      }
      return types_.errorType();
    }
    case ExprKind::ArrayLit: {
      auto &a = static_cast<ArrayLitExpr &>(e);
      const Type *element = value(*a.elements.front());
      for (std::size_t i = 1; i < a.elements.size(); ++i)
        require(*a.elements[i], element);
      if (element->kind == TypeKind::Error)
        return element;
      const Type *t = arrayOf(element, a.elements.size(), a.span);
      addFrame(t);
      return t;
    }
    case ExprKind::ArrayRepeat: {
      auto &r = static_cast<ArrayRepeatExpr &>(e);
      const Type *element = value(*r.value);
      if (element->kind == TypeKind::Error)
        return element;
      const Type *t = arrayOf(element, r.count, r.span);
      addFrame(t);
      return t;
    }
    case ExprKind::StructLit:
      return structLiteral(static_cast<StructLitExpr &>(e));
    }
    return types_.errorType();
  }

  const Type *unary(UnaryExpr &u) {
    const Type *t = value(*u.operand);
    if (t->kind == TypeKind::Error)
      return t;
    bool ok = u.op == UnaryOp::Not
                  ? t->kind == TypeKind::Bool
                  : t->kind == TypeKind::Int || t->kind == TypeKind::Float;
    if (ok)
      return t;
    error(u.span, "E0402",
          std::string("operator '") + spelling(u.op) + "' is not defined for " +
              t->name);
    return types_.errorType();
  }

  const Type *binary(BinaryExpr &b) {
    if (b.op == BinaryOp::And || b.op == BinaryOp::Or) {
      require(*b.lhs, types_.boolType());
      require(*b.rhs, types_.boolType());
      return types_.boolType();
    }
    const Type *lhs = value(*b.lhs);
    const Type *rhs = value(*b.rhs);
    bool comparison = b.op >= BinaryOp::Eq && b.op <= BinaryOp::Ge;
    const Type *result = comparison ? types_.boolType() : lhs;
    if (lhs->kind == TypeKind::Error || rhs->kind == TypeKind::Error)
      return comparison ? result : types_.errorType();

    Span at{b.opOffset, b.opOffset + static_cast<std::uint32_t>(
                                         std::string_view(spelling(b.op)).size())};
    if (lhs != rhs) {
      error(at, "E0401",
            std::string("operands of '") + spelling(b.op) +
                "' have different types, " + lhs->name + " and " + rhs->name);
      return comparison ? result : types_.errorType();
    }
    bool numeric = lhs->kind == TypeKind::Int || lhs->kind == TypeKind::Float;
    bool ok = numeric;
    if (b.op == BinaryOp::Eq || b.op == BinaryOp::Ne)
      ok = lhs->isScalar();
    else if (b.op == BinaryOp::Rem)
      ok = lhs->kind == TypeKind::Int;
    if (!ok) {
      error(at, "E0402",
            std::string("operator '") + spelling(b.op) +
                "' is not defined for " + lhs->name);
      return comparison ? result : types_.errorType();
    }
    return result;
  }

  const Type *call(CallExpr &c) {
    if (c.callee == "print") {
      c.function = kPrintFunction;
      std::vector<const Type *> args;
      for (ExprPtr &a : c.args)
        args.push_back(value(*a));
      if (args.size() != 1)
        error(c.span, "E0403", "'print' takes one argument");
      else if (!args[0]->isScalar() && args[0]->kind != TypeKind::Error)
        error(c.args[0]->span, "E0402",
              "cannot print a value of type " + args[0]->name);
      return types_.voidType();
    }
    auto it = functionNames_.find(c.callee);
    if (it == functionNames_.end()) {
      error(c.calleeSpan, "E0302", "unknown function '" + c.callee + "'");
      for (ExprPtr &a : c.args)
        value(*a);
      return types_.errorType();
    }
    c.function = it->second;
    const FunctionDecl &f =
        program_.functions[static_cast<std::size_t>(it->second)];
    if (c.args.size() != f.params.size())
      error(c.span, "E0403",
            "'" + f.name + "' takes " + std::to_string(f.params.size()) +
                (f.params.size() == 1 ? " argument, " : " arguments, ") +
                std::to_string(c.args.size()) + " given");
    for (std::size_t i = 0; i < c.args.size(); ++i) {
      if (i < f.params.size())
        require(*c.args[i], f.vars[i].type);
      else
        value(*c.args[i]);
    }
    if (f.result->isAggregate())
      addFrame(f.result);
    return f.result;
  }

  const Type *structLiteral(StructLitExpr &s) {
    auto it = structNames_.find(s.name);
    if (it == structNames_.end()) {
      error(s.nameSpan, "E0303", "unknown struct '" + s.name + "'");
      for (FieldInit &f : s.fields)
        value(*f.value);
      return types_.errorType();
    }
    const StructInfo &info = types_.structAt(it->second);
    std::vector<bool> seen(info.fields.size(), false);
    for (FieldInit &f : s.fields) {
      f.fieldIndex = info.fieldIndex(f.name);
      if (f.fieldIndex < 0) {
        error(f.span, "E0305",
              "struct '" + s.name + "' has no field '" + f.name + "'");
        value(*f.value);
        continue;
      }
      auto index = static_cast<std::size_t>(f.fieldIndex);
      if (seen[index])
        error(f.span, "E0406", "field '" + f.name + "' is given twice");
      seen[index] = true;
      require(*f.value, info.fields[index].type);
    }
    for (std::size_t i = 0; i < seen.size(); ++i)
      if (!seen[i])
        error(s.nameSpan, "E0406",
              "missing field '" + info.fields[i].name + "'");
    addFrame(info.type);
    return info.type;
  }

  enum class Layout { Pending, Active, Done };

  Program &program_;
  TypeContext &types_;
  Diagnostics &diags_;
  std::unordered_map<std::string, std::uint32_t> structNames_;
  std::unordered_map<std::string, int> functionNames_;
  std::vector<Layout> layoutState_;

  FunctionDecl *function_ = nullptr;
  std::vector<std::unordered_map<std::string, int>> scopes_;
  State init_;
  std::uint64_t frameWords_ = 0;
};

} // namespace

void check(Program &program, Diagnostics &diags) {
  Checker(program, diags).run();
}

} // namespace wc
