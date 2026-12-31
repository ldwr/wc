$ErrorActionPreference = "Stop"

cmake -B build -S .
cmake --build build
