#ifndef WC_PARSE_PARSER_H
#define WC_PARSE_PARSER_H

#include "core/arena.h"
#include "diag/diag.h"
#include "ast/ast.h"
#include "lex/lexer.h"

typedef struct WcParser {
    WcArena *arena;
    WcDiagEngine *diags;
    const WcToken *tokens;
    usize token_count;
    usize pos;
    u32 file_id;
    bool allow_struct_lit;
    WcStr current_symbol;
} WcParser;

WcModule *wc_parse_file(WcArena *arena, const WcSourceFile *file, WcDiagEngine *diags);

#endif // WC_PARSE_PARSER_H
