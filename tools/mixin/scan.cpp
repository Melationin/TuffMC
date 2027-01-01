// Clang 18 front end for the read-only planner. One invocation per translation
// unit.
#include <clang/AST/Attr.h>
#include <clang/Basic/Version.h>
#include <clang/AST/DeclCXX.h>
#include <clang/AST/ExprCXX.h>
#include <clang/AST/ExprConcepts.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/Utils.h>
#include <clang/Index/USRGeneration.h>
#include <llvm/Support/SHA256.h>
#include <clang/Lex/PreprocessingRecord.h>
#include <clang/Tooling/Tooling.h>
#include <cstdlib>
#include <llvm/Support/JSON.h>
#include <set>
#include <string>
#include <vector>

using namespace clang;
namespace json = llvm::json;

namespace {
[[noreturn]] void fail(llvm::StringRef message) {
  llvm::errs() << "MX201: " << message << '\n';
  std::exit(1);
}

std::string usr(const Decl *d) {
  llvm::SmallString<128> s;
  if (index::generateUSRForDecl(d->getCanonicalDecl(), s))
    fail("cannot identify declaration");
  return s.str().str();
}

// Use the same driver, virtual main file and include search as the AST pass.
// Preserve line markers and macro definitions, including system headers.
class Fingerprint final : public PreprocessorFrontendAction {
  void ExecuteAction() override {
    PreprocessorOutputOptions opts;
    opts.ShowCPP = opts.ShowMacros = opts.ShowLineMarkers = true;
    llvm::SmallString<1024> buffer;
    llvm::raw_svector_ostream out(buffer);
    DoPrintPreprocessedInput(getCompilerInstance().getPreprocessor(), &out, opts);
    llvm::SHA256 hash;
    hash.update(getClangFullVersion());
    hash.update(buffer.str());
    llvm::outs() << llvm::toHex(hash.final());
  }
};

class Scanner {
  ASTContext &ctx;
  SourceManager &sm;
  PrintingPolicy policy;
  bool handlers;
  std::set<unsigned> macros, markers;
  json::Array output;
  bool mainFile(SourceLocation loc) const {
    return loc.isValid() && sm.isWrittenInMainFile(sm.getExpansionLoc(loc));
  }
  unsigned offset(SourceLocation loc) const {
    return sm.getFileOffset(sm.getExpansionLoc(loc));
  }
  std::string type(QualType t) const {
    return t.getCanonicalType().getAsString(policy);
  }

  std::string mark(const Decl *d) {
    std::string result;
    for (auto *a : d->specific_attrs<AnnotateAttr>()) {
      if (!a->getAnnotation().starts_with("tuff:"))
        continue;
      if (!result.empty() || !mainFile(a->getLocation()) ||
          !markers.erase(offset(a->getLocation())))
        fail("duplicate or indirect Mixin marker");
      result = a->getAnnotation().drop_front(5).str();
    }
    return result;
  }

  json::Object span(SourceRange range, bool semicolon = false) const {
    auto start = range.getBegin(), end = range.getEnd();
    bool unsafe = !start.isFileID() || !end.isFileID() || !mainFile(start) ||
                  !mainFile(end);
    if (!mainFile(start) || !mainFile(end))
      return json::Object{
          {"unsafe", true}, {"begin", 0}, {"end", 0}, {"line", 0}};
    if (semicolon && !unsafe) {
      auto token = Lexer::findNextToken(end, sm, ctx.getLangOpts());
      if (!token || !token->is(tok::semi) || !mainFile(token->getLocation()) ||
          token->getLocation().isMacroID())
        unsafe = true;
      else
        end = token->getLocation();
    }
    auto chars = Lexer::makeFileCharRange(
        CharSourceRange::getTokenRange(start, end), sm, ctx.getLangOpts());
    unsigned a = offset(start), b = offset(end);
    if (chars.isInvalid())
      unsafe = true;
    else {
      a = offset(chars.getBegin());
      b = offset(chars.getEnd());
    }
    auto macro = macros.lower_bound(a);
    unsafe |= b <= a || (macro != macros.end() && *macro < b);
    return json::Object{{"begin", a},
                        {"end", b},
                        {"line", sm.getExpansionLineNumber(start)},
                        {"unsafe", unsafe}};
  }

  std::string signature(const FunctionDecl *fn, bool canonical) const {
    auto s = fn->getQualifiedNameAsString() + "(";
    for (unsigned i = 0; i < fn->getNumParams(); ++i) {
      auto t = fn->getParamDecl(i)->getType();
      if (i)
        s += ",";
      s += canonical ? type(t.getUnqualifiedType()) : t.getAsString(policy);
    }
    if (fn->isVariadic())
      s += fn->getNumParams() ? ",..." : "...";
    s += ")";
    if (auto *m = dyn_cast<CXXMethodDecl>(fn)) {
      if (m->isConst())
        s += " const";
      if (m->isVolatile())
        s += " volatile";
      if (m->getRefQualifier() == RQ_LValue)
        s += " &";
      if (m->getRefQualifier() == RQ_RValue)
        s += " &&";
    }
    return s;
  }

