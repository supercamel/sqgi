/* Scalar replacement of bounded private object graphs. */
#ifndef SQJIT_LOCAL_GRAPH_H
#define SQJIT_LOCAL_GRAPH_H
#include "sqpcheader.h"
#include <vector>
struct SQFunctionProto;
SQInteger sqjit_graph_lengths_match(SQSharedState *ss, SQInteger flags);
class SQJitLocalGraphPlan {
public:
    bool Build(SQFunctionProto *, const std::vector<SQInteger> &incoming = {}, SQObjectPtr *entry = nullptr,
        bool indexed_cells = false);
    SQFunctionProto *Lowered() const;
    std::vector<SQInteger> temporary_writes;
    bool string_length = false;
    bool array_length = false;
    bool table_setdelegate = false;
private:
    SQObjectPtr lowered;
};
#endif
