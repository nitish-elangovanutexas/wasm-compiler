cmake_minimum_required(VERSION 3.22)
project(wc LANGUAGES C CXX) # C: LLVM's package files probe with it.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(WC_LLVM "Build the native backend (needs LLVM 18)" ON)
option(WC_WERROR "Treat warnings as errors" OFF)
option(WC_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
option(WC_FUZZ "Build the libFuzzer targets (needs Clang; implies WC_SANITIZE)" OFF)
if(WC_FUZZ)
  set(WC_SANITIZE ON)
endif()

# Warnings and instrumentation shared by every target except the native runtime,
# which is linked into user programs and so must not need sanitizer libraries.
add_library(wc_warnings INTERFACE)
target_compile_options(wc_warnings INTERFACE
  -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Wimplicit-fallthrough
  $<$<BOOL:${WC_WERROR}>:-Werror>)
# SPEC.md section 7: every float operation is rounded on its own.
target_compile_options(wc_warnings INTERFACE -ffp-contract=off)

add_library(wc_flags INTERFACE)
target_link_libraries(wc_flags INTERFACE wc_warnings)
if(WC_SANITIZE)
  target_compile_options(wc_flags INTERFACE
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
  target_link_options(wc_flags INTERFACE -fsanitize=address,undefined)
endif()
if(WC_FUZZ)
  target_compile_options(wc_flags INTERFACE -fsanitize=fuzzer-no-link)
endif()
if(EMSCRIPTEN)
  # The parser and interpreter use exceptions, which Emscripten drops by default.
  target_compile_options(wc_flags INTERFACE -fwasm-exceptions)
  target_link_options(wc_flags INTERFACE -fwasm-exceptions)
endif()

# The core library: no LLVM and no operating-system dependency, so that it can
# later be built with Emscripten.
add_library(wc_core STATIC
  src/core/ast_printer.cpp
  src/core/checker.cpp
  src/core/diagnostic.cpp
  src/core/frontend.cpp
  src/core/interp.cpp
  src/core/verifier.cpp
  src/core/pipeline.cpp
  src/core/lower.cpp
  src/core/licm.cpp
  src/core/ir.cpp
  src/core/inline.cpp
  src/core/dominators.cpp
  src/core/dce.cpp
  src/core/bce.cpp
  src/core/callgraph.cpp
  src/core/frames.cpp
  src/core/promote.cpp
  src/core/cse.cpp
  src/core/constfold.cpp
  src/core/lexer.cpp
  src/core/parser.cpp
  src/core/source.cpp
  src/runtime/shared.cpp)
target_include_directories(wc_core PUBLIC src)
target_link_libraries(wc_core PUBLIC wc_flags)

# The WebAssembly backend. Like the core, it needs no LLVM.
add_library(wc_wasm STATIC
  src/wasm/emit.cpp
  src/wasm/encode.cpp
  src/wasm/text.cpp)
target_link_libraries(wc_wasm PUBLIC wc_core)

# What the browser playground shows about a program.
add_library(wc_playground STATIC src/web/playground.cpp)
target_link_libraries(wc_playground PUBLIC wc_wasm)

# The playground: `emcmake cmake -S . -B build-web -DWC_LLVM=OFF`, then build
# the `site` target; serve build-web/site.
if(EMSCRIPTEN)
  add_executable(compiler src/web/exports.cpp)
  target_link_libraries(compiler PRIVATE wc_playground)
  target_link_options(compiler PRIVATE
    --no-entry
    -sMODULARIZE=1 -sEXPORT_ES6=1 -sENVIRONMENT=worker,node
    -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=8MB
    -sEXPORTED_RUNTIME_METHODS=ccall,HEAPU8
    -sEXPORTED_FUNCTIONS=_wc_compile,_wc_module,_wc_module_size,_wc_interpret)
  file(GLOB_RECURSE site_files CONFIGURE_DEPENDS RELATIVE ${CMAKE_SOURCE_DIR}/web
       web/*.html web/*.css web/*.js web/*.svg web/*.json web/*.wc)
  set(copies "")
  foreach(f ${site_files})
    add_custom_command(OUTPUT ${CMAKE_BINARY_DIR}/site/${f}
      COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/web/${f}
              ${CMAKE_BINARY_DIR}/site/${f}
      DEPENDS ${CMAKE_SOURCE_DIR}/web/${f})
    list(APPEND copies ${CMAKE_BINARY_DIR}/site/${f})
  endforeach()
  set_target_properties(compiler PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/site)
  add_custom_target(site ALL DEPENDS compiler ${copies})
  return()
endif()

# Random programs for differential testing.
add_library(wc_gen STATIC src/gen/generator.cpp)
target_include_directories(wc_gen PUBLIC src)
target_link_libraries(wc_gen PRIVATE wc_flags)

find_package(Threads REQUIRED)
add_executable(wcc tools/wcc.cpp)
target_link_libraries(wcc PRIVATE wc_wasm)

if(WC_LLVM)
  # LLVM only accepts an exact major.minor request, so check the major here.
  find_package(LLVM REQUIRED CONFIG HINTS /usr/lib/llvm-18)
  if(NOT LLVM_VERSION_MAJOR EQUAL 18)
    message(FATAL_ERROR "LLVM 18 is required, found ${LLVM_PACKAGE_VERSION}")
  endif()

  # Linked into compiled programs: always optimised, never instrumented.
  add_library(wc_runtime STATIC src/runtime/native.cpp src/runtime/shared.cpp)
  target_include_directories(wc_runtime PRIVATE src)
  target_link_libraries(wc_runtime PRIVATE wc_warnings)
  target_compile_options(wc_runtime PRIVATE -O2)

  add_library(wc_llvm STATIC src/llvm/backend.cpp)
  target_include_directories(wc_llvm SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
  separate_arguments(llvm_definitions NATIVE_COMMAND ${LLVM_DEFINITIONS})
  target_compile_definitions(wc_llvm PRIVATE ${llvm_definitions}
    WC_LINKER="${CMAKE_CXX_COMPILER}"
    WC_RUNTIME_LIBRARY="$<TARGET_FILE:wc_runtime>")
  target_link_libraries(wc_llvm PUBLIC wc_core PRIVATE LLVM)
  add_dependencies(wc_llvm wc_runtime)

  target_link_libraries(wcc PRIVATE wc_llvm)
  target_compile_definitions(wcc PRIVATE WC_HAVE_LLVM)

endif()

add_executable(wc_difftest tools/difftest.cpp)
target_link_libraries(wc_difftest PRIVATE wc_gen wc_wasm Threads::Threads)
target_compile_definitions(wc_difftest PRIVATE
  WC_WASM_HOST="${CMAKE_SOURCE_DIR}/tools/wasm_host.mjs")
if(WC_LLVM)
  target_link_libraries(wc_difftest PRIVATE wc_llvm)
  target_compile_definitions(wc_difftest PRIVATE WC_HAVE_LLVM)
endif()

if(WC_FUZZ)
  add_executable(fuzz_frontend fuzz/fuzz_frontend.cpp)
  target_link_libraries(fuzz_frontend PRIVATE wc_core)
  target_link_options(fuzz_frontend PRIVATE -fsanitize=fuzzer)
endif()

enable_testing()

add_executable(wc_unit_tests
  tests/unit/main.cpp
  tests/unit/format_test.cpp
  tests/unit/frontend_test.cpp
  tests/unit/interp_test.cpp
  tests/unit/ir_test.cpp
  tests/unit/generator_test.cpp
  tests/unit/playground_test.cpp)
target_link_libraries(wc_unit_tests PRIVATE wc_playground wc_gen)
add_test(NAME unit COMMAND wc_unit_tests)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
foreach(suite tokens ast diag run ir)
  add_test(NAME golden-${suite}
    COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/run_golden.py
            --wcc $<TARGET_FILE:wcc> --suite ${suite})
endforeach()

if(WC_LLVM)
  # Every sample program, compiled: each pass alone, none, all, and LLVM -O2.
  foreach(passes none inline promote constfold cse licm bce frames dce all)
    add_test(NAME native-${passes}
      COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/run_golden.py
              --wcc $<TARGET_FILE:wcc> --suite native --passes ${passes})
  endforeach()
  # A short differential run; see CLAUDE.md for long ones.
  add_test(NAME differential
    COMMAND wc_difftest --seed 1 --count 60 --full --target native
            --keep ${CMAKE_BINARY_DIR})
  add_test(NAME native-llvm-O2
    COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/run_golden.py
            --wcc $<TARGET_FILE:wcc> --suite native --llvm-O2)
endif()

# WebAssembly tests need Node to run modules and wabt to check them.
option(WC_REQUIRE_WASM_TOOLS "Fail if the Wasm tests cannot be set up" OFF)
find_program(WC_NODE NAMES node nodejs)
find_program(WC_WASM_VALIDATE wasm-validate)
find_program(WC_WAT2WASM wat2wasm)
find_program(WC_WASM_STRIP wasm-strip)
if(WC_NODE AND WC_WASM_VALIDATE AND WC_WAT2WASM AND WC_WASM_STRIP)
  foreach(passes none inline promote constfold cse licm bce frames dce all)
    add_test(NAME wasm-${passes}
      COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/run_golden.py
              --wcc $<TARGET_FILE:wcc> --suite wasm --passes ${passes}
              --node ${WC_NODE} --wasm-validate ${WC_WASM_VALIDATE})
  endforeach()
  # The text printer, against wabt's assembler.
  add_test(NAME wat
    COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/tests/run_golden.py
            --wcc $<TARGET_FILE:wcc> --suite wat
            --wat2wasm ${WC_WAT2WASM} --wasm-strip ${WC_WASM_STRIP})
  add_test(NAME differential-wasm
    COMMAND wc_difftest --seed 1 --count 200 --full --target wasm
            --node ${WC_NODE} --validate ${WC_WASM_VALIDATE}
            --keep ${CMAKE_BINARY_DIR})
  add_executable(wc_format_dump tests/wasm/format_dump.cpp)
  target_link_libraries(wc_format_dump PRIVATE wc_core)
  add_test(NAME format-js
    COMMAND sh -c "'$<TARGET_FILE:wc_format_dump>' 200000 | \
'${WC_NODE}' '${CMAKE_SOURCE_DIR}/tests/wasm/format_check.mjs'")
elseif(WC_REQUIRE_WASM_TOOLS)
  message(FATAL_ERROR "Wasm tests need node, wasm-validate, wat2wasm and wasm-strip")
else()
  message(STATUS "Wasm tests skipped: they need node and wabt")
endif()
