// Recursive descent, with precedence climbing for binary operators.
//
// Recovery is panic mode: a syntax error throws SyntaxError, which is caught at
// the nearest statement or declaration boundary; the parser then skips to a
// likely restart point. LimitExceeded is not recoverable and ends the parse.
#include "core/parser.h"

#include <algorithm>

#include "core/limits.h"

namespace wc {
namespace {

struct SyntaxError {};
struct LimitExceeded {};

// 0 means "not a binary operator".
int precedence(Tok kind) {
  switch (kind) {
  case Tok::PipePipe: return 1;
  case Tok::AmpAmp: return 2;
  case Tok::EqualEqual:
  case Tok::BangEqual: return 3;
  case Tok::Less:
  case Tok::LessEqual:
  case Tok::Greater:
  case Tok::GreaterEqual: return 4;
  case Tok::Plus:
  case Tok::Minus: return 5;
  case Tok::Star:
  case Tok::Slash:
  case Tok::Percent: return 6;
  default: return 0;
  }
}

constexpr bool isComparison(int level) { return level == 3 || level == 4; }

BinaryOp binaryOp(Tok kind) {
  switch (kind) {
  case Tok::PipePipe: return BinaryOp::Or;
  case Tok::AmpAmp: return BinaryOp::And;
  case Tok::EqualEqual: return BinaryOp::Eq;
  case Tok::BangEqual: return BinaryOp::Ne;
  case Tok::Less: return BinaryOp::Lt;
  case Tok::LessEqual: return BinaryOp::Le;
  case Tok::Greater: return BinaryOp::Gt;
  case Tok::GreaterEqual: return BinaryOp::Ge;
  case Tok::Plus: return BinaryOp::Add;
  case Tok::Minus: return BinaryOp::Sub;
  case Tok::Star: return BinaryOp::Mul;
  case Tok::Slash: return BinaryOp::Div;
  default: return BinaryOp::Rem;
  }
}

constexpr std::uint64_t kIntMinMagnitude = std::uint64_t{1} << 63;

class Parser {
public:
  Parser(const SourceFile &source, const std::vector<Token> &tokens,
         Diagnostics &diags)
      : source_(source), tokens_(tokens), diags_(diags) {}

  Program run() {
    Program program;
    try {
      while (!at(Tok::Eof) && !diags_.full())
        declaration(program);
    } catch (const LimitExceeded &) {
    }
    return program;
  }

private:
  // ---- Token access ----

  const Token &peek(std::size_t ahead = 0) const {
    return tokens_[std::min(pos_ + ahead, tokens_.size() - 1)];
  }
  bool at(Tok kind) const { return peek().kind == kind; }
  const Token &advance() {
    const Token &t = peek();
    previousEnd_ = t.span.end;
    if (t.kind != Tok::Eof)
      ++pos_;
    return t;
  }
  bool accept(Tok kind) {
    if (!at(kind))
      return false;
    advance();
    return true;
  }
  std::string text(const Token &t) const {
    return std::string(source_.slice(t.span));
  }
  Span spanFrom(std::uint32_t begin) const { return {begin, previousEnd_}; }

  [[noreturn]] void fail(const std::string &expected) {
    diags_.error(peek().span, "E0201",
                 "expected " + expected + ", found " +
                     tokenSpelling(peek().kind));
    throw SyntaxError{};
  }
  const Token &expect(Tok kind) {
    if (!at(kind))
      fail(tokenSpelling(kind));
    return advance();
  }

  // ---- Limits ----

  [[noreturn]] void limit(Span span, const char *code, const std::string &what) {
    diags_.error(span, code, what);
    throw LimitExceeded{};
  }
  [[noreturn]] void tooDeep(Span span) {
    limit(span, "E0202",
          "nesting is deeper than " + std::to_string(kMaxNesting) + " levels");
  }

  // Counts one level of parser recursion for as long as it is alive.
  struct Nest {
    explicit Nest(Parser &p) : parser(p) {
      if (++parser.depth_ > kMaxNesting)
        parser.tooDeep(parser.peek().span);
    }
    ~Nest() { --parser.depth_; }
    Parser &parser;
  };

