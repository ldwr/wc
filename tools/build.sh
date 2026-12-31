#!/usr/bin/env sh
set -eu

cmake -B build -S .
cmake --build build
