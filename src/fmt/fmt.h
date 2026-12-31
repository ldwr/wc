#ifndef WC_FMT_FMT_H
#define WC_FMT_FMT_H

#include "core/arena.h"
#include "ast/ast.h"

// Format a parsed W module into canonical W source code (4-space indent, deterministic style).
void wc_fmt_module(const WcModule *mod, WcBuf *out);

#endif // WC_FMT_FMT_H
