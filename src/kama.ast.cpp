// Definitions for AST member functions that are not inline in kama.ast.h.
//
// Historically these lived in the LLVM backend (kama.codegen.cpp). With the
// pivot to a C transpiler the only thing the AST itself needs is the base
// constructor, which snapshots the current source position from the context.

#include "kama.ast.h"
#include "kama.context.h"

ASTNode::ASTNode(CodeGenContext& context)
    : line(context.line)
    , column(context.col)
    , endLine(context.endLine)
    , endColumn(context.endCol)
{
}

void IdentifierNode::takeTokenSpan(CodeGenContext& context)
{
    file = context.getModuleName().get();
    if (const SrcRange* r = context.tokenSpan(value.get())) {
        line = r->line;  column = r->column;  endLine = r->endLine;  endColumn = r->endColumn;
    }
}

// KR-532: the node `const<X>`. It sits where `X` was written, so a diagnostic about the argument points at it.
SharedIdentifier makeConstTypeArg(CodeGenContext& context, SharedIdentifier of)
{
    auto id = std::make_shared<IdentifierNode>(context, std::make_shared<std::string>("const"), std::make_shared<StringList>(), of);
    id->genericArgs = std::make_shared<IdentifierList>();
    id->genericArgs->push_back(of);
    id->nTypeArgs = 1;
    if (of) { id->line = of->line; id->column = of->column; id->endLine = of->endLine; id->endColumn = of->endColumn; id->file = of->file; }
    return id;
}

// KR-395: `this.name` in a `shared fn`. The grammar built the hidden local's name for `this`; a member reads the object
// instead, as it does in every method, and the handle is kept beside it for the one case that wants it.
void MemberAccessNode::splitSharedThis(CodeGenContext& context)
{
    auto* id = dynamic_cast<IdentifierNode*>(expression.get());
    if (!id || !id->thisHandle) return;
    auto obj = std::make_shared<ThisAccessNode>(context);
    obj->line = id->line; obj->column = id->column; obj->endLine = id->endLine; obj->endColumn = id->endColumn;
    handleThis = expression;
    objectThis = obj;
    expression = obj;
    context.sharedThisMembers.push_back(this);
}
