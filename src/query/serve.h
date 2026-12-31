#ifndef WC_QUERY_SERVE_H
#define WC_QUERY_SERVE_H

#include "core/arena.h"
#include "core/common.h"

// Runs the persistent Compiler-as-a-Service JSON-RPC 2.0 server (`wc serve`) over stdio.
// Supports both LSP `Content-Length` framing and newline-delimited JSON-RPC lines.
int wc_serve_stdio(void);

// Processes a single JSON-RPC 2.0 request line and writes the JSON-RPC response into `out`.
// Exposed for deterministic in-process unit testing of the protocol.
typedef struct WcServeState WcServeState;
WcServeState *wc_serve_state_new(void);
void wc_serve_state_free(WcServeState *st);
bool wc_serve_handle_request(WcServeState *st, WcStr request_json, WcBuf *out_response);

#endif // WC_QUERY_SERVE_H
