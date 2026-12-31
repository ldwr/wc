## W compiler

Source code for the official compiler of the programming language W.

W is a multi-paradigm systems language designed for high performance and elegance.

## Build

Requires a C23 compiler (GCC 16+ / Clang) and CMake 4.0+ (Ninja is auto-detected if available).

```sh
# Windows (PowerShell):
.\tools\build.ps1
.\tools\build.ps1 -Config Release -Test
.\tools\build.ps1 -Clean -Config Debug -Test

# Linux / macOS:
chmod +x tools/build.sh
./tools/build.sh
./tools/build.sh --release --test
./tools/build.sh --clean --debug --test
```

## Usage

```sh
wc run   <file.w>                  # compile and run natively
wc build <file.w> [-o out] [--release]
wc test  <file.w>                  # run inline `test "..."` blocks
wc check <file.w> [--format=json]  # type & ownership check
wc fmt   <file.w> [--write|--check]
wc query <index|symbol|slice|inspect|impact> <file.w> ...
wc serve                           # persistent LSP + wc/agent JSON-RPC server
```