  void countNode(Span span) {
    if (++nodes_ > kMaxFunctionNodes)
      limit(span, "E0410",
            "function has more than " + std::to_string(kMaxFunctionNodes) +
                " syntax nodes");
  }

  // Every expression node passes through here. A left-associative chain builds
  // a deep tree without deep parser recursion, so tree height is checked too.
  template <typename T>
  std::unique_ptr<T> finish(std::unique_ptr<T> node, std::uint32_t childHeight) {
    node->height = childHeight + 1;
    if (node->height + statementDepth_ > kMaxNesting)
      tooDeep(node->span);
    countNode(node->span);
    return node;
  }

  // ---- Declarations ----

  void declaration(Program &program) {
    nodes_ = 0;
    depth_ = 0;
    statementDepth_ = 0;
    try {
      if (at(Tok::KwFn))
        program.functions.push_back(function());
      else if (at(Tok::KwStruct))
        program.structs.push_back(structure());
      else
        fail("'fn' or 'struct'");
    } catch (const SyntaxError &) {
      advance();
      while (!at(Tok::Eof) && !at(Tok::KwFn) && !at(Tok::KwStruct))
        advance();
    }
  }

  StructDecl structure() {
    StructDecl decl;
    std::uint32_t begin = advance().span.begin;
    const Token &name = expect(Tok::Identifier);
    decl.name = text(name);
    decl.nameSpan = name.span;
    expect(Tok::LBrace);
    do {
      if (at(Tok::RBrace) && !decl.fields.empty())
        break;
      FieldDecl field;
      const Token &fieldName = expect(Tok::Identifier);
      field.name = text(fieldName);
      field.span = fieldName.span;
      expect(Tok::Colon);
      field.type = type();
      decl.fields.push_back(std::move(field));
    } while (accept(Tok::Comma));
    expect(Tok::RBrace);
    decl.span = spanFrom(begin);
    return decl;
  }

  FunctionDecl function() {
    FunctionDecl decl;
    std::uint32_t begin = advance().span.begin;
    const Token &name = expect(Tok::Identifier);
    decl.name = text(name);
    decl.nameSpan = name.span;
    expect(Tok::LParen);
    while (!at(Tok::RParen)) {
      ParamDecl param;
      const Token &paramName = expect(Tok::Identifier);
      param.name = text(paramName);
      param.span = paramName.span;
      expect(Tok::Colon);
      param.type = type();
      countNode(param.span);
      decl.params.push_back(std::move(param));
      if (!accept(Tok::Comma))
        break;
    }
    expect(Tok::RParen);
    if (accept(Tok::Arrow))
      decl.returnType = type();
    decl.body = block();
    decl.span = spanFrom(begin);
    return decl;
  }

  std::uint32_t arrayLength() {
    if (!at(Tok::IntLiteral) || peek().intValue == 0 ||
        peek().intValue > kMaxArrayLength) {
      diags_.error(peek().span, "E0206",
                   "array length must be an integer literal from 1 to " +
                       std::to_string(kMaxArrayLength));
      throw SyntaxError{};
    }
    return static_cast<std::uint32_t>(advance().intValue);
  }

  TypeExprPtr type() {
    Nest nest(*this);
    auto t = std::make_unique<TypeExpr>();
    std::uint32_t begin = peek().span.begin;
    switch (peek().kind) {
    case Tok::KwInt:
      t->kind = TypeExpr::Kind::Int;
      advance();
      break;
    case Tok::KwFloat:
      t->kind = TypeExpr::Kind::Float;
      advance();
      break;
    case Tok::KwBool:
      t->kind = TypeExpr::Kind::Bool;
      advance();
      break;
    case Tok::Identifier:
      t->kind = TypeExpr::Kind::Named;
      t->name = text(advance());
      break;
    case Tok::LBracket:
      advance();
      t->kind = TypeExpr::Kind::Array;
      t->element = type();
      expect(Tok::Semicolon);
      t->length = arrayLength();
      expect(Tok::RBracket);
      break;
    default:
      fail("a type");
    }
    t->span = spanFrom(begin);
    return t;
  }

  // ---- Statements ----

