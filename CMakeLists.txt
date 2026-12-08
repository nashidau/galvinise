
cmake_minimum_required(VERSION 3.16)

# set the project name and version
project(Galvinise VERSION 0.2 LANGUAGES C)


# This standard is a decade old. Let us make it a requirement
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED True)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra)

include(FindPkgConfig)
pkg_check_modules(TALLOC REQUIRED talloc)
pkg_check_modules(CHECK check)

# First match wins: newest Lua first, unversioned "lua" as a last resort.
pkg_search_module(LUA REQUIRED lua5.5 lua-5.5 lua5.4 lua-5.4 lua5.3 lua-5.3 lua)

include_directories(${TALLOC_INCLUDEDIR} ${CHECK_INCLUDEDIR} ${LUA_INCLUDEDIR})

enable_testing()

configure_file(config.h.in config.h)
add_subdirectory(src)

