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