  // Inspect direct lexical children only. Passing a lambda as an argument is
  // valid, but the lambda's call operator is a different lexical owner.
  void sites(const Stmt *s, bool full, json::Array &out) const {
    if (!s || isa<LambdaExpr, CXXDefaultArgExpr, CXXDefaultInitExpr,
                  UnaryExprOrTypeTraitExpr, CXXNoexceptExpr, RequiresExpr,
                  CXXTypeidExpr>(s))
      return;
    // Discarded constexpr branches and generated loop helpers are not ordinary
    // calls.
    if (auto *branch = dyn_cast<IfStmt>(s); branch && branch->isConstexpr()) {
      if (auto chosen = branch->getNondiscardedCase(ctx))
        sites(*chosen, false, out);
      return;
    }
    if (auto *loop = dyn_cast<CXXForRangeStmt>(s)) {
      sites(loop->getInit(), false, out);
      sites(loop->getRangeInit(), false, out);
      sites(loop->getBody(), false, out);
      return;
    }
    if (auto *cleanup = dyn_cast<ExprWithCleanups>(s)) {
      sites(cleanup->getSubExpr(), full, out);
      return;
    }
    if (auto *ret = dyn_cast<ReturnStmt>(s); ret && ret->getRetValue()) {
      auto site = span(ret->getSourceRange(), true);
      site["kind"] = "return_value";
      const auto *value = ret->getRetValue();
      site["value"] = span(value->getSourceRange());
      site["braced"] = isa<InitListExpr>(value->IgnoreImplicit());
      out.push_back(std::move(site));
    }
    if (auto *decl = dyn_cast<DeclStmt>(s)) {
      for (auto *d : decl->decls()) {
        auto *v = dyn_cast<VarDecl>(d);
        if (!v)
          continue;
        auto site = span(decl->getSourceRange());
        site["kind"] = "local_decl";
        site["name"] = v->getNameAsString();
        site["type"] = type(v->getType());
        site["full"] = full && decl->isSingleDecl();
        out.push_back(std::move(site));
        sites(v->getInit(), false, out);
      }
      return;
    }
    if (auto *call = dyn_cast<CallExpr>(s)) {
      if (auto *fn = call->getDirectCallee();
          fn && !fn->isImplicit() && !isa<CXXOperatorCallExpr>(call)) {
        auto site = span(call->getSourceRange(), full);
        site["kind"] = "invoke";
        site["name"] = fn->getQualifiedNameAsString();
        site["usr"] = usr(fn);
        site["signature"] = signature(fn, true);
        site["spelling"] = signature(fn, false);
        site["type"] = type(fn->getReturnType());
        site["full"] = full;
        out.push_back(std::move(site));
      }
    }
    for (auto *child : s->children())
      sites(child, isa<CompoundStmt>(s), out);
  }

  // Compare direct call bindings at mapped byte offsets after rewriting.
  // Unlike selector discovery, follow lambda bodies (including continuations).
  void bindings(const Stmt *s, const FunctionDecl *owner,
                json::Array &out) const {
    if (!s || isa<CXXDefaultArgExpr, CXXDefaultInitExpr>(s))
      return;
    if (auto *call = dyn_cast<CallExpr>(s)) {
      const auto *fn = call->getDirectCallee();
      if (fn && !fn->isImplicit() && !isa<CXXOperatorCallExpr>(call) &&
          call->getBeginLoc().isFileID() && mainFile(call->getBeginLoc())) {
        json::Array params;
        for (auto *arg : call->arguments()) {
          auto *ref = dyn_cast<DeclRefExpr>(arg->IgnoreParenImpCasts());
          int pos = -1;
          if (ref)
            for (unsigned i = 0; i < owner->getNumParams(); ++i)
              if (ref->getDecl() == owner->getParamDecl(i))
                pos = int(i);
          params.push_back(pos);
        }
        auto *primary = fn->getPrimaryTemplate();
        const auto *decl = primary ? primary->getTemplatedDecl() : fn;
        out.push_back(json::Object{{"offset", offset(call->getBeginLoc())},
                                   {"usr", usr(decl)},
                                   {"argc", call->getNumArgs()},
                                   {"params", std::move(params)},
                                   {"type", type(call->getType())},
                                   {"category", int(call->getValueKind())}});
      }
    }
    for (auto *child : s->children())
      bindings(child, owner, out);
  }

