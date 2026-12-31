#include "core/fs.h"

bool wc_read_file(const char *path, char **out_data, usize *out_len) {
    FILE *f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long size = ftell(f);
    if (size < 0) {
        fclose(f);
        return false;
    }
    rewind(f);

    usize len = (usize)size;
    char *buf = (char *)malloc(len + 1);
    if (buf == nullptr) {
        fclose(f);
        WC_PANIC("out of memory reading file");
    }
    if (len > 0) {
        usize got = fread(buf, 1, len, f);
        if (got != len) {
            free(buf);
            fclose(f);
            return false;
        }
    }
    buf[len] = '\0';
    fclose(f);

    *out_data = buf;
    if (out_len != nullptr) {
        *out_len = len;
    }
    return true;
}

bool wc_write_file(const char *path, const void *data, usize len) {
    FILE *f = fopen(path, "wb");
    if (f == nullptr) {
        return false;
    }
    if (len > 0) {
        usize wrote = fwrite(data, 1, len, f);
        if (wrote != len) {
            fclose(f);
            return false;
        }
    }
    return fclose(f) == 0;
}
