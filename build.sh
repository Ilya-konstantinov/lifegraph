#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"

if [[ -z "${CLANG_INCLUDE:-}" ]]; then
    python3 scripts/fetch-headers.py
fi
header=.deps/nlohmann/json.hpp
if [[ ! -f $header ]]; then
    mkdir -p .deps/nlohmann
    curl -fsSL https://raw.githubusercontent.com/nlohmann/json/v3.11.3/single_include/nlohmann/json.hpp -o "$header.tmp"
    echo "9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6  $header.tmp" | sha256sum -c -
    mv "$header.tmp" "$header"
fi

options=("-DLIFEGRAPH_CORE:STRING=${LIFEGRAPH_CORE:-AUTO}")
for variable in LIBCLANG LLVM_CONFIG CLANG_CPP_INCLUDE LLVM_INCLUDE LIBCLANG_CPP LIBLLVM; do
    if [[ -n "${!variable:-}" ]]; then
        type=FILEPATH
        if [[ $variable == *_INCLUDE ]]; then type=PATH; fi
        options+=("-D$variable:$type=${!variable}")
    else
        options+=("-U$variable")
    fi
done
cmake -S . -B build/cmake "${options[@]}" \
    -DCMAKE_CXX_COMPILER="${CXX:-clang++}" \
    -DCMAKE_RUNTIME_OUTPUT_DIRECTORY="$PWD/build" \
    -DCLANG_INCLUDE:PATH="${CLANG_INCLUDE:-$PWD/.deps}" \
    -DJSON_INCLUDE:PATH="$PWD/.deps" \
    -DBUILD_TESTING=ON
cmake --build build/cmake --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-6}"
