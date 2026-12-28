# Discover the C++ Clang and LLVM interfaces separately from libclang's C API.
# Split installations (including Nix) may use four different prefixes.
set(LIFEGRAPH_CORE AUTO CACHE STRING "Build the LibTooling core (AUTO, ON or OFF)")
set_property(CACHE LIFEGRAPH_CORE PROPERTY STRINGS AUTO ON OFF)
if(LIFEGRAPH_CORE STREQUAL "OFF")
    return()
elseif(NOT LIFEGRAPH_CORE MATCHES "^(AUTO|ON)$")
    message(FATAL_ERROR "LIFEGRAPH_CORE must be AUTO, ON or OFF")
endif()

find_program(LLVM_CONFIG NAMES llvm-config HINTS "${PROJECT_SOURCE_DIR}/.deps/llvm-dev/bin")
if(LLVM_CONFIG)
    execute_process(COMMAND "${LLVM_CONFIG}" --includedir
        OUTPUT_VARIABLE llvm_headers OUTPUT_STRIP_TRAILING_WHITESPACE)
    execute_process(COMMAND "${LLVM_CONFIG}" --libdir
        OUTPUT_VARIABLE llvm_libdir OUTPUT_STRIP_TRAILING_WHITESPACE)
endif()
get_filename_component(clang_libdir "${LIBCLANG}" DIRECTORY)
find_path(CLANG_CPP_INCLUDE clang/Tooling/Tooling.h
    HINTS "${PROJECT_SOURCE_DIR}/.deps/clang-dev/include" "${llvm_headers}" "${CLANG_INCLUDE}")
find_path(LLVM_INCLUDE llvm/Config/llvm-config.h
    HINTS "${llvm_headers}" "${PROJECT_SOURCE_DIR}/.deps/llvm-dev/include")
find_library(LIBCLANG_CPP NAMES clang-cpp HINTS "${clang_libdir}" "${llvm_libdir}")
find_library(LIBLLVM NAMES LLVM HINTS "${llvm_libdir}" "${clang_libdir}")

# Mixing the two header versions can compile but produce an incompatible AST layout.
function(header_version header macro out)
    if(EXISTS "${header}")
        file(STRINGS "${header}" line REGEX "^#define ${macro} ")
        string(REGEX MATCH "[0-9]+[.][0-9]+[.][0-9]+" version "${line}")
        set(${out} "${version}" PARENT_SCOPE)
    endif()
endfunction()
header_version("${CLANG_CPP_INCLUDE}/clang/Basic/Version.inc" CLANG_VERSION_STRING clang_version)
header_version("${LLVM_INCLUDE}/llvm/Config/llvm-config.h" LLVM_VERSION_STRING llvm_version)

if(clang_version AND clang_version VERSION_EQUAL llvm_version
   AND EXISTS "${CLANG_CPP_INCLUDE}/clang/Tooling/Tooling.h"
   AND EXISTS "${LLVM_INCLUDE}/llvm/Config/llvm-config.h"
   AND EXISTS "${LIBCLANG_CPP}" AND EXISTS "${LIBLLVM}")
    add_library(Clang::Tooling INTERFACE IMPORTED)
    set_target_properties(Clang::Tooling PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${CLANG_CPP_INCLUDE};${LLVM_INCLUDE}"
        INTERFACE_LINK_LIBRARIES "${LIBCLANG_CPP};${LIBLLVM}")
    message(STATUS "LibTooling ${clang_version} core enabled (${LIBCLANG_CPP})")
elseif(LIFEGRAPH_CORE STREQUAL "ON")
    message(FATAL_ERROR
        "The core requires matching LLVM and Clang C++ development files. "
        "Set LLVM_CONFIG or specify CLANG_CPP_INCLUDE, LLVM_INCLUDE, LIBCLANG_CPP and LIBLLVM.")
else()
    message(STATUS "Matching LibTooling development files unavailable. Building legacy tools only.")
endif()
