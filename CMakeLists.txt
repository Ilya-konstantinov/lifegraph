cmake_minimum_required(VERSION 3.20)
project(Lifegraph LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# The launcher fetches pinned headers. Direct CMake builds can use local
# installations and never access the network.
find_path(CLANG_INCLUDE clang-c/Index.h HINTS ENV CLANG_INCLUDE "${PROJECT_SOURCE_DIR}/.deps" REQUIRED)
find_path(JSON_INCLUDE nlohmann/json.hpp HINTS "${PROJECT_SOURCE_DIR}/.deps" REQUIRED)
if(NOT LIBCLANG)
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -print-file-name=libclang.so
        OUTPUT_VARIABLE compiler_libclang OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(EXISTS "${compiler_libclang}")
        set(LIBCLANG "${compiler_libclang}" CACHE FILEPATH "Path to libclang")
    else()
        find_library(LIBCLANG NAMES clang REQUIRED)
    endif()
endif()
if(NOT EXISTS "${LIBCLANG}")
    message(FATAL_ERROR "Set LIBCLANG to the full path of libclang.so")
endif()
add_library(Clang::C UNKNOWN IMPORTED)
set_target_properties(Clang::C PROPERTIES
    IMPORTED_LOCATION "${LIBCLANG}"
    INTERFACE_INCLUDE_DIRECTORIES "${CLANG_INCLUDE}")

function(lifegraph_library name)
    add_library(${name} STATIC ${ARGN})
    target_include_directories(${name} PUBLIC include)
    target_compile_options(${name} PRIVATE -Wall -Wextra)
endfunction()

lifegraph_library(frontend
    src/frontend/clang.cpp
    src/frontend/fields.cpp
)
target_link_libraries(frontend PUBLIC Clang::C)
lifegraph_library(analysis
    src/analysis/constructors.cpp
    src/analysis/dependencies.cpp
    src/analysis/extract.cpp
    src/analysis/flow.cpp
    src/analysis/plan.cpp
    src/analysis/queue.cpp
    src/analysis/repair.cpp
)
target_link_libraries(analysis PUBLIC frontend)
lifegraph_library(project
    src/project/client_flow.cpp
    src/project/events.cpp
    src/project/expressions.cpp
    src/project/facts.cpp
    src/project/field_escape.cpp
    src/project/guarded.cpp
    src/project/hold_paths.cpp
    src/project/index.cpp
    src/project/memory_ir.cpp
    src/project/owner_flow.cpp
    src/project/param_flow.cpp
    src/project/promote.cpp
    src/project/regions.cpp
    src/project/returned_buffers.cpp
    src/project/returned_clients.cpp
    src/project/spawn.cpp
    src/project/worker.cpp
)
target_link_libraries(project PUBLIC analysis)
add_executable(lifegraph src/main.cpp)
target_link_libraries(lifegraph PRIVATE project)

lifegraph_library(ownership_graph
    src/graph/analysis.cpp
    src/graph/rewrite.cpp
    src/graph/reclamation.cpp
    src/graph/retention.cpp
)
lifegraph_library(graph_report
    src/graph/report.cpp
    src/graph/parameters.cpp
    src/graph/copy_audit.cpp
    src/graph/field_audit.cpp
    src/graph/manual.cpp
)
target_include_directories(graph_report SYSTEM PUBLIC "${JSON_INCLUDE}")
target_link_libraries(graph_report PUBLIC ownership_graph)

lifegraph_library(protocol src/graph/protocol.cpp)
add_executable(lifegraph-protocol src/protocol_main.cpp)
target_include_directories(lifegraph-protocol SYSTEM PRIVATE "${JSON_INCLUDE}")
target_link_libraries(lifegraph-protocol PRIVATE protocol)

lifegraph_library(selection src/core/selection.cpp)

lifegraph_library(core
    src/core/analysis.cpp
    src/core/field_plan.cpp
    src/core/joint.cpp
    src/core/count_analysis.cpp
    src/core/domain.cpp
    src/core/liveness.cpp
    src/core/execution.cpp
    src/core/execute_calls.cpp
    src/core/execute_fields.cpp
    src/core/execute_heap.cpp
    src/core/execute_owners.cpp
    src/core/finalization.cpp
    src/core/lifecycle.cpp
    src/core/release_plan.cpp
    src/core/edit_replay.cpp
    src/core/snapshot.cpp
    src/core/link.cpp
    src/core/placement.cpp
)
target_include_directories(core SYSTEM PUBLIC "${JSON_INCLUDE}")
target_link_libraries(core PUBLIC selection ownership_graph)
include(scripts/ClangTooling.cmake)
if(TARGET Clang::Tooling)
    lifegraph_library(core_frontend
        src/core/frontend.cpp
        src/core/lower_slots.cpp
        src/core/lower_standard.cpp
        src/core/lower_construct.cpp
        src/core/lower_allocate.cpp
        src/core/lower_lifetime.cpp
        src/core/lower_expressions.cpp
        src/core/lower_handles.cpp
        src/core/lower_scalar.cpp
        src/core/lower_calls.cpp
        src/core/lower_block.cpp
        src/core/lower_control.cpp
        src/core/fields.cpp
        src/core/parameters.cpp
        src/core/copy_audit.cpp
        src/core/copy_ranges.cpp
        src/core/range_copy.cpp
        src/core/copy_scope.cpp
        src/core/type_observations.cpp
        src/core/field_audit.cpp
        src/core/manual.cpp
        src/core/constructors.cpp
        src/core/count_cfg.cpp
        src/core/shutdown.cpp
    )
    target_include_directories(core_frontend SYSTEM PRIVATE "${JSON_INCLUDE}")
    target_link_libraries(core_frontend PRIVATE Clang::Tooling)
    add_executable(lifegraph-core
        src/core_main.cpp
        src/app/run.cpp
        src/app/report.cpp
        src/app/count_report.cpp
        src/app/copy_review.cpp
    )
    target_compile_options(lifegraph-core PRIVATE -Wall -Wextra)
    target_link_libraries(lifegraph-core PRIVATE core core_frontend graph_report protocol)
endif()
# A previous build may have left an executable in the runtime directory.
file(GENERATE OUTPUT "${PROJECT_BINARY_DIR}/core-enabled" CONTENT "$<TARGET_EXISTS:lifegraph-core>\n")

lifegraph_library(memory
    src/memory/interpreter.cpp
    src/memory/optimizer.cpp
    src/memory/transfer.cpp
)
target_include_directories(memory SYSTEM PUBLIC "${JSON_INCLUDE}")
target_link_libraries(memory PRIVATE selection)
add_executable(memory-analysis src/memory_main.cpp)
target_link_libraries(memory-analysis PRIVATE memory)

include(CTest)
if(BUILD_TESTING)
    find_package(Threads REQUIRED)
    function(native_test name source)
        add_executable(${name} ${source})
        # The regression fixtures use assert() even in release builds.
        target_compile_options(${name} PRIVATE -UNDEBUG)
        if(ARGN)
            target_link_libraries(${name} PRIVATE ${ARGN})
        endif()
        add_test(NAME ${name} COMMAND ${name})
    endfunction()

    native_test(test-graph tests/graph.cpp ownership_graph)
    native_test(test-retention tests/retention.cpp ownership_graph)
    native_test(test-reclamation tests/reclamation.cpp ownership_graph)
    native_test(test-protocol tests/protocol.cpp protocol)
    native_test(test-selection tests/selection.cpp selection)
    native_test(test-core tests/core.cpp core)
    native_test(test-count-exhaustive tests/count_exhaustive.cpp core)
    native_test(test-liveness tests/liveness.cpp core)
    native_test(test-domain tests/domain.cpp core)
    native_test(test-placement tests/placement.cpp core)
    native_test(test-plan tests/plan.cpp analysis)
    native_test(test-repair tests/repair.cpp analysis)
    native_test(test-memory-opt tests/memory_opt.cpp memory)
    native_test(test-staged tests/staged.cpp)
    native_test(delayed tests/delayed.cpp Threads::Threads)
    native_test(by_value examples/by_value.cpp)
endif()
