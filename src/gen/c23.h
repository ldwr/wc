#ifndef WC_GEN_C23_H
#define WC_GEN_C23_H

#include "core/arena.h"
#include "core/common.h"
#include "ir/wir.h"

typedef struct WcC23Options {
    bool emit_line_directives;
    bool emit_test_runner;
} WcC23Options;

// Emit a complete, standalone C23 translation unit from a verified WIR module.
void wc_c23_emit(const WcWirModule *mod, WcC23Options opts, WcBuf *out);

// Compile generated C23 source to a native executable using the system C compiler.
// `opt_level` is 0, 1, 2, or 3 (clamped to [0, 3]).
// `std_include_dir` should point to the directory containing `w_runtime.h`.
// Returns true on success (exit code 0).
bool wc_c23_compile_exe(const char *c_source_path, const char *exe_out_path,
                        const char *std_include_dir, int opt_level);

#endif // WC_GEN_C23_H