  void target(const FunctionDecl *fn) {
    if (!fn->isThisDeclarationADefinition() || fn->isImplicit() ||
        fn->isTemplated() ||
        fn->getTemplatedKind() != FunctionDecl::TK_NonTemplate ||
        isa<CXXConstructorDecl, CXXDestructorDecl>(fn))
      return;
    auto *body = dyn_cast_or_null<CompoundStmt>(fn->getBody());
    if (!body || !mainFile(body->getLBracLoc()))
      return;
    auto info = span(body->getSourceRange());
    // An unrelated macro elsewhere in the body need not block a local site.
    info["unsupported"] =
        fn->isConstexpr() || fn->getReturnType()->isDependentType() ||
        fn->isVariadic() || fn->getLocation().isMacroID() ||
        body->getLBracLoc().isMacroID() || body->getRBracLoc().isMacroID();
    info["name"] = fn->getQualifiedNameAsString();
    info["usr"] = usr(fn);
    info["signature"] = signature(fn, true);
    info["spelling"] = signature(fn, false);
    info["return"] = type(fn->getReturnType());
    info["scalar"] = fn->getReturnType()->isScalarType();
    json::Array inputs;
    auto *m = dyn_cast<CXXMethodDecl>(fn);
    info["member"] = bool(m);
    info["self"] = m && !m->isStatic();
    json::Array names;
    bool forwardable = true;
    for (auto *p : fn->parameters()) {
      names.push_back(p->getNameAsString());
      if (!p->getIdentifier() || p->getType()->isRValueReferenceType())
        forwardable = false;
    }
    info["forwardable"] = forwardable;
    info["parameters"] = std::move(names);
    json::Array calls;
    bindings(body, fn, calls);
    info["calls"] = std::move(calls);
    if (m && !m->isStatic())
      inputs.push_back(
          type(ctx.getLValueReferenceType(m->getThisType()->getPointeeType())));
    for (auto *p : fn->parameters()) {
      auto t = p->getType();
      inputs.push_back(type(t->isReferenceType() ? t
                                                 : ctx.getLValueReferenceType(
                                                       ctx.getConstType(t))));
    }
    info["inputs"] = std::move(inputs);
    json::Array nodes;
    sites(body, false, nodes);
    info["nodes"] = std::move(nodes);
    output.push_back(std::move(info));
  }

  static void inspectNext(const Stmt *s, const ParmVarDecl *next,
                          unsigned &uses) {
    if (!s)
      return;
    if (isa<ReturnStmt, GotoStmt, IndirectGotoStmt, LabelStmt, LambdaExpr>(s))
      fail("wrap requires straight-line next() without return, jump or nested "
           "lambda");
    if (auto *ref = dyn_cast<DeclRefExpr>(s); ref && ref->getDecl() == next)
      ++uses;
    if (auto *decl = dyn_cast<DeclStmt>(s)) {
      for (auto *d : decl->decls())
        if (isa<CXXRecordDecl>(d))
          fail("local class in wrapper");
    }
    for (auto *child : s->children())
      inspectNext(child, next, uses);
  }

  void handler(const CXXMethodDecl *m, const std::string &owner) {
    auto spec = mark(m);
    if (spec.empty())
      return;
    auto *body = dyn_cast_or_null<CompoundStmt>(m->getBody());
    if (owner.empty() || !m->isStatic() || m->getAccess() != AS_public ||
        !body || m->isVariadic() || m->isDeleted() || m->isConstexpr())
      fail("handler needs a marked record and public static definition");
    bool wrap = spec.starts_with("wrap:");
    if (wrap) {
      if (!m->getNumParams())
        fail("missing continuation");
      auto *next = m->getParamDecl(m->getNumParams() - 1);
      auto *tmpl = m->getDescribedFunctionTemplate();
      if (!tmpl || tmpl->getTemplateParameters()->size() != 1 ||
          !next->getType()->isRValueReferenceType() || !tmpl->isAbbreviated() ||
          !next->getType()->getPointeeType()->isTemplateTypeParmType() ||
          next->getType()->getPointeeType().hasQualifiers())
        fail("expected auto&& continuation");
      unsigned calls = 0, uses = 0;
      for (auto *s : body->body()) {
        if (auto *call = dyn_cast<CallExpr>(s); call && !call->getNumArgs()) {
          auto *ref =
              dyn_cast<DeclRefExpr>(call->getCallee()->IgnoreParenImpCasts());
          if (ref && ref->getDecl() == next)
            ++calls;
        }
      }
      inspectNext(body, next, uses);
      if (calls != 1 || uses != 1)
        fail("expected exactly one top-level next() and no other uses");
    } else if (m->isTemplated())
      fail("only wrap may have an auto&& parameter");
    json::Array params;
    for (unsigned i = 0; i < m->getNumParams() - unsigned(wrap); ++i)
      params.push_back(type(m->getParamDecl(i)->getType()));
    output.push_back(
        json::Object{{"usr", usr(m)},
                     {"owner", owner},
                     {"record", m->getParent()->getQualifiedNameAsString()},
                     {"definition",
                      sm.getExpansionLineNumber(m->getParent()->getLocation())},
                     {"spec", spec},
                     {"name", m->getQualifiedNameAsString()},
                     {"line", sm.getExpansionLineNumber(m->getLocation())},
                     {"return", type(m->getReturnType())},
                     {"params", std::move(params)}});
  }