  BlockPtr block() {
    Nest nest(*this);
    struct StatementLevel {
      std::uint32_t &level;
      explicit StatementLevel(std::uint32_t &l) : level(l) { ++level; }
      ~StatementLevel() { --level; }
    } statementLevel(statementDepth_);

    std::uint32_t begin = expect(Tok::LBrace).span.begin;
    auto result = std::make_unique<BlockStmt>(Span{});
    while (!at(Tok::RBrace)) {
      // A new declaration here means the closing brace is missing.
      if (at(Tok::Eof) || at(Tok::KwFn) || at(Tok::KwStruct) || diags_.full())
        fail("'}'");
      std::size_t before = pos_;
      try {
        result->statements.push_back(statement());
      } catch (const SyntaxError &) {
        synchronize(before);
      }
    }
    advance();
    result->span = spanFrom(begin);
    countNode(result->span);
    return result;
  }

  // Skips the rest of a broken statement: through the next ';' or balanced
  // block, or up to a token that starts a new statement.
  void synchronize(std::size_t statementStart) {
    int braces = 0;
    while (!at(Tok::Eof) && !at(Tok::KwFn) && !at(Tok::KwStruct)) {
      bool moved = pos_ != statementStart;
      if (braces == 0 && moved &&
          (at(Tok::RBrace) || at(Tok::KwVar) || at(Tok::KwIf) ||
           at(Tok::KwWhile) || at(Tok::KwReturn)))
        return;
      Tok kind = advance().kind;
      if (kind == Tok::LBrace)
        ++braces;
      else if (kind == Tok::RBrace && --braces <= 0)
        return;
      else if (kind == Tok::Semicolon && braces == 0)
        return;
    }
  }

  StmtPtr statement() {
    std::uint32_t begin = peek().span.begin;
    switch (peek().kind) {
    case Tok::LBrace:
      return block();
    case Tok::KwVar:
      return varDecl();
    case Tok::KwIf:
      return ifStatement();
    case Tok::KwWhile: {
      advance();
      auto s = std::make_unique<WhileStmt>(Span{});
      s->condition = condition();
      s->body = block();
      s->span = spanFrom(begin);
      countNode(s->span);
      return s;
    }
    case Tok::KwReturn: {
      advance();
      auto s = std::make_unique<ReturnStmt>(Span{});
      if (!at(Tok::Semicolon))
        s->value = expression();
      expect(Tok::Semicolon);
      s->span = spanFrom(begin);
      countNode(s->span);
      return s;
    }
    default:
      return assignmentOrCall();
    }
  }

  StmtPtr varDecl() {
    std::uint32_t begin = advance().span.begin;
    auto s = std::make_unique<VarDeclStmt>(Span{});
    const Token &name = expect(Tok::Identifier);
    s->name = text(name);
    s->nameSpan = name.span;
    if (accept(Tok::Colon))
      s->typeExpr = type();
    if (accept(Tok::Assign))
      s->init = expression();
    expect(Tok::Semicolon);
    s->span = spanFrom(begin);
    countNode(s->span);
    return s;
  }

  ExprPtr condition() {
    expect(Tok::LParen);
    ExprPtr e = expression();
    expect(Tok::RParen);
    return e;
  }

  // "else if" chains are a flat list, so they add no nesting.
  StmtPtr ifStatement() {
    std::uint32_t begin = advance().span.begin;
    auto s = std::make_unique<IfStmt>(Span{});
    for (;;) {
      IfArm arm;
      arm.condition = condition();
      arm.body = block();
      s->arms.push_back(std::move(arm));
      if (!accept(Tok::KwElse))
        break;
      if (accept(Tok::KwIf))
        continue;
      s->elseBody = block();
      break;
    }
    s->span = spanFrom(begin);
    countNode(s->span);
    return s;
  }

  static bool isPlace(const Expr &e) {
    const Expr *cursor = &e;
    for (;;) {
      if (cursor->kind == ExprKind::Var)
        return true;
      if (cursor->kind == ExprKind::Index)
        cursor = static_cast<const IndexExpr *>(cursor)->base.get();
      else if (cursor->kind == ExprKind::Field)
        cursor = static_cast<const FieldExpr *>(cursor)->base.get();
      else
        return false;
    }
  }

