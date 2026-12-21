#include "siliscope/NoVolatileMutex.h"

#include "siliscope/Report.h"

#include "clang/AST/Decl.h"
#include "clang/AST/Expr.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/AST/Stmt.h"
#include "clang/ASTMatchers/ASTMatchers.h"

#include <string>
#include <vector>

using clang::BinaryOperator;
using clang::DeclRefExpr;
using clang::Expr;
using clang::FunctionDecl;
using clang::QualType;
using clang::UnaryOperator;
using clang::VarDecl;
using clang::ast_matchers::functionDecl;
using clang::ast_matchers::isDefinition;
using clang::ast_matchers::isImplicit;
using clang::ast_matchers::unless;

namespace {

constexpr const char *kId = "ss.conc.no-volatile-mutex";

bool allowed(const FunctionDecl *fn, Reporter &reporter) {
  if (!fn || !fn->getDeclName().isIdentifier()) {
    return false;
  }
  const std::string name = fn->getName().str();
  return !name.empty() && reporter.allows(kId, name.c_str());
}

// A shared volatile scalar. A pointer or a field is a register, not this hint.
const VarDecl *volatileScalar(const Expr *expr) {
  if (!expr) {
    return nullptr;
  }
  const auto *ref = llvm::dyn_cast<DeclRefExpr>(expr->IgnoreParenImpCasts());
  if (!ref) {
    return nullptr;
  }
  const auto *var = llvm::dyn_cast<VarDecl>(ref->getDecl());
  if (!var || !var->hasGlobalStorage()) {
    return nullptr;
  }
  const QualType type = var->getType();
  if (type.isNull() || !type.isVolatileQualified() || type->isPointerType() ||
      type->isReferenceType() || type->isRecordType()) {
    return nullptr;
  }
  return var->getCanonicalDecl();
}

class Mentions : public clang::RecursiveASTVisitor<Mentions> {
public:
  const VarDecl *want = nullptr;
  bool found = false;

  bool VisitDeclRefExpr(DeclRefExpr *ref) {
    if (found || !ref || !want) {
      return true;
    }
    if (const auto *var = llvm::dyn_cast<VarDecl>(ref->getDecl())) {
      found = var->getCanonicalDecl() == want;
    }
    return !found;
  }
};

bool mentions(const Expr *expr, const VarDecl *var) {
  if (!expr || !var) {
    return false;
  }
  Mentions walk;
  walk.want = var;
  walk.TraverseStmt(const_cast<Expr *>(expr));
  return walk.found;
}

struct Hit {
  clang::SourceLocation where;
  std::string name;
};

class FindRmw : public clang::RecursiveASTVisitor<FindRmw> {
public:
  std::vector<Hit> hits;

  void note(const VarDecl *var, clang::SourceLocation where) {
    if (!var) {
      return;
    }
    Hit hit;
    hit.where = where;
    if (var->getDeclName().isIdentifier()) {
      hit.name = var->getName().str();
    }
    hits.push_back(std::move(hit));
  }

  bool VisitUnaryOperator(UnaryOperator *op) {
    if (!op || !op->isIncrementDecrementOp()) {
      return true;
    }
    note(volatileScalar(op->getSubExpr()), op->getExprLoc());
    return true;
  }

  bool VisitBinaryOperator(BinaryOperator *op) {
    if (!op || !op->isAssignmentOp()) {
      return true;
    }
    const VarDecl *var = volatileScalar(op->getLHS());
    if (!var) {
      return true;
    }
    if (op->isCompoundAssignmentOp() || mentions(op->getRHS(), var)) {
      note(var, op->getExprLoc());
    }
    return true;
  }
};

} // namespace

void NoVolatileMutexCheck::registerMatchers(clang::ast_matchers::MatchFinder &finder) {
  finder.addMatcher(functionDecl(isDefinition(), unless(isImplicit())).bind("fn"), this);
}

void NoVolatileMutexCheck::run(const clang::ast_matchers::MatchFinder::MatchResult &result) {
  const auto *fn = result.Nodes.getNodeAs<FunctionDecl>("fn");
  if (!fn || !fn->getBody() || !result.SourceManager || fn->isTemplateInstantiation() ||
      allowed(fn, reporter)) {
    return;
  }
  FindRmw walk;
  walk.TraverseStmt(fn->getBody());
  for (const Hit &hit : walk.hits) {
    std::string msg = "volatile does not make this read-modify-write";
    if (!hit.name.empty()) {
      msg += " of ";
      msg += hit.name;
    }
    msg += " atomic";
    reporter.emit(*result.SourceManager, hit.where, kId, msg.c_str());
  }
}
