cmake_minimum_required(VERSION 4.0)

project(wc VERSION 1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_executable(wc src/main.c)