  void visit(const DeclContext *dc, const std::string &owner = {}) {
    for (auto *d : dc->decls()) {
      if (d->isImplicit() || !mainFile(d->getLocation()))
        continue;
      if (auto *link = dyn_cast<LinkageSpecDecl>(d)) {
        visit(link);
      } else if (auto *ns = dyn_cast<NamespaceDecl>(d)) {
        visit(ns);
      } else if (auto *record = dyn_cast<CXXRecordDecl>(d);
                 record && record->isThisDeclarationADefinition()) {
        auto binding = handlers ? mark(record) : "";
        if (!binding.empty() &&
            (!record->getDeclContext()->isNamespace() ||
             record->isInAnonymousNamespace() || record->getName().empty() ||
             (!binding.starts_with("type:") && !binding.starts_with("file:"))))
          fail("TUFF_MIXIN/TUFF_FILE requires a named namespace and record");
        auto before = output.size();
        visit(record, binding);
        if (!binding.empty() && before == output.size())
          fail("empty Mixin record");
      } else {
        if (auto *templ = dyn_cast<FunctionTemplateDecl>(d))
          d = templ->getTemplatedDecl();
        if (auto *fn = dyn_cast<FunctionDecl>(d)) {
          if (!handlers)
            target(fn);
          else if (auto *m = dyn_cast<CXXMethodDecl>(fn))
            handler(m, owner);
        }
      }
    }
  }

public:
  Scanner(ASTUnit &unit, bool readHandlers)
      : ctx(unit.getASTContext()), sm(ctx.getSourceManager()),
        policy(ctx.getLangOpts()), handlers(readHandlers) {
    policy.SuppressTagKeyword = true;
    policy.FullyQualifiedName = true;
    auto *pp = unit.getPreprocessor().getPreprocessingRecord();
    if (!pp)
      fail("preprocessing record unavailable");
    for (auto *entry : *pp) {
      auto *exp = dyn_cast<MacroExpansion>(entry);
      if (!exp || !mainFile(exp->getSourceRange().getBegin()))
        continue;
      unsigned start = offset(exp->getSourceRange().getBegin());
      macros.insert(start);
      auto name = exp->getName()->getName();
      if (handlers && (name == "TUFF_MIXIN" || name == "TUFF_FILE" ||
                       name == "TUFF_INJECT" || name == "TUFF_WRAP_OPERATION" ||
                       name == "TUFF_MODIFY_RETURN_VALUE" ||
                       name == "TUFF_OVERWRITE" || name == "TUFF_REDIRECT"))
        markers.insert(start);
    }
    visit(ctx.getTranslationUnitDecl());
    if (!markers.empty())
      fail("unbound Mixin marker at byte " + std::to_string(*markers.begin()));
    llvm::outs() << json::Value(std::move(output)) << '\n';
  }
};
} // namespace

int main(int argc, char **argv) {
  if (argc < 4 ||
      (std::string(argv[1]) != "handlers" && std::string(argv[1]) != "target" &&
       std::string(argv[1]) != "verify"))
    fail("usage: scan handlers|target|verify path <clang flags>");
  auto source = std::string(argv[1]) == "verify"
                    ? llvm::MemoryBuffer::getSTDIN()
                    : llvm::MemoryBuffer::getFile(argv[2]);
  if (!source)
    fail("cannot read input");
  std::vector<std::string> args(argv + 3, argv + argc);
  args.insert(args.end(),
              {"-x", "c++", "-Xclang", "-detailed-preprocessing-record"});
  if (std::string(argv[1]) == "handlers")
    args.insert(args.end(),
                {"-DTUFF_MIXIN_ANALYSIS=1", "-Wno-pragma-once-outside-header",
                 "-Werror=ignored-attributes"});
  if (std::string(argv[3]) == "--fingerprint") {
    args.erase(args.begin());
    return !tooling::runToolOnCodeWithArgs(std::make_unique<Fingerprint>(),
                                           (*source)->getBuffer(), args, argv[2]);
  }
  auto unit =
      tooling::buildASTFromCodeWithArgs((*source)->getBuffer(), args, argv[2]);
  if (!unit || unit->getDiagnostics().hasErrorOccurred())
    fail("invalid translation unit");
  Scanner scanner(*unit, std::string(argv[1]) == "handlers");
}