  StmtPtr assignmentOrCall() {
    std::uint32_t begin = peek().span.begin;
    ExprPtr first = expression();
    if (at(Tok::Assign)) {
      if (!isPlace(*first)) {
        diags_.error(first->span, "E0205", "cannot assign to this expression");
        throw SyntaxError{};
      }
      advance();
      auto s = std::make_unique<AssignStmt>(Span{});
      s->target = std::move(first);
      s->value = expression();
      expect(Tok::Semicolon);
      s->span = spanFrom(begin);
      countNode(s->span);
      return s;
    }
    if (!at(Tok::Semicolon))
      fail("';'");
    if (first->kind != ExprKind::Call) {
      diags_.error(first->span, "E0204",
                   "only a call can be used as a statement");
      throw SyntaxError{};
    }
    advance();
    auto s = std::make_unique<CallStmt>(spanFrom(begin));
    s->call = std::move(first);
    countNode(s->span);
    return s;
  }

  // ---- Expressions ----

  ExprPtr expression() { return binary(1); }

  ExprPtr binary(int minimum) {
    std::uint32_t begin = peek().span.begin;
    ExprPtr lhs = unary();
    for (;;) {
      int level = precedence(peek().kind);
      if (level < minimum || level == 0)
        return lhs;
      const Token &op = advance();
      ExprPtr rhs = binary(level + 1);
      auto node = std::make_unique<BinaryExpr>(spanFrom(begin));
      node->op = binaryOp(op.kind);
      node->opOffset = op.span.begin;
      std::uint32_t height = std::max(lhs->height, rhs->height);
      node->lhs = std::move(lhs);
      node->rhs = std::move(rhs);
      lhs = finish(std::move(node), height);
      if (isComparison(level) && precedence(peek().kind) == level) {
        diags_.error(peek().span, "E0203",
                     "comparison operators cannot be chained");
        throw SyntaxError{};
      }
    }
  }

  ExprPtr unary() {
    Nest nest(*this);
    std::uint32_t begin = peek().span.begin;
    if (at(Tok::Minus) && peek(1).kind == Tok::IntLiteral &&
        peek(1).intValue == kIntMinMagnitude) {
      advance();
      advance();
      auto node = std::make_unique<IntLitExpr>(spanFrom(begin));
      node->value = INT64_MIN;
      return postfix(finish(std::move(node), 0), begin);
    }
    if (at(Tok::Minus) || at(Tok::Bang)) {
      UnaryOp op = advance().kind == Tok::Minus ? UnaryOp::Neg : UnaryOp::Not;
      ExprPtr operand = unary();
      auto node = std::make_unique<UnaryExpr>(spanFrom(begin));
      node->op = op;
      std::uint32_t height = operand->height;
      node->operand = std::move(operand);
      return finish(std::move(node), height);
    }
    return postfix(primary(), begin);
  }

  ExprPtr postfix(ExprPtr e, std::uint32_t begin) {
    for (;;) {
      if (at(Tok::LBracket)) {
        std::uint32_t bracket = advance().span.begin;
        ExprPtr index = expression();
        expect(Tok::RBracket);
        auto node = std::make_unique<IndexExpr>(spanFrom(begin));
        node->opOffset = bracket;
        std::uint32_t height = std::max(e->height, index->height);
        node->base = std::move(e);
        node->index = std::move(index);
        e = finish(std::move(node), height);
      } else if (accept(Tok::Dot)) {
        const Token &field = expect(Tok::Identifier);
        auto node = std::make_unique<FieldExpr>(spanFrom(begin));
        node->field = text(field);
        node->fieldSpan = field.span;
        std::uint32_t height = e->height;
        node->base = std::move(e);
        e = finish(std::move(node), height);
      } else {
        return e;
      }
    }
  }

  // Parses "a, b, c" up to `close`, allowing a trailing comma.
  std::uint32_t list(std::vector<ExprPtr> &out, Tok close) {
    std::uint32_t height = 0;
    while (!at(close)) {
      out.push_back(expression());
      height = std::max(height, out.back()->height);
      if (!accept(Tok::Comma))
        break;
    }
    expect(close);
    return height;
  }

