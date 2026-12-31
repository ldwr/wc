#ifndef WC_LEX_LEXER_H
#define WC_LEX_LEXER_H

#include "core/common.h"
#include "diag/diag.h"
#include "lex/token.h"

#define WC_LEXER_MAX_INTERP_DEPTH 32

typedef struct WcLexer {
    u32 file_id;
    const char *src;
    usize len;
    usize pos;
    WcDiagEngine *diags;

    // Interpolation nesting stack: each active string interpolation tracks its open brace count.
    u32 interp_brace_depth[WC_LEXER_MAX_INTERP_DEPTH];
    u32 interp_depth;
} WcLexer;

typedef struct WcTokenList {
    WcToken *data;
    usize len;
    usize cap;
} WcTokenList;

void wc_lexer_init(WcLexer *lex, const WcSourceFile *file, WcDiagEngine *diags);
WcToken wc_lexer_next(WcLexer *lex);
WcTokenList wc_lexer_tokenize_all(const WcSourceFile *file, WcDiagEngine *diags);
void wc_token_list_free(WcTokenList *list);

#endif // WC_LEX_LEXER_H
