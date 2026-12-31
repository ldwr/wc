#ifndef WC_CORE_FS_H
#define WC_CORE_FS_H

#include "core/common.h"

// Reads an entire file into a heap-allocated, null-terminated buffer.
// Caller owns *out_data (free with free()). Returns false on error.
bool wc_read_file(const char *path, char **out_data, usize *out_len);

// Writes bytes to a file (creating or overwriting). Returns false on error.
bool wc_write_file(const char *path, const void *data, usize len);

#endif // WC_CORE_FS_H