  ExprPtr primary() {
    std::uint32_t begin = peek().span.begin;
    switch (peek().kind) {
    case Tok::IntLiteral: {
      const Token &t = advance();
      if (t.intValue >= kIntMinMagnitude)
        diags_.error(t.span, "E0103", "integer literal is out of range");
      auto node = std::make_unique<IntLitExpr>(t.span);
      node->value = static_cast<std::int64_t>(t.intValue);
      return finish(std::move(node), 0);
    }
    case Tok::FloatLiteral: {
      const Token &t = advance();
      auto node = std::make_unique<FloatLitExpr>(t.span);
      node->value = t.floatValue;
      return finish(std::move(node), 0);
    }
    case Tok::KwTrue:
    case Tok::KwFalse: {
      const Token &t = advance();
      auto node = std::make_unique<BoolLitExpr>(t.span);
      node->value = t.kind == Tok::KwTrue;
      return finish(std::move(node), 0);
    }
    case Tok::LParen: {
      advance();
      ExprPtr inner = expression();
      expect(Tok::RParen);
      return inner;
    }
    case Tok::KwInt:
    case Tok::KwFloat: {
      bool toFloat = advance().kind == Tok::KwFloat;
      expect(Tok::LParen);
      ExprPtr operand = expression();
      expect(Tok::RParen);
      auto node = std::make_unique<ConvertExpr>(spanFrom(begin));
      node->toFloat = toFloat;
      std::uint32_t height = operand->height;
      node->operand = std::move(operand);
      return finish(std::move(node), height);
    }
    case Tok::LBracket:
      return arrayLiteral();
    case Tok::Identifier:
      return named();
    default:
      fail("an expression");
    }
  }

  ExprPtr arrayLiteral() {
    std::uint32_t begin = advance().span.begin;
    if (at(Tok::RBracket))
      fail("an expression");
    ExprPtr first = expression();
    if (accept(Tok::Semicolon)) {
      std::uint32_t count = arrayLength();
      expect(Tok::RBracket);
      auto node = std::make_unique<ArrayRepeatExpr>(spanFrom(begin));
      node->count = count;
      std::uint32_t height = first->height;
      node->value = std::move(first);
      return finish(std::move(node), height);
    }
    std::vector<ExprPtr> elements;
    std::uint32_t height = first->height;
    elements.push_back(std::move(first));
    if (accept(Tok::Comma))
      height = std::max(height, list(elements, Tok::RBracket));
    else
      expect(Tok::RBracket);
    auto node = std::make_unique<ArrayLitExpr>(spanFrom(begin));
    node->elements = std::move(elements);
    return finish(std::move(node), height);
  }

  // A variable, a call or a struct literal.
  ExprPtr named() {
    const Token &name = advance();
    if (at(Tok::LParen)) {
      advance();
      std::vector<ExprPtr> args;
      std::uint32_t height = list(args, Tok::RParen);
      auto node = std::make_unique<CallExpr>(spanFrom(name.span.begin));
      node->callee = text(name);
      node->calleeSpan = name.span;
      node->args = std::move(args);
      return finish(std::move(node), height);
    }
    if (at(Tok::LBrace)) {
      advance();
      std::vector<FieldInit> fields;
      std::uint32_t height = 0;
      do {
        if (at(Tok::RBrace) && !fields.empty())
          break;
        FieldInit init;
        const Token &field = expect(Tok::Identifier);
        init.name = text(field);
        init.span = field.span;
        expect(Tok::Colon);
        init.value = expression();
        height = std::max(height, init.value->height);
        fields.push_back(std::move(init));
      } while (accept(Tok::Comma));
      expect(Tok::RBrace);
      auto node = std::make_unique<StructLitExpr>(spanFrom(name.span.begin));
      node->name = text(name);
      node->nameSpan = name.span;
      node->fields = std::move(fields);
      return finish(std::move(node), height);
    }
    auto node = std::make_unique<VarExpr>(name.span);
    node->name = text(name);
    return finish(std::move(node), 0);
  }

  const SourceFile &source_;
  const std::vector<Token> &tokens_;
  Diagnostics &diags_;
  std::size_t pos_ = 0;
  std::uint32_t previousEnd_ = 0;
  std::uint32_t depth_ = 0;
  std::uint32_t statementDepth_ = 0;
  std::uint32_t nodes_ = 0;
};

} // namespace

Program parse(const SourceFile &source, const std::vector<Token> &tokens,
              Diagnostics &diags) {
  return Parser(source, tokens, diags).run();
}

} // namespace wc
