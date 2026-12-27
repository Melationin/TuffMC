// One fixed TUFF site. Not a general-purpose rewriter or a Mod API.
#include <clang/ASTMatchers/ASTMatchFinder.h>
#include <clang/Index/USRGeneration.h>
#include <clang/Lex/Lexer.h>
#include <clang/Tooling/Core/Replacement.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/ADT/SmallString.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/raw_ostream.h>

#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

using namespace clang;
using namespace clang::ast_matchers;

namespace {
constexpr auto owner = "::tuff::ItemEntity::mergeWithNeighbours";
constexpr auto query = "::tuff::EntitySectionManager::visitItemMergeCandidates";

[[noreturn]] void fail(llvm::StringRef message) {
  llvm::errs() << "pilot: " << message << '\n';
  std::exit(1);
}

std::string identity(const Decl *decl) {
  llvm::SmallString<192> id;
  if (!decl || index::generateUSRForDecl(decl->getCanonicalDecl(), id))
    fail("missing declaration identity");
  return id.str().str();
}

const CXXMethodDecl *definition(ASTContext &ctx) {
  auto matches = match(
      cxxMethodDecl(isDefinition(), isExpansionInMainFile(), hasName(owner))
          .bind("owner"),
      ctx);
  if (matches.size() != 1)
    fail("expected exactly one definition");
  auto *method = matches.front().getNodeAs<CXXMethodDecl>("owner");
  llvm::errs() << "owner " << identity(method) << '\n';
  if (!method->getReturnType()->isVoidType() || method->isStatic() ||
      identity(method) !=
          "c:@N@tuff@S@ItemEntity@F@mergeWithNeighbours#&$@N@tuff@S@World#")
    fail("wrong owner signature");
  return method;
}

// Restrict eligibility to full, top-level calls. Never descend through
// a lambda or a local class just because the outer method is an ancestor.
const CXXMemberCallExpr *select(ASTContext &ctx, const CXXMethodDecl *method) {
  const CXXMemberCallExpr *result = nullptr;
  const auto *body = dyn_cast_or_null<CompoundStmt>(method->getBody());
  if (!body)
    fail("expected a compound body");
  for (auto *stmt : body->body()) {
    if (auto *cleanups = dyn_cast<ExprWithCleanups>(stmt))
      stmt = cleanups->getSubExpr();
    const auto *call = dyn_cast<CXXMemberCallExpr>(stmt);
    if (!call || !call->getMethodDecl() ||
        call->getMethodDecl()->getQualifiedNameAsString() !=
            std::string_view(query).substr(2))
      continue;
    if (result)
      fail("ambiguous call");
    result = call;
  }
  if (!result)
    fail("no direct call");
  llvm::errs() << "callee " << identity(result->getMethodDecl()) << '\n';
  if (!result->getType()->isVoidType() || result->getNumArgs() != 3 ||
      identity(result->getMethodDecl()) !=
          "c:@N@tuff@S@EntitySectionManager@F@visitItemMergeCandidates#"
          "&$@N@tuff@S@ItemEntity#&1$@N@tuff@S@Aabb#*Fb(#S0_#S0_#&$@N@tuff@S@"
          "World)#")
    fail("wrong query signature");
  const auto &sm = ctx.getSourceManager();
  for (auto loc :
       {result->getBeginLoc(), result->getExprLoc(), result->getEndLoc()})
    if (!loc.isFileID() || !sm.isWrittenInMainFile(loc))
      fail("macro or foreign file");
  return result;
}

constexpr auto preamble = R"cpp(#include <cstdio>
namespace {
struct TuffPilot {
  unsigned long long hits[5]{}, errors{};
  unsigned phase{};
  void hit(unsigned step) {
    errors += phase != step;
    phase = (step + 1) % 5;
    ++hits[step];
  }
  ~TuffPilot() {
    std::fprintf(stderr, "MX_PILOT A=%llu B=%llu inner=%llu b=%llu a=%llu errors=%llu phase=%u\n",
                 hits[0], hits[1], hits[2], hits[3], hits[4], errors, phase);
  }
};
thread_local TuffPilot pilot;
void outerPilot(auto &&next) { pilot.hit(0); next(); pilot.hit(4); }
void innerPilot(auto &&next) { pilot.hit(1); next(); pilot.hit(3); }
}
#line 1
)cpp";
} // namespace

int main(int argc, char **argv) {
  if (argc < 3)
    fail("usage: wrap <logical-source-path> <clang flags...> < source.cpp > "
         "generated.cpp");
  auto input = llvm::MemoryBuffer::getSTDIN();
  if (!input)
    fail("cannot read source");
  auto source = (*input)->getBuffer();
  std::vector<std::string> flags(argv + 2, argv + argc);
  auto parse = [&](llvm::StringRef text) {
    auto unit = tooling::buildASTFromCodeWithArgs(text, flags, argv[1]);
    if (!unit || unit->getDiagnostics().hasErrorOccurred())
      fail("AST rejected");
    return unit;
  };
  auto original = parse(source);
  auto &ctx = original->getASTContext();
  const auto *call = select(ctx, definition(ctx));
  auto &sm = ctx.getSourceManager();
  auto semi = Lexer::findNextToken(call->getEndLoc(), sm, ctx.getLangOpts());
  if (!semi || !semi->is(tok::semi) || !semi->getLocation().isFileID() ||
      !sm.isWrittenInMainFile(semi->getLocation()))
    fail("expected a file-spelled semicolon");
  unsigned begin = sm.getFileOffset(call->getBeginLoc());
  unsigned end = sm.getFileOffset(semi->getEndLoc());
  const std::string prefix = "outerPilot([&]{ innerPilot([&]{ pilot.hit(2); ";
  tooling::Replacements edits;
  for (auto edit : {tooling::Replacement(argv[1], 0, 0, preamble),
                    tooling::Replacement(
                        argv[1], begin, end - begin,
                        prefix + source.slice(begin, end).str() + " }); });")})
    if (auto err = edits.add(edit))
      fail(llvm::toString(std::move(err)));
  auto out = tooling::applyAllReplacements(source, edits);
  if (!out)
    fail(llvm::toString(out.takeError()));

  auto generated = parse(*out);
  auto &after = generated->getASTContext();
  auto *method = definition(after);
  unsigned offset = std::string_view(preamble).size() + begin + prefix.size();
  auto calls = match(
      traverse(TK_IgnoreUnlessSpelledInSource,
               stmt(forEachDescendant(
                   cxxMemberCallExpr(callee(cxxMethodDecl(hasName(query))))
                       .bind("call")))),
      *method->getBody(), after);
  llvm::errs() << "spelled queries " << calls.size() << '\n';
  if (calls.size() != 1)
    fail("query multiplicity changed");
  auto *bound = calls.front().getNodeAs<CXXMemberCallExpr>("call");
  if (after.getSourceManager().getFileOffset(bound->getBeginLoc()) != offset ||
      identity(bound->getMethodDecl()) != identity(call->getMethodDecl()))
    fail("query binding changed");
  llvm::errs() << "pilot: verified [" << begin << ", " << end << ") -> "
               << offset << '\n';
  llvm::outs() << *out;
}
