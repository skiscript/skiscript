cmake_minimum_required(VERSION 3.10)
project(ski LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Threads REQUIRED)

option(SKI_SANITIZE "Build with AddressSanitizer and UBSan" OFF)
option(SKI_TSAN "Build with ThreadSanitizer" OFF)
option(SKI_BUILD_FUZZERS "Build libFuzzer targets (Clang only)" OFF)
option(SKI_SIMD "Enable runtime AVX2 tensor kernels" ON)
option(SKI_ENABLE_NIGHTLY "Register long-running nightly soak tests" OFF)
option(SKI_VM_ONLY "Build without the AST reference backend" OFF)
if(WIN32 AND CMAKE_VERSION VERSION_GREATER_EQUAL "3.21")
  option(SKI_COPY_RUNTIME_DLLS
    "Copy dependent runtime DLLs next to the built executable" ON)
else()
  set(SKI_COPY_RUNTIME_DLLS OFF)
endif()

# ---------------------------------------------------------------------------
# Build profiles
#
# SKI_PROFILE picks defaults for the capability switches below; an explicit
# -DSKI_ENABLE_<feature>=ON/OFF always wins.  Profiles only change which
# parts of the std / network / compute surface are built, never language
# semantics.  The internal `kernel` layer is not a profile.
# ---------------------------------------------------------------------------
set(SKI_PROFILE "full" CACHE STRING
  "Build profile: embed (minimal runtime), app (application) or full")
set_property(CACHE SKI_PROFILE PROPERTY STRINGS embed app full)
if(NOT SKI_PROFILE MATCHES "^(embed|app|full)$")
  message(FATAL_ERROR
    "SKI_PROFILE must be embed, app or full (got '${SKI_PROFILE}')")
endif()

# Declares an option with a per-profile default unless it is already set
# (an explicit -D value is a cache entry and wins).
function(ski_profile_option name embed_default app_default full_default doc)
  if(DEFINED ${name})
    return()
  endif()
  if(SKI_PROFILE STREQUAL "embed")
    set(_ski_default ${embed_default})
  elseif(SKI_PROFILE STREQUAL "app")
    set(_ski_default ${app_default})
  else()
    set(_ski_default ${full_default})
  endif()
  set(${name} ${_ski_default} CACHE BOOL "${doc}")
endfunction()

# Capability switches consumed by the std manifest and the runtime.
ski_profile_option(SKI_ENABLE_NET OFF ON ON
  "Enable networking (sockets, addresses, resolver)")
ski_profile_option(SKI_ENABLE_HTTP OFF ON ON
  "Enable the HTTP client")
ski_profile_option(SKI_ENABLE_HTTP_SERVER OFF ON ON
  "Enable the HTTP server stack")
ski_profile_option(SKI_ENABLE_WEBSOCKET OFF ON ON
  "Enable WebSocket support")
ski_profile_option(SKI_ENABLE_THREADS OFF ON ON
  "Enable threading, workers and channels")
ski_profile_option(SKI_ENABLE_PROCESS OFF ON ON
  "Enable subprocesses and IPC")
ski_profile_option(SKI_ENABLE_TENSOR OFF OFF ON
  "Enable tensor, array, linalg, nn and grad")
ski_profile_option(SKI_ENABLE_CACHE OFF OFF ON
  "Enable std.cache (Redis / Valkey client)")
ski_profile_option(SKI_ENABLE_KV OFF ON ON
  "Enable std.kv")

# Existing switches seeded from the profile.
ski_profile_option(SKI_ENABLE_TLS OFF OFF ON
  "Enable TLS support (requires OpenSSL)")
ski_profile_option(SKI_ENABLE_HTTP2 OFF OFF ON
  "Enable the HTTP/2 backend (requires nghttp2)")
ski_profile_option(SKI_ENABLE_FFI OFF OFF ON
  "Enable the optional std.ffi module (requires libffi)")
ski_profile_option(SKI_ENABLE_SQLITE OFF ON ON
  "Enable the optional std.db SQLite driver")
ski_profile_option(SKI_ENABLE_POSTGRES OFF OFF ON
  "Enable the optional std.db PostgreSQL driver when libpq is available")
ski_profile_option(SKI_ENABLE_MYSQL OFF OFF ON
  "Enable the optional std.db MySQL/MariaDB driver when a client is available")
ski_profile_option(SKI_ENABLE_ROCKSDB OFF OFF ON
  "Enable the optional RocksDB backend for std.kv")
ski_profile_option(SKI_ENABLE_LEVELDB OFF OFF ON
  "Enable the optional LevelDB backend for std.kv")

# A capability may not be enabled without its transport.
if(SKI_ENABLE_HTTP AND NOT SKI_ENABLE_NET)
  message(FATAL_ERROR "SKI_ENABLE_HTTP requires SKI_ENABLE_NET")
endif()
if(SKI_ENABLE_HTTP_SERVER AND NOT SKI_ENABLE_HTTP)
  message(FATAL_ERROR "SKI_ENABLE_HTTP_SERVER requires SKI_ENABLE_HTTP")
endif()
if(SKI_ENABLE_WEBSOCKET AND NOT SKI_ENABLE_HTTP)
  message(FATAL_ERROR "SKI_ENABLE_WEBSOCKET requires SKI_ENABLE_HTTP")
endif()
if(SKI_ENABLE_TLS AND NOT SKI_ENABLE_NET)
  message(FATAL_ERROR "SKI_ENABLE_TLS requires SKI_ENABLE_NET")
endif()
if(SKI_ENABLE_HTTP2 AND NOT SKI_ENABLE_HTTP)
  message(FATAL_ERROR "SKI_ENABLE_HTTP2 requires SKI_ENABLE_HTTP")
endif()

# Feature macros for code gated on a capability.  Existing options (TLS,
# FFI, DB drivers, ...) keep their own target-level definitions.
set(SKI_FEATURE_DEFINITIONS)
foreach(_ski_feature
        NET HTTP HTTP_SERVER WEBSOCKET THREADS PROCESS TENSOR CACHE KV)
  if(SKI_ENABLE_${_ski_feature})
    list(APPEND SKI_FEATURE_DEFINITIONS SKI_ENABLE_${_ski_feature}=1)
  endif()
endforeach()
if(SKI_FEATURE_DEFINITIONS)
  if(COMMAND add_compile_definitions)
    add_compile_definitions(${SKI_FEATURE_DEFINITIONS})
  else()
    foreach(_ski_definition IN LISTS SKI_FEATURE_DEFINITIONS)
      add_definitions(-D${_ski_definition})
    endforeach()
  endif()
endif()

message(STATUS "Ski profile: ${SKI_PROFILE}")
foreach(_ski_feature
        NET HTTP HTTP_SERVER WEBSOCKET THREADS PROCESS TENSOR CACHE KV)
  message(STATUS "  ${_ski_feature}: ${SKI_ENABLE_${_ski_feature}}")
endforeach()

if(SKI_BUILD_FUZZERS)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "SKI_BUILD_FUZZERS requires Clang")
  endif()
  if(SKI_SANITIZE OR SKI_TSAN)
    message(FATAL_ERROR
      "SKI_BUILD_FUZZERS cannot be combined with SKI_SANITIZE/SKI_TSAN")
  endif()
  add_compile_options(
    -fsanitize=fuzzer-no-link,address,undefined
    -fno-omit-frame-pointer
    -g)
  set(CMAKE_EXE_LINKER_FLAGS
      "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=address,undefined")
endif()

# The JIT backend emits x86-64 on x86 and A64 on AArch64.  Default it on
# for 64-bit x86 Linux and Windows; other targets keep it opt-in.
set(SKI_JIT_SUPPORTED OFF)
if(CMAKE_SIZEOF_VOID_P EQUAL 8 AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64|x64|aarch64|arm64|ARM64)$")
  set(SKI_JIT_SUPPORTED ON)
endif()
if(SKI_JIT_SUPPORTED AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32))
  set(SKI_JIT_DEFAULT ON)
else()
  set(SKI_JIT_DEFAULT OFF)
endif()
option(SKI_ENABLE_JIT "Enable the experimental asmjit-backed JIT"
       ${SKI_JIT_DEFAULT})
if(SKI_ENABLE_JIT AND NOT SKI_JIT_SUPPORTED)
  message(FATAL_ERROR
    "SKI_ENABLE_JIT requires a 64-bit x86 or AArch64 target; "
    "got ${CMAKE_SYSTEM_PROCESSOR} (${CMAKE_SYSTEM_NAME})")
endif()

option(SKI_BUILD_MYSQL_PLUGIN
  "Build the example MySQL native module when client headers are available" OFF)
option(SKI_BUILD_OPENBLAS_PLUGIN
  "Build the optional OpenBLAS/LAPACK tensor backend plugin" OFF)

option(SKI_USE_MIMALLOC "Use mimalloc for C++ allocations (Windows/Linux)" OFF)
if(SKI_VM_ONLY)
  add_compile_definitions(SKI_VM_ONLY=1)
endif()
if(SKI_SANITIZE)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    # GCC 15 UBSan misreports thread-local bool loads as null derefs;
    # keep ASan for memory errors and the remaining UBSan checks.
    set(SKI_SANITIZE_FLAGS
        "-fsanitize=address,undefined -fno-sanitize=null -fno-omit-frame-pointer")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${SKI_SANITIZE_FLAGS}")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${SKI_SANITIZE_FLAGS}")
    set(CMAKE_EXE_LINKER_FLAGS
        "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=address,undefined")
    set(CMAKE_SHARED_LINKER_FLAGS
        "${CMAKE_SHARED_LINKER_FLAGS} -fsanitize=address,undefined")
  else()
    message(FATAL_ERROR "SKI_SANITIZE requires GCC or Clang")
  endif()
endif()

if(SKI_TSAN)
  if(SKI_SANITIZE)
    message(FATAL_ERROR "SKI_TSAN cannot be combined with SKI_SANITIZE")
  endif()
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(SKI_TSAN_FLAGS "-fsanitize=thread -fno-omit-frame-pointer")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${SKI_TSAN_FLAGS}")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${SKI_TSAN_FLAGS}")
    set(CMAKE_EXE_LINKER_FLAGS
        "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=thread")
    set(CMAKE_SHARED_LINKER_FLAGS
        "${CMAKE_SHARED_LINKER_FLAGS} -fsanitize=thread")
  else()
    message(FATAL_ERROR "SKI_TSAN requires GCC or Clang")
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

find_package(BISON REQUIRED)
find_package(FLEX REQUIRED)

BISON_TARGET(MyParser src/interpreter/parser.y
  ${CMAKE_CURRENT_BINARY_DIR}/parser.cpp)
FLEX_TARGET(MyScanner src/interpreter/tokens.l
  ${CMAKE_CURRENT_BINARY_DIR}/tokens.cpp)
ADD_FLEX_BISON_DEPENDENCY(MyScanner MyParser)

find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
  pkg_check_modules(LIBUV QUIET IMPORTED_TARGET libuv)
endif()
if(TARGET PkgConfig::LIBUV)
  set(SKI_LIBUV_TARGET PkgConfig::LIBUV)
else()
  find_path(LIBUV_INCLUDE_DIR uv.h)
  find_library(LIBUV_LIBRARY NAMES uv libuv)
  if(LIBUV_INCLUDE_DIR AND LIBUV_LIBRARY)
    add_library(ski_libuv UNKNOWN IMPORTED)
    set_target_properties(ski_libuv PROPERTIES
      IMPORTED_LOCATION "${LIBUV_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${LIBUV_INCLUDE_DIR}"
    )
    set(SKI_LIBUV_TARGET ski_libuv)
  endif()
endif()
if(NOT SKI_LIBUV_TARGET)
  message(FATAL_ERROR "libuv not found; install libuv development files")
endif()

# UV_TCP_REUSEPORT was added in libuv 1.49.  reuse_port needs a kernel that
# load-balances SO_REUSEPORT listeners: Linux and FreeBSD 12+.  Probe the
# headers we actually build against there, and keep every other platform
# (macOS does not balance, Windows has no reuse_port) on the dispatch
# strategy (thread/process pool request distribution).  When the flag is
# missing the code degrades to dispatch as well.
include(CheckCXXSourceCompiles)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR
   CMAKE_SYSTEM_NAME STREQUAL "FreeBSD")
  if(TARGET PkgConfig::LIBUV)
    set(_SKI_UV_INCLUDE_DIRS ${LIBUV_INCLUDE_DIRS})
  else()
    set(_SKI_UV_INCLUDE_DIRS ${LIBUV_INCLUDE_DIR})
  endif()
  set(CMAKE_REQUIRED_INCLUDES ${_SKI_UV_INCLUDE_DIRS})
  check_cxx_source_compiles("
    #include <uv.h>
    int main() {
      unsigned int flags = 0;
      flags |= UV_TCP_REUSEPORT;
      return (int)flags;
    }
  " SKI_UV_HAS_REUSE_PORT)
  unset(CMAKE_REQUIRED_INCLUDES)
  unset(_SKI_UV_INCLUDE_DIRS)
else()
  set(SKI_UV_HAS_REUSE_PORT 0)
endif()
if(SKI_UV_HAS_REUSE_PORT)
  add_compile_definitions(SKI_HAS_REUSE_PORT=1)
  message(STATUS "libuv UV_TCP_REUSEPORT: available")
else()
  add_compile_definitions(SKI_HAS_REUSE_PORT=0)
  message(STATUS
    "libuv UV_TCP_REUSEPORT: unavailable; servers use the dispatch strategy")
endif()

if(PKG_CONFIG_FOUND)
  pkg_check_modules(PCRE2 QUIET IMPORTED_TARGET libpcre2-8)
endif()
if(TARGET PkgConfig::PCRE2)
  set(SKI_PCRE2_TARGET PkgConfig::PCRE2)
else()
  find_path(PCRE2_INCLUDE_DIR pcre2.h)
  find_library(PCRE2_LIBRARY NAMES pcre2-8 libpcre2-8)
  if(PCRE2_INCLUDE_DIR AND PCRE2_LIBRARY)
    add_library(ski_pcre2 UNKNOWN IMPORTED)
    set_target_properties(ski_pcre2 PROPERTIES
      IMPORTED_LOCATION "${PCRE2_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${PCRE2_INCLUDE_DIR}"
    )
    set(SKI_PCRE2_TARGET ski_pcre2)
  endif()
endif()
if(NOT SKI_PCRE2_TARGET)
  message(FATAL_ERROR
    "PCRE2 8-bit not found; install libpcre2-dev or the pcre2 package")
endif()

find_package(Boost CONFIG QUIET COMPONENTS context)
if(NOT Boost_FOUND)
  find_package(Boost REQUIRED COMPONENTS context)
endif()

add_library(ski_llhttp STATIC
  third_party/llhttp/src/llhttp.c
  third_party/llhttp/src/api.c
  third_party/llhttp/src/http.c
)
target_include_directories(ski_llhttp PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/llhttp/include
)
set_target_properties(ski_llhttp PROPERTIES
  C_STANDARD 99
  C_STANDARD_REQUIRED ON
  POSITION_INDEPENDENT_CODE ON
)

add_library(ski_argon2 STATIC
  third_party/argon2/src/argon2.c
  third_party/argon2/src/core.c
  third_party/argon2/src/encoding.c
  third_party/argon2/src/ref.c
  third_party/argon2/src/blake2/blake2b.c
)
target_include_directories(ski_argon2 PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/argon2/include
)
target_include_directories(ski_argon2 PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/argon2/src
)
target_compile_definitions(ski_argon2 PRIVATE ARGON2_NO_THREADS=1)
set_target_properties(ski_argon2 PROPERTIES
  C_STANDARD 99
  C_STANDARD_REQUIRED ON
  POSITION_INDEPENDENT_CODE ON
)

add_library(ski_utf8proc STATIC
  third_party/utf8proc/utf8proc.c
)
target_include_directories(ski_utf8proc PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/utf8proc
)
target_compile_definitions(ski_utf8proc PUBLIC UTF8PROC_STATIC=1)
set_target_properties(ski_utf8proc PROPERTIES
  C_STANDARD 99
  C_STANDARD_REQUIRED ON
  POSITION_INDEPENDENT_CODE ON
)

set(SKI_EMBEDDED_DIR ${CMAKE_CURRENT_BINARY_DIR}/embedded)

set(SKI_PLATFORM_SOURCES
  src/platform/dynamic_library.cpp
  src/platform/runtime_state.cpp
  src/platform/startup_profile.cpp
)
if(WIN32)
  list(APPEND SKI_PLATFORM_SOURCES src/platform/platform_win.cpp)
else()
  list(APPEND SKI_PLATFORM_SOURCES src/platform/platform_posix.cpp)
endif()
add_library(ski_platform STATIC ${SKI_PLATFORM_SOURCES})
set_target_properties(ski_platform PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ski_platform PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
)
if(WIN32)
  target_compile_definitions(ski_platform PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
  )
  if(MINGW)
    # Ensure C99 printf length modifiers such as %lld work with MinGW.
    target_compile_definitions(ski_platform PRIVATE
      __USE_MINGW_ANSI_STDIO=1
    )
  endif()
endif()

if(CMAKE_DL_LIBS)
  target_link_libraries(ski_platform PUBLIC ${CMAKE_DL_LIBS})
endif()

add_library(ski_runtime STATIC
  src/runtime/valuetype.cpp
  src/runtime/tensor.cpp
  src/runtime/tensor_core.cpp
  src/runtime/tensor_op.cpp
  src/runtime/tensor_plugin.cpp
  src/runtime/tensor_ops.cpp
  src/runtime/tensor_kernels.cpp
  src/runtime/tensor_simd.cpp
  src/runtime/tensor_linalg.cpp
  src/runtime/list_grow.cpp
  src/runtime/string_grow.cpp
  src/runtime/value_ops.cpp
  src/runtime/dict.cpp
  src/runtime/structtype.cpp
  src/runtime/symbol.cpp
  src/runtime/cycle.cpp
  src/runtime/refvalue.cpp
  src/runtime/serialization.cpp
  src/runtime/typeinfo.cpp
  src/runtime/type_descriptor.cpp
  src/runtime/json.cpp
  src/runtime/format.cpp
  src/runtime/encoding.cpp
  src/runtime/unicode.cpp
  src/runtime/unicode_ident.cpp
  src/runtime/stdio_stream.cpp
  src/runtime/runtime_context.cpp
  src/runtime/runtime_error.cpp
  src/runtime/binding_registry.cpp
  src/runtime/sha256.cpp
)
set_target_properties(ski_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(SKI_SIMD)
  target_compile_definitions(ski_runtime PRIVATE SKI_SIMD=1)
else()
  target_compile_definitions(ski_runtime PRIVATE SKI_SIMD=0)
endif()
target_include_directories(ski_runtime PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
)
target_include_directories(ski_runtime PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime/data
)
target_link_libraries(ski_runtime PUBLIC
  ski_platform
  ski_utf8proc
)

# Bytecode representation, disassembly and verification.  This target must
# stay free of AST/evaluator dependencies so serialization or a future AOT
# tool can link it without the interpreter.
add_library(ski_bytecode STATIC
  src/interpreter/bytecode.cpp
  src/interpreter/verifier.cpp
)
set_target_properties(ski_bytecode PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ski_bytecode PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(ski_bytecode PUBLIC ski_runtime)

# Value/symbol/index mutation helpers and the scope/symbol tables.  These
# operate on runtime values only and must stay free of AST/evaluator
# dependencies so the VM executor can link them independently.
add_library(ski_value_runtime STATIC
  src/interpreter/value_runtime.cpp
  src/runtime/builtin_methods.cpp
  src/interpreter/scopestack.cpp
  src/interpreter/eval_context.cpp
  src/interpreter/control_runtime.cpp
  src/interpreter/vm_eval_runtime.cpp
  src/interpreter/gc.cpp
  src/interpreter/gc_roots.cpp
  src/interpreter/diagnostics.cpp
  src/interpreter/diag_collect.cpp
  src/interpreter/import_runtime.cpp
)
set_target_properties(ski_value_runtime PROPERTIES
  POSITION_INDEPENDENT_CODE ON)
target_include_directories(ski_value_runtime PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(ski_value_runtime PUBLIC ski_runtime)

# Optional JIT backend.  asmjit is pinned under third_party/asmjit so the
# experimental JIT always builds against the API version it was written for.
# A system asmjit (>= 1.11) is used as a fallback if the vendored copy is
# absent.  See docs/roadmap.md.
if(SKI_ENABLE_JIT)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/asmjit/CMakeLists.txt")
    set(ASMJIT_STATIC ON)
    set(ASMJIT_TEST OFF)
    set(ASMJIT_NO_INSTALL ON)
    set(ASMJIT_NO_NATVIS ON)
    add_subdirectory(third_party/asmjit EXCLUDE_FROM_ALL)
    set(SKI_ASMJIT_SOURCE "vendored asmjit")
  else()
    find_package(asmjit CONFIG REQUIRED)
    set(SKI_ASMJIT_SOURCE "system asmjit")
  endif()
  if(NOT TARGET asmjit::asmjit)
    message(FATAL_ERROR "asmjit found but asmjit::asmjit is missing")
  endif()

  add_library(ski_jit STATIC
    src/jit/jit.cpp
    src/jit/jit_helpers.cpp
  )
  set_target_properties(ski_jit PROPERTIES POSITION_INDEPENDENT_CODE ON)
  target_include_directories(ski_jit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jit
  )
  target_link_libraries(ski_jit
    PUBLIC
      ski_bytecode
      ski_value_runtime
      ski_runtime
      ski_platform
    PRIVATE
      asmjit::asmjit
  )
  message(STATUS "JIT enabled (${SKI_ASMJIT_SOURCE})")
endif()

# Bytecode executor.  Fiber/package/struct/pattern services and the evaluator
# call path are installed through vm_host.h by the interpreter, so this target
# links only bytecode/value runtime.
add_library(ski_vm STATIC
  src/interpreter/vm.cpp
  src/interpreter/vm_exec_jump.cpp
  src/interpreter/vm_exec_ops.cpp
  src/interpreter/vm_exec_values.cpp
  src/interpreter/vm_exec_symbols.cpp
  src/interpreter/vm_exec_calls.cpp
  src/interpreter/vm_exec_stack.cpp
  src/interpreter/vm_exec_run.cpp
  src/interpreter/vm_exec_binary.cpp
  src/interpreter/vm_exec_params.cpp
  src/interpreter/vm_exec_slots.cpp
  src/interpreter/vm_exec_frames.cpp
  src/interpreter/vm_config.cpp
  src/interpreter/vm_stats.cpp
  src/interpreter/vm_helpers.cpp
  src/interpreter/vm_frame.cpp
  src/interpreter/vm_gc_roots.cpp
  src/interpreter/vm_slots.cpp
  src/interpreter/vm_host.cpp
)
set_target_properties(ski_vm PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ski_vm PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(ski_vm PUBLIC
  ski_bytecode
  ski_value_runtime
  ski_runtime
)
if(SKI_ENABLE_JIT)
  target_link_libraries(ski_vm PUBLIC ski_jit)
  target_compile_definitions(ski_vm PRIVATE SKI_ENABLE_JIT=1)
endif()

add_library(ski_interpreter STATIC
  ${BISON_MyParser_OUTPUTS}
  ${FLEX_MyScanner_OUTPUTS}
  src/interpreter/analysis_mode.cpp
  src/interpreter/ast.cpp
  src/interpreter/decorators.cpp
  src/interpreter/macros.cpp
  src/interpreter/user_macros.cpp
  src/interpreter/user_macros_types.cpp
  src/interpreter/user_macros_clone.cpp
  src/interpreter/user_macros_collect.cpp
  src/interpreter/user_macros_expand.cpp
  src/interpreter/user_macros_state.cpp
  src/interpreter/compiler.cpp
  src/interpreter/compiler_optimize.cpp
  src/interpreter/ast_analysis.cpp
  src/interpreter/formatter.cpp
  src/interpreter/static_type.cpp
  src/interpreter/typecheck_state.cpp
  src/interpreter/typecheck_types.cpp
  src/interpreter/typecheck_type_match.cpp
  src/interpreter/typecheck_protocol.cpp
  src/interpreter/typecheck_key_contract.cpp
  src/interpreter/type_text_parser.cpp
  src/interpreter/typecheck_builtins.cpp
  src/interpreter/typecheck_builtins_runtime.cpp
  src/interpreter/typecheck_builtins_container.cpp
  src/interpreter/typecheck_builtins_misc.cpp
  src/interpreter/typecheck_builtin_types.cpp
  src/interpreter/typecheck.cpp
  src/interpreter/typecheck_stmt.cpp
  src/interpreter/typecheck_infer.cpp
  src/interpreter/typecheck_decl.cpp
  src/interpreter/typecheck_literal.cpp
  src/interpreter/typecheck_expr_helpers.cpp
  src/interpreter/typecheck_range.cpp
  src/interpreter/typecheck_call.cpp
  src/interpreter/typecheck_expr.cpp
  src/interpreter/typecheck_env.cpp
  src/interpreter/typecheck_generic_methods.cpp
  src/interpreter/typecheck_pattern.cpp
  src/interpreter/typecheck_func.cpp
  src/interpreter/typecheck_param_infer.cpp
  src/interpreter/typecheck_ops.cpp
  src/interpreter/typecheck_ns.cpp
  src/interpreter/typecheck_types_methods.cpp
  src/interpreter/typecheck_assign.cpp
  src/interpreter/typecheck_generic.cpp
  src/interpreter/typecheck_mode.cpp
  src/interpreter/typecheck_narrow.cpp
  src/interpreter/typecheck_facts.cpp
  src/interpreter/typecheck_compound.cpp
  src/interpreter/typecheck_fields.cpp
  src/interpreter/defer_validation.cpp
  src/interpreter/label_analysis.cpp
  src/interpreter/label_validation.cpp
  src/interpreter/compiler_analysis.cpp
  src/interpreter/vm_bridge.cpp
  src/interpreter/thread_transfer_serialize.cpp
  src/interpreter/thread_transfer_codec.cpp
  src/interpreter/error_report.cpp
  src/interpreter/eval.cpp
  src/interpreter/eval_control.cpp
  src/interpreter/eval_call.cpp
  src/interpreter/eval_assign.cpp
  src/interpreter/package.cpp
  src/interpreter/package_eval.cpp
  src/interpreter/embedded_includes.cpp
  src/interpreter/package_external.cpp
  src/interpreter/package_path.cpp
  src/interpreter/package_manifest.cpp
  src/interpreter/package_resolver.cpp
  src/interpreter/package_std.cpp
  src/interpreter/builtin_registry.cpp
  src/interpreter/std_layers.cpp
  src/interpreter/script_eval.cpp
  src/interpreter/modfile.cpp
  src/interpreter/native_artifact.cpp
  src/interpreter/std_namespace.cpp
  src/interpreter/pattern.cpp
  src/interpreter/structeval.cpp
  src/interpreter/fiber.cpp
  src/interpreter/generator.cpp
  src/interpreter/async_support.cpp
  src/interpreter/native_async.cpp
  src/interpreter/task.cpp
  src/interpreter/completion_index.cpp
  src/interpreter/event_loop.cpp
  src/interpreter/file_lock.cpp
  src/interpreter/repl.cpp
  src/interpreter/repl_ui.cpp
  src/interpreter/source_encoding.cpp
  src/interpreter/iter.cpp
)
set_target_properties(ski_interpreter PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ski_interpreter PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
  ${SKI_EMBEDDED_DIR}
)
target_link_libraries(ski_interpreter PUBLIC
  ski_vm
  ski_bytecode
  ski_value_runtime
  ski_runtime
  ${SKI_LIBUV_TARGET}
  Boost::context
)
if(SKI_ENABLE_JIT)
  target_compile_definitions(ski_interpreter PRIVATE SKI_ENABLE_JIT=1)
endif()
add_dependencies(ski_interpreter ski_embedded_sources)

add_library(ski_builtins STATIC
  src/builtins/builtins.cpp
  src/builtins/builtin_enum.cpp
  src/builtins/builtins_script.cpp
  src/builtins/builtins_math.cpp
  src/builtins/builtins_ordering.cpp
  src/builtins/builtins_list.cpp
  src/builtins/builtins_dict.cpp
  src/builtins/builtins_string.cpp
  src/builtins/builtins_convert.cpp
  src/builtins/builtins_file.cpp
  src/builtins/builtins_text.cpp
  src/builtins/builtins_bytes.cpp
  src/builtins/builtins_fn.cpp
  src/builtins/builtins_meta.cpp
  src/builtins/builtins_deque.cpp
  src/builtins/builtins_heap.cpp
  src/builtins/builtins_set.cpp
  src/builtins/compress_builtin.cpp
  src/builtins/compression.cpp
  src/builtins/cookie.cpp
  src/builtins/crypto_builtin.cpp
  src/builtins/env_builtin.cpp
  src/builtins/os_info_builtin.cpp
  src/builtins/error.cpp
  src/builtins/log.cpp
  src/builtins/builders.cpp
  src/builtins/filetype.cpp
  src/builtins/fs_extra.cpp
  src/builtins/fs_watch.cpp
  src/builtins/kv_rocks.cpp
  src/builtins/kv_leveldb.cpp
  src/builtins/io.cpp
  src/builtins/password.cpp
  src/builtins/process_builtin.cpp
  src/builtins/process_spawn.cpp
  src/builtins/process_io.cpp
  src/builtins/ipc_shared.cpp
  src/builtins/random_builtin.cpp
  src/builtins/regex_builtin.cpp
  src/builtins/result.cpp
  src/builtins/time_builtin.cpp
  src/builtins/thread_channel.cpp
  src/builtins/thread_mutex.cpp
  src/builtins/thread_endpoint.cpp
  src/builtins/thread_message.cpp
  src/builtins/thread_spawn.cpp
  src/builtins/thread_pool.cpp
  src/builtins/thread_cycle.cpp
  src/builtins/worker_pool.cpp
  src/builtins/ffi/ffi_bindgen.cpp
)
if(SKI_ENABLE_NET)
  target_sources(ski_builtins PRIVATE
    src/builtins/net.cpp
    src/builtins/net_address.cpp
    src/builtins/net_udp.cpp
    src/builtins/net_tcp.cpp
    src/builtins/net_tcp_async.cpp
    src/builtins/net_registry.cpp
  )
endif()
if(SKI_ENABLE_HTTP)
  target_sources(ski_builtins PRIVATE
    src/builtins/http.cpp
    src/builtins/http_server_bridge.cpp
    src/builtins/http_dispatch.cpp
    src/builtins/http_url.cpp
    src/builtins/http_header.cpp
    src/builtins/http_cookie.cpp
    src/builtins/http_async.cpp
    src/builtins/http_body.cpp
    src/builtins/http_response.cpp
    src/builtins/http_capabilities.cpp
    src/builtins/http_enum.cpp
    src/builtins/http_message.cpp
    src/builtins/http1_message.cpp
    src/builtins/http1_client_util.cpp
    src/builtins/http1_client_sync.cpp
    src/builtins/http1_client_async.cpp
    src/builtins/http1_server_io.cpp
    src/builtins/http1_server_host.cpp
    src/builtins/http1_pool.cpp
    src/builtins/http_multipart.cpp
    src/builtins/http_server.cpp
    src/builtins/http_server_unified.cpp
    src/builtins/http_server_threads.cpp
    src/builtins/http_server_processes.cpp
    src/builtins/http_client.cpp
    src/builtins/http1_parser.cpp
  )
endif()
if(SKI_ENABLE_TENSOR)
  target_sources(ski_builtins PRIVATE
    src/builtins/builtins_tensor.cpp
    src/builtins/builtins_tensor_storage.cpp
    src/builtins/builtins_tensor_ops.cpp
    src/builtins/builtins_tensor_core.cpp
    src/builtins/builtins_linalg.cpp
  )
endif()
if(SKI_ENABLE_WEBSOCKET)
  target_sources(ski_builtins PRIVATE src/builtins/websocket.cpp)
endif()
set_target_properties(ski_builtins PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ski_builtins PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/builtins
  ${CMAKE_CURRENT_SOURCE_DIR}/src/builtins/ffi
  ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(ski_builtins PUBLIC
  ski_interpreter
  ski_runtime
  ski_llhttp
  ski_argon2
  ${SKI_LIBUV_TARGET}
  ${SKI_PCRE2_TARGET}
  Boost::context
  Threads::Threads
)

add_library(ski_engine STATIC
  src/engine/ski_engine.cpp
)
set_target_properties(ski_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ski_engine PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/engine
  ${CMAKE_CURRENT_SOURCE_DIR}/src/builtins
  ${CMAKE_CURRENT_SOURCE_DIR}/src/builtins/ffi
  ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(ski_engine PUBLIC ski_builtins)

if(SKI_BUILD_FUZZERS)
  add_executable(fuzz_http1_parser
    fuzz/fuzz_http1_parser.cpp
    src/builtins/http1_parser.cpp
  )
  target_include_directories(fuzz_http1_parser PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/builtins
  )
  target_link_libraries(fuzz_http1_parser PRIVATE ski_llhttp)
  set_target_properties(fuzz_http1_parser PROPERTIES
    LINK_FLAGS "-fsanitize=fuzzer"
  )

  add_executable(fuzz_type_text_parser fuzz/fuzz_type_text_parser.cpp)
  target_link_libraries(fuzz_type_text_parser PRIVATE ski_interpreter)
  set_target_properties(fuzz_type_text_parser PROPERTIES
    LINK_FLAGS "-fsanitize=fuzzer"
  )

  add_executable(fuzz_thread_transfer fuzz/fuzz_thread_transfer.cpp)
  target_link_libraries(fuzz_thread_transfer PRIVATE ski_interpreter)
  set_target_properties(fuzz_thread_transfer PROPERTIES
    LINK_FLAGS "-fsanitize=fuzzer"
  )
endif()

add_executable(${PROJECT_NAME}
  src/app/main.cpp
  src/app/watch.cpp
  src/app/tools/build_tool.cpp
  src/app/tools/format_tool.cpp
  src/app/tools/get_tool.cpp
  src/app/tools/lint_tool.cpp
  src/app/tools/lsp/json_rpc.cpp
  src/app/tools/lsp/lsp_json.cpp
  src/app/tools/lsp/lsp_server.cpp
  src/app/tools/lsp/position.cpp
  src/app/tools/lsp/document_store.cpp
  src/app/tools/lsp/workspace_index.cpp
  src/app/tools/lsp_tool.cpp
  src/app/tools/tool_analysis.cpp
)
target_include_directories(${PROJECT_NAME} PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src/app
  ${CMAKE_CURRENT_SOURCE_DIR}/src/builtins
  ${CMAKE_CURRENT_SOURCE_DIR}/src/builtins/ffi
  ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
  ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(${PROJECT_NAME} PRIVATE ski_builtins)
if(WIN32 AND MINGW)
  # Windows defaults to a 1 MiB main-thread stack, which is exhausted before
  # the interpreter's recursion limit.  Debug frames are large enough that a
  # 1000-level recursion chain needs more than 8 MiB, so reserve 16 MiB and
  # let the interpreter's depth check fire first.
  set_property(TARGET ${PROJECT_NAME} APPEND_STRING PROPERTY
    LINK_FLAGS " -Wl,--stack,16777216")
endif()

if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  # GCC 16.2 at -O3 miscompiles the forced unwind used to destroy unstarted or
  # suspended boost.context fibers: the SEH unwinder crashes in
  # RtlVirtualUnwind2.  The trigger is SLP vectorisation of fiber_entry(), the
  # catch landing pad.  clang 23 at -O3 handles the same source correctly, so
  # this is a GCC codegen defect rather than a lifetime bug in the fiber code.
  # Disable SLP for this translation unit only; the rest of the build and the
  # evaluator/VM hot paths keep -O3.
  set_source_files_properties(
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter/fiber.cpp
    PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:-O3;-fno-tree-slp-vectorize>")
endif()

if(SKI_COPY_RUNTIME_DLLS)
  get_filename_component(SKI_COMPILER_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
  # The MSYS2 runtime and third-party DLLs are not on the default DLL search
  # path, so copy everything the executable needs next to it.  The script
  # skips DLLs that ship with Windows.
  add_custom_command(TARGET ${PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_COMMAND}
      "-DBINARY=$<TARGET_FILE:${PROJECT_NAME}>"
      "-DDESTINATION=$<TARGET_FILE_DIR:${PROJECT_NAME}>"
      "-DEXTRA_DIRS=${SKI_COMPILER_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/copy_windows_dlls.cmake"
    COMMENT "Copying runtime DLLs next to ${PROJECT_NAME}"
    VERBATIM)
endif()

if(SKI_USE_MIMALLOC)
  find_path(MIMALLOC_INCLUDE_DIR mimalloc-new-delete.h)
  # Prefer the static archive; on Windows a shared libstdc++ has its own
  # operator new/delete, which would split allocations between mimalloc and
  # the DLL CRT.
  if(NOT MIMALLOC_LIBRARY)
    set(_ski_library_suffixes "${CMAKE_FIND_LIBRARY_SUFFIXES}")
    set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")
    find_library(MIMALLOC_STATIC_LIBRARY NAMES mimalloc)
    set(CMAKE_FIND_LIBRARY_SUFFIXES "${_ski_library_suffixes}")
    if(MIMALLOC_STATIC_LIBRARY)
      set(MIMALLOC_LIBRARY "${MIMALLOC_STATIC_LIBRARY}")
    else()
      find_library(MIMALLOC_LIBRARY NAMES mimalloc)
    endif()
  endif()
  if(NOT MIMALLOC_INCLUDE_DIR OR NOT MIMALLOC_LIBRARY)
    message(FATAL_ERROR
      "SKI_USE_MIMALLOC requires mimalloc headers and library")
  endif()
  if(WIN32 AND MINGW)
    set_property(TARGET ${PROJECT_NAME} APPEND_STRING PROPERTY
      LINK_FLAGS " -static-libstdc++ -static-libgcc")
  endif()
  target_sources(${PROJECT_NAME} PRIVATE src/platform/mimalloc_override.cpp)
  target_include_directories(${PROJECT_NAME} PRIVATE
    ${MIMALLOC_INCLUDE_DIR})
  target_link_libraries(${PROJECT_NAME} PRIVATE ${MIMALLOC_LIBRARY})
  message(STATUS "Using mimalloc: ${MIMALLOC_LIBRARY}")
endif()

# Embedded Ski standard-library packages.  Each .ski source is turned into
# a C string at build time and imported in memory by package.cpp.
set(SKI_EMBEDDED_SOURCES
  server.ski:kStdServerSource:std_server_source.inc
  cache.ski:kStdCacheSource:std_cache_source.inc
  kv.ski:kStdKvSource:std_kv_source.inc
  metrics.ski:kStdMetricsSource:std_metrics_source.inc
  inplace.ski:kStdInplaceSource:std_inplace_source.inc
  path.ski:kStdPathSource:std_path_source.inc
  dict_key.ski:kStdDictKeySource:std_dict_key_source.inc
  ops.ski:kStdOpsSource:std_ops_source.inc
  traits.ski:kStdTraitsSource:std_traits_source.inc
  ipc.ski:kStdIpcSource:std_ipc_source.inc
  rpc.ski:kStdRpcSource:std_rpc_source.inc
  config.ski:kStdConfigSource:std_config_source.inc
)
if(SKI_ENABLE_TENSOR)
  list(APPEND SKI_EMBEDDED_SOURCES
    array.ski:kStdArraySource:std_array_source.inc
    complex.ski:kStdComplexSource:std_complex_source.inc
    grad.ski:kStdGradSource:std_grad_source.inc
    linalg.ski:kStdLinalgSource:std_linalg_source.inc
    nn.ski:kStdNnSource:std_nn_source.inc
    train.ski:kStdTrainSource:std_train_source.inc
  )
endif()
set(SKI_EMBEDDED_OUTPUTS)
foreach(entry IN LISTS SKI_EMBEDDED_SOURCES)
  string(REPLACE ":" ";" parts "${entry}")
  list(GET parts 0 source_name)
  list(GET parts 1 symbol)
  list(GET parts 2 output_name)
  set(source_path ${CMAKE_CURRENT_SOURCE_DIR}/lib/std/${source_name})
  set(output_path ${SKI_EMBEDDED_DIR}/${output_name})
  add_custom_command(
    OUTPUT ${output_path}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SKI_EMBEDDED_DIR}
    COMMAND ${CMAKE_COMMAND}
      -DINPUT=${source_path}
      -DOUTPUT=${output_path}
      -DSYMBOL=${symbol}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_source.cmake
    DEPENDS
      ${source_path}
      ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_source.cmake
    VERBATIM
  )
  list(APPEND SKI_EMBEDDED_OUTPUTS ${output_path})
endforeach()
add_custom_target(ski_embedded_sources DEPENDS ${SKI_EMBEDDED_OUTPUTS})
add_dependencies(ski_interpreter ski_embedded_sources)
# package.cpp includes the generated .inc files directly; make sure editing a
# lib/std/*.ski source rebuilds the object instead of reusing a stale string.
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter/package.cpp
  APPEND PROPERTY OBJECT_DEPENDS "${SKI_EMBEDDED_OUTPUTS}")

# Private embedded sources are implementation details (not public packages),
# so they are intentionally excluded from check_docs_sync's package list.
set(SKI_PRIVATE_EMBEDDED_SOURCES
  internal/container_adapter.ski:kStdContainerAdapterSource:std_container_adapter_source.inc
  modules.ski:kStdModulesSource:std_modules_source.inc
)
set(SKI_PRIVATE_EMBEDDED_OUTPUTS)
foreach(entry IN LISTS SKI_PRIVATE_EMBEDDED_SOURCES)
  string(REPLACE ":" ";" parts "${entry}")
  list(GET parts 0 source_name)
  list(GET parts 1 symbol)
  list(GET parts 2 output_name)
  set(source_path ${CMAKE_CURRENT_SOURCE_DIR}/lib/std/${source_name})
  set(output_path ${SKI_EMBEDDED_DIR}/${output_name})
  add_custom_command(
    OUTPUT ${output_path}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SKI_EMBEDDED_DIR}
    COMMAND ${CMAKE_COMMAND}
      -DINPUT=${source_path}
      -DOUTPUT=${output_path}
      -DSYMBOL=${symbol}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_source.cmake
    DEPENDS
      ${source_path}
      ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_source.cmake
    VERBATIM
  )
  list(APPEND SKI_PRIVATE_EMBEDDED_OUTPUTS ${output_path})
endforeach()
add_custom_target(ski_private_embedded_sources
  DEPENDS ${SKI_PRIVATE_EMBEDDED_OUTPUTS})
add_dependencies(ski_interpreter ski_private_embedded_sources)
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter/std_namespace.cpp
  APPEND PROPERTY OBJECT_DEPENDS "${SKI_PRIVATE_EMBEDDED_OUTPUTS}")

# Embedded include fragments (not standalone packages).  A package source can
# use include "path" to splice these declarations into its own scope.
set(SKI_INCLUDED_EMBEDDED_SOURCES)
if(SKI_ENABLE_TENSOR)
  list(APPEND SKI_INCLUDED_EMBEDDED_SOURCES
    nn/internal.ski:kStdNnInternalSource:std_nn_internal_source.inc
    nn/layers.ski:kStdNnLayersSource:std_nn_layers_source.inc
    nn/ops.ski:kStdNnOpsSource:std_nn_ops_source.inc
    nn/attention.ski:kStdNnAttentionSource:std_nn_attention_source.inc
    nn/tensor_ops.ski:kStdNnTensorOpsSource:std_nn_tensor_ops_source.inc
    nn/rope.ski:kStdNnRopeSource:std_nn_rope_source.inc
    nn/norm.ski:kStdNnNormSource:std_nn_norm_source.inc
    nn/losses.ski:kStdNnLossesSource:std_nn_losses_source.inc
    nn/activations.ski:kStdNnActivationsSource:std_nn_activations_source.inc
    nn/init.ski:kStdNnInitSource:std_nn_init_source.inc
    nn/conv.ski:kStdNnConvSource:std_nn_conv_source.inc
    nn/state.ski:kStdNnStateSource:std_nn_state_source.inc
    nn/quant.ski:kStdNnQuantSource:std_nn_quant_source.inc
  )
endif()
set(SKI_INCLUDED_EMBEDDED_OUTPUTS)
foreach(entry IN LISTS SKI_INCLUDED_EMBEDDED_SOURCES)
  string(REPLACE ":" ";" parts "${entry}")
  list(GET parts 0 source_name)
  list(GET parts 1 symbol)
  list(GET parts 2 output_name)
  set(source_path ${CMAKE_CURRENT_SOURCE_DIR}/lib/std/${source_name})
  set(output_path ${SKI_EMBEDDED_DIR}/${output_name})
  add_custom_command(
    OUTPUT ${output_path}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SKI_EMBEDDED_DIR}
    COMMAND ${CMAKE_COMMAND}
      -DINPUT=${source_path}
      -DOUTPUT=${output_path}
      -DSYMBOL=${symbol}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_source.cmake
    DEPENDS
      ${source_path}
      ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed_source.cmake
    VERBATIM
  )
  list(APPEND SKI_INCLUDED_EMBEDDED_OUTPUTS ${output_path})
endforeach()
add_custom_target(ski_included_embedded_sources
  DEPENDS ${SKI_INCLUDED_EMBEDDED_OUTPUTS})
add_dependencies(ski_interpreter ski_included_embedded_sources)
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter/embedded_includes.cpp
  APPEND PROPERTY OBJECT_DEPENDS "${SKI_INCLUDED_EMBEDDED_OUTPUTS}")

option(SKI_ENABLE_TLS "Enable TLS support (requires OpenSSL)" ON)
if(SKI_ENABLE_TLS)
  find_package(OpenSSL QUIET)
  if(OpenSSL_FOUND)
    target_sources(ski_builtins PRIVATE src/builtins/tls.cpp)
    target_compile_definitions(ski_builtins PRIVATE SKI_ENABLE_TLS=1)
    target_compile_definitions(ski_interpreter PRIVATE SKI_ENABLE_TLS=1)
    target_link_libraries(ski_builtins PUBLIC
      OpenSSL::SSL
      OpenSSL::Crypto
    )
  else()
    message(STATUS "OpenSSL not found; std.tls is disabled")
  endif()
endif()

option(SKI_ENABLE_COMPRESSION "Enable gzip/deflate/brotli response decompression" ON)
if(SKI_ENABLE_COMPRESSION)
  find_package(ZLIB QUIET)
  if(ZLIB_FOUND)
    target_compile_definitions(ski_builtins PRIVATE SKI_ENABLE_ZLIB=1)
    target_link_libraries(ski_builtins PUBLIC ZLIB::ZLIB)
  else()
    message(STATUS "zlib not found; gzip/deflate decompression is disabled")
  endif()
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(BROTLIDEC QUIET IMPORTED_TARGET libbrotlidec)
  endif()
  if(BROTLIDEC_FOUND)
    target_compile_definitions(ski_builtins PRIVATE SKI_ENABLE_BROTLI=1)
    target_link_libraries(ski_builtins PUBLIC PkgConfig::BROTLIDEC)
  else()
    message(STATUS "brotli decoder not found; br decompression is disabled")
  endif()
endif()

option(SKI_ENABLE_HTTP2 "Enable the HTTP/2 backend (requires nghttp2)" ON)
if(SKI_ENABLE_HTTP2)
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(NGHTTP2 QUIET IMPORTED_TARGET libnghttp2)
  endif()
  if(NGHTTP2_FOUND)
    target_sources(ski_builtins PRIVATE
      src/builtins/http2.cpp
      src/builtins/http2_util.cpp
      src/builtins/http2_api.cpp
      src/builtins/http2_server.cpp
      src/builtins/http2_client.cpp)
    target_compile_definitions(ski_builtins PRIVATE SKI_ENABLE_HTTP2=1)
    target_compile_definitions(ski_interpreter PRIVATE SKI_ENABLE_HTTP2=1)
    target_link_libraries(ski_builtins PUBLIC PkgConfig::NGHTTP2)
  else()
    message(STATUS "nghttp2 not found; HTTP/2 client support is disabled")
  endif()
endif()

option(SKI_ENABLE_FFI "Enable the optional std.ffi module (requires libffi)" ON)
if(SKI_ENABLE_FFI)
  if(PKG_CONFIG_FOUND)
    pkg_check_modules(LIBFFI QUIET IMPORTED_TARGET libffi)
  endif()
  if(LIBFFI_FOUND)
    if(LIBFFI_VERSION VERSION_LESS 3.3)
      message(FATAL_ERROR
        "std.ffi requires libffi >= 3.3 for layout validation; "
        "use -DSKI_ENABLE_FFI=OFF or install a newer libffi")
    endif()
    target_sources(ski_builtins PRIVATE
                   src/builtins/ffi/ffi.cpp
                   src/builtins/ffi/ffi_types.cpp
                   src/builtins/ffi/ffi_value.cpp
                   src/builtins/ffi/ffi_marshal.cpp
                   src/builtins/ffi/ffi_callbacks.cpp
                   src/builtins/ffi/ffi_manifest.cpp
                   src/builtins/ffi/ffi_check.cpp)
    target_compile_definitions(ski_builtins PRIVATE SKI_ENABLE_FFI=1)
    target_compile_definitions(ski_interpreter PRIVATE SKI_ENABLE_FFI=1)
    target_compile_definitions(${PROJECT_NAME} PRIVATE SKI_ENABLE_FFI=1)
    target_link_libraries(ski_builtins PUBLIC PkgConfig::LIBFFI)
  else()
    message(STATUS "libffi not found; std.ffi is disabled")
  endif()
endif()

option(SKI_ENABLE_ROCKSDB
  "Enable the optional std.kv RocksDB backend when the client library is available" ON)
option(SKI_ENABLE_LEVELDB
  "Enable the optional std.kv LevelDB backend when the client library is available" ON)
option(SKI_ENABLE_SQLITE "Enable the optional std.db SQLite driver" ON)
option(SKI_ENABLE_POSTGRES
  "Enable the optional std.db PostgreSQL driver when libpq is available" ON)
option(SKI_ENABLE_MYSQL
  "Enable the optional std.db MySQL/MariaDB driver when a client is available" ON)

if(SKI_ENABLE_ROCKSDB)
  find_path(ROCKSDB_INCLUDE_DIR NAMES rocksdb/db.h)
  find_library(ROCKSDB_LIBRARY NAMES rocksdb)
  if(ROCKSDB_INCLUDE_DIR AND ROCKSDB_LIBRARY)
    target_include_directories(ski_builtins PRIVATE
      ${ROCKSDB_INCLUDE_DIR})
    target_compile_definitions(ski_builtins PRIVATE
      SKI_ENABLE_ROCKSDB=1)
    target_link_libraries(ski_builtins PUBLIC ${ROCKSDB_LIBRARY})
    message(STATUS "RocksDB backend enabled (${ROCKSDB_LIBRARY})")
  else()
    message(STATUS
      "RocksDB not found; std.kv rocksdb backend is disabled")
  endif()
endif()

if(SKI_ENABLE_LEVELDB)
  find_path(LEVELDB_INCLUDE_DIR NAMES leveldb/db.h)
  find_library(LEVELDB_LIBRARY NAMES leveldb)
  if(LEVELDB_INCLUDE_DIR AND LEVELDB_LIBRARY)
    target_include_directories(ski_builtins PRIVATE
      ${LEVELDB_INCLUDE_DIR})
    target_compile_definitions(ski_builtins PRIVATE
      SKI_ENABLE_LEVELDB=1)
    target_link_libraries(ski_builtins PUBLIC ${LEVELDB_LIBRARY})
    message(STATUS "LevelDB backend enabled (${LEVELDB_LIBRARY})")
  else()
    message(STATUS
      "LevelDB not found; std.kv leveldb backend is disabled")
  endif()
endif()

set(SKI_DB_ENABLED OFF)
if(SKI_ENABLE_SQLITE)
  find_path(SQLITE3_INCLUDE_DIR NAMES sqlite3.h)
  find_library(SQLITE3_LIBRARY NAMES sqlite3 libsqlite3)
  if(SQLITE3_INCLUDE_DIR AND SQLITE3_LIBRARY)
    target_sources(ski_builtins PRIVATE src/builtins/db_sqlite.cpp)
    target_include_directories(ski_builtins PRIVATE
      ${SQLITE3_INCLUDE_DIR})
    target_compile_definitions(ski_builtins PRIVATE
      SKI_ENABLE_SQLITE=1)
    target_link_libraries(ski_builtins PUBLIC ${SQLITE3_LIBRARY})
    set(SKI_DB_ENABLED ON)
  else()
    message(STATUS "sqlite3 not found; std.db SQLite driver is disabled")
  endif()
endif()

if(SKI_ENABLE_POSTGRES)
  find_package(PostgreSQL QUIET)
  if(PostgreSQL_FOUND)
    include(CheckCXXSourceCompiles)
    set(CMAKE_REQUIRED_INCLUDES "${PostgreSQL_INCLUDE_DIRS}")
    set(CMAKE_REQUIRED_LIBRARIES "${PostgreSQL_LIBRARIES}")
    check_cxx_source_compiles([[
      #include <libpq-fe.h>
      int main() {
        PQconninfoOption *options = PQconndefaults();
        if (options)
          PQconninfoFree(options);
        return 0;
      }
    ]] SKI_POSTGRES_LINKABLE)
    unset(CMAKE_REQUIRED_INCLUDES)
    unset(CMAKE_REQUIRED_LIBRARIES)
    if(SKI_POSTGRES_LINKABLE)
      target_sources(ski_builtins PRIVATE src/builtins/db_postgres.cpp)
      target_include_directories(ski_builtins PRIVATE
        ${PostgreSQL_INCLUDE_DIRS})
      target_compile_definitions(ski_builtins PRIVATE
        SKI_ENABLE_POSTGRES=1)
      target_link_libraries(ski_builtins PUBLIC
        ${PostgreSQL_LIBRARIES})
      set(SKI_DB_ENABLED ON)
    else()
      message(STATUS
        "PostgreSQL client is not linkable with this toolchain; "
        "std.db PostgreSQL driver is disabled")
    endif()
  else()
    message(STATUS
      "PostgreSQL client not found; std.db PostgreSQL driver is disabled")
  endif()
endif()

if(SKI_ENABLE_MYSQL)
  find_path(MYSQL_INCLUDE_DIR NAMES mysql.h PATH_SUFFIXES mysql mariadb)
  find_library(MYSQL_CLIENT_LIBRARY NAMES mariadb mysqlclient libmysql)
  if(MYSQL_INCLUDE_DIR AND MYSQL_CLIENT_LIBRARY)
    target_sources(ski_builtins PRIVATE src/builtins/db_mysql.cpp)
    target_include_directories(ski_builtins PRIVATE
      ${MYSQL_INCLUDE_DIR})
    target_compile_definitions(ski_builtins PRIVATE
      SKI_ENABLE_MYSQL=1)
    target_link_libraries(ski_builtins PUBLIC
      ${MYSQL_CLIENT_LIBRARY})
    set(SKI_DB_ENABLED ON)
  else()
    message(STATUS
      "MySQL/MariaDB client not found; std.db MySQL driver is disabled")
  endif()
endif()

if(SKI_DB_ENABLED)
  target_sources(ski_builtins PRIVATE src/builtins/db.cpp)
  target_compile_definitions(ski_builtins PRIVATE SKI_ENABLE_DB=1)
  target_compile_definitions(ski_interpreter PRIVATE SKI_ENABLE_DB=1)
endif()

# Optional example native module used to validate the plugin ABI against a
# real C library.  It is never required to build or run Ski itself.
set(SKI_MYSQL_PLUGIN_FOUND OFF)
if(SKI_BUILD_MYSQL_PLUGIN AND UNIX)
  find_path(MYSQL_INCLUDE_DIR NAMES mysql.h PATH_SUFFIXES mysql mariadb)
  find_library(MYSQL_CLIENT_LIBRARY NAMES mysqlclient mariadb libmysql)
  if(MYSQL_INCLUDE_DIR AND MYSQL_CLIENT_LIBRARY)
    add_library(ski_mysql_module SHARED
      examples/mysql/native/mysql_module.cpp
    )
    target_include_directories(ski_mysql_module PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
      ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
      ${MYSQL_INCLUDE_DIR}
    )
    target_link_libraries(ski_mysql_module PRIVATE ${MYSQL_CLIENT_LIBRARY})
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      target_compile_options(ski_mysql_module PRIVATE -Wall -Wextra)
    endif()
    set_target_properties(ski_mysql_module PROPERTIES
      OUTPUT_NAME ski_mysql_module
    )
    set(SKI_MYSQL_PLUGIN_FOUND ON)
    message(STATUS "MySQL example plugin enabled (${MYSQL_CLIENT_LIBRARY})")
  else()
    message(WARNING
      "SKI_BUILD_MYSQL_PLUGIN is ON but MySQL client headers/library "
      "were not found; the example plugin and its test are disabled")
  endif()
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  foreach(ski_target ski_platform ski_runtime ski_bytecode
                       ski_value_runtime ski_interpreter ski_builtins
                       ${PROJECT_NAME})
    target_compile_options(${ski_target} PRIVATE -Wall -Wextra)
  endforeach()
endif()

if(UNIX)
  target_link_libraries(ski_runtime PUBLIC m)
endif()

if(WIN32)
  target_link_libraries(ski_builtins PUBLIC ws2_32 shell32)
endif()

if(APPLE)
  find_library(SKI_CORE_SERVICES_LIBRARY CoreServices REQUIRED)
  find_library(SKI_CORE_FOUNDATION_LIBRARY CoreFoundation REQUIRED)
  target_link_libraries(ski_builtins PUBLIC
    ${SKI_CORE_SERVICES_LIBRARY}
    ${SKI_CORE_FOUNDATION_LIBRARY}
  )
endif()

# Optional OpenBLAS/LAPACK tensor backend.  The plugin is a standalone shared
# library and does not alter the default native CPU path.
if(SKI_BUILD_OPENBLAS_PLUGIN)
  find_path(OPENBLAS_INCLUDE_DIR NAMES cblas.h
    PATH_SUFFIXES openblas64 openblas x86_64-linux-gnu
                  x86_64-linux-gnu/openblas-pthread)
  find_library(OPENBLAS_LIBRARY NAMES openblas openblas64)
  if(NOT OPENBLAS_INCLUDE_DIR OR NOT OPENBLAS_LIBRARY)
    message(FATAL_ERROR
      "SKI_BUILD_OPENBLAS_PLUGIN is ON but OpenBLAS was not found")
  endif()
  add_library(ski_openblas_plugin SHARED
    tests/native/openblas_plugin.cpp)
  target_include_directories(ski_openblas_plugin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${OPENBLAS_INCLUDE_DIR}
  )
  target_link_libraries(ski_openblas_plugin PRIVATE
    ${OPENBLAS_LIBRARY} Threads::Threads)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(ski_openblas_plugin PRIVATE -Wall -Wextra)
  endif()
  message(STATUS "OpenBLAS tensor backend enabled (${OPENBLAS_LIBRARY})")
endif()

include(CTest)
if(BUILD_TESTING)
  # Static native-module example used by the ABI regression tests.  Keep it
  # out of production builds; it is only linked when tests are enabled.
  target_sources(ski_builtins PRIVATE
    tests/native/example_binding.cpp
  )
  target_include_directories(ski_builtins PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/native
  )
  target_compile_definitions(ski_builtins PRIVATE
    SKI_ENABLE_EXAMPLE_MODULE=1
  )

  add_executable(http1_parser_test
    tests/test_http1_parser.cpp
    src/builtins/http1_parser.cpp
  )
  target_link_libraries(http1_parser_test PRIVATE ski_llhttp)
  target_include_directories(http1_parser_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/builtins
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(http1_parser_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME http1_parser_test COMMAND http1_parser_test)
  set_tests_properties(http1_parser_test PROPERTIES LABELS "core")

  add_executable(repl_ui_test
    tests/test_repl_ui.cpp
    src/interpreter/completion_index.cpp
    src/interpreter/repl_ui.cpp
  )
  target_include_directories(repl_ui_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(repl_ui_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME repl_ui_test COMMAND repl_ui_test)
  set_tests_properties(repl_ui_test PROPERTIES LABELS "core")

  add_executable(lexer_test
    tests/test_lexer.cpp
  )
  target_link_libraries(lexer_test PRIVATE ski_interpreter)
  target_include_directories(lexer_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(lexer_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME lexer_test COMMAND lexer_test)
  set_tests_properties(lexer_test PROPERTIES LABELS "core")

  add_executable(static_type_test
    tests/test_static_type.cpp
  )
  target_link_libraries(static_type_test PRIVATE ski_interpreter)
  target_include_directories(static_type_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(static_type_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME static_type_test COMMAND static_type_test)
  set_tests_properties(static_type_test PROPERTIES LABELS "core")

  add_executable(builtin_registry_test
    tests/test_builtin_registry.cpp
  )
  target_link_libraries(builtin_registry_test PRIVATE ski_interpreter)
  target_include_directories(builtin_registry_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(builtin_registry_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME builtin_registry_test COMMAND builtin_registry_test)
  set_tests_properties(builtin_registry_test PROPERTIES LABELS "core")

  add_executable(type_text_parser_test
    tests/test_type_text_parser.cpp
  )
  target_link_libraries(type_text_parser_test PRIVATE ski_interpreter)
  target_include_directories(type_text_parser_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(type_text_parser_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME type_text_parser_test COMMAND type_text_parser_test)
  set_tests_properties(type_text_parser_test PROPERTIES LABELS "core")

  add_executable(bytecode_verifier_test
    tests/test_bytecode_verifier.cpp
  )
  target_link_libraries(bytecode_verifier_test PRIVATE ski_bytecode)
  target_include_directories(bytecode_verifier_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bytecode_verifier_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME bytecode_verifier_test COMMAND bytecode_verifier_test)
  set_tests_properties(bytecode_verifier_test PROPERTIES LABELS "core")

  add_executable(runtime_link_test
    tests/test_runtime_link.cpp
  )
  target_link_libraries(runtime_link_test PRIVATE ski_runtime)
  target_include_directories(runtime_link_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(runtime_link_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME runtime_link_test COMMAND runtime_link_test)
  set_tests_properties(runtime_link_test PROPERTIES LABELS "core")

  add_executable(gc_roots_test
    tests/test_gc_roots.cpp
  )
  target_link_libraries(gc_roots_test PRIVATE ski_value_runtime)
  target_include_directories(gc_roots_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(gc_roots_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME gc_roots_test COMMAND gc_roots_test)
  set_tests_properties(gc_roots_test PROPERTIES LABELS "core")

  add_executable(vm_link_test
    tests/test_vm_link.cpp
  )
  target_link_libraries(vm_link_test PRIVATE ski_vm)
  target_include_directories(vm_link_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/interpreter
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(vm_link_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME vm_link_test COMMAND vm_link_test)
  set_tests_properties(vm_link_test PROPERTIES LABELS "core")

  add_executable(tensor_kernel_test
    tests/test_tensor_kernels.cpp
  )
  target_link_libraries(tensor_kernel_test PRIVATE ski_runtime)
  target_include_directories(tensor_kernel_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
    ${CMAKE_CURRENT_BINARY_DIR}
  )
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(tensor_kernel_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME tensor_kernel_test COMMAND tensor_kernel_test)
  set_tests_properties(tensor_kernel_test PROPERTIES LABELS "core")

  add_executable(engine_c_api_test
    tests/test_engine_c_api.cpp
    tests/test_engine_c_header.c
  )
  target_link_libraries(engine_c_api_test PRIVATE ski_engine)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(engine_c_api_test PRIVATE -Wall -Wextra)
  endif()
  add_test(NAME engine_c_api_test COMMAND engine_c_api_test)
  set_tests_properties(engine_c_api_test PROPERTIES
    LABELS "core"
    ENVIRONMENT "SKI_VM=0"
  )
  add_test(NAME engine_c_api_test_vm COMMAND engine_c_api_test)
  set_tests_properties(engine_c_api_test_vm PROPERTIES
    LABELS "core"
    ENVIRONMENT "SKI_VM=1"
  )

  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    if(SKI_ENABLE_FFI AND LIBFFI_FOUND)
      add_library(ski_ffi_shim SHARED tests/ffi_shim.cpp)
    endif()
    add_library(ski_native_module SHARED tests/native_module.cpp)
    target_include_directories(ski_native_module PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
      ${CMAKE_CURRENT_SOURCE_DIR}/src/platform
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      target_compile_options(ski_native_module PRIVATE -Wall -Wextra)
    endif()
    add_library(ski_tensor_plugin SHARED tests/native/tensor_plugin.cpp)
    target_include_directories(ski_tensor_plugin PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src/runtime
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      target_compile_options(ski_tensor_plugin PRIVATE -Wall -Wextra)
    endif()
    set(SKI_TEST_COMMAND
      ${Python3_EXECUTABLE}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ski.py
      $<TARGET_FILE:${PROJECT_NAME}>
    )
    if(TARGET ski_ffi_shim)
      list(APPEND SKI_TEST_COMMAND $<TARGET_FILE:ski_ffi_shim>)
    endif()
    set(SKI_AST_TEST_ENV "SKI_VM=0")
    if(SKI_SANITIZE)
      list(APPEND SKI_AST_TEST_ENV "SKI_TEST_TIMEOUT=120")
      list(APPEND SKI_AST_TEST_ENV "ASAN_OPTIONS=detect_leaks=0")
      list(APPEND SKI_AST_TEST_ENV "SKI_FIBER_STACK_KB=8192")
      # Sanitizer frames are much larger; keep deep recursion under the
      # process stack limit while still exercising the error path.
      list(APPEND SKI_AST_TEST_ENV "SKI_MAX_CALL_DEPTH=128")
    endif()
    set(SKI_VM_TEST_ENV "SKI_VM=1")
    if(SKI_SANITIZE)
      # Sanitizer frames are much larger; keep deep recursion below the
      # process stack limit while still exercising the VM error path.
      list(APPEND SKI_VM_TEST_ENV "SKI_VM_MAX_DEPTH=128")
      list(APPEND SKI_VM_TEST_ENV "SKI_TEST_TIMEOUT=120")
      # Keep the regular sanitizer run focused on ASan/UBSan; leaks are
      # covered by the LSan shards below.
      list(APPEND SKI_VM_TEST_ENV "ASAN_OPTIONS=detect_leaks=0")
      list(APPEND SKI_VM_TEST_ENV "SKI_FIBER_STACK_KB=8192")
    endif()

    if(SKI_SANITIZE)
      # The Python suite is the dominant sanitizer cost.  Split it into
      # independent module groups so ctest -j can overlap ASan/UBSan/LSan
      # passes instead of running three ~5 minute serial jobs.
      set(SKI_SANITIZE_GROUPS
        "language_core,match_types,meta,modules,decorators"
        "task_methods,collections,diagnostics,task_errors"
        "stdlib_builtins,tensor,paths,route,runtime,assertions,macros"
        "typecheck"
        "lint,fmt,lsp,get")
      # net/io_scripts use probe-then-bind fixed ports; run them in a single
      # LSan shard to avoid cross-process port races while still covering them
      # under ASan + LeakSanitizer.
      set(SKI_LSAN_GROUPS
        "language_core,match_types,meta,modules,decorators"
        "task_methods,collections,diagnostics,task_errors"
        "stdlib_builtins,tensor,paths,route,runtime,assertions,macros"
        "typecheck,lint,fmt,lsp,get,net,io_scripts")
      set(SKI_SANITIZE_SHARD 0)
      foreach(group IN LISTS SKI_SANITIZE_GROUPS)
        math(EXPR SKI_SANITIZE_SHARD "${SKI_SANITIZE_SHARD}+1")
        add_test(NAME ski_tests_shard${SKI_SANITIZE_SHARD}
                 COMMAND ${SKI_TEST_COMMAND})
        set_tests_properties(ski_tests_shard${SKI_SANITIZE_SHARD} PROPERTIES
          ENVIRONMENT
            "${SKI_AST_TEST_ENV};SKI_TEST_ONLY_MODULES=${group}"
          LABELS "core;sanitize-shard"
          TIMEOUT 600
        )
        add_test(NAME ski_vm_tests_shard${SKI_SANITIZE_SHARD}
                 COMMAND ${SKI_TEST_COMMAND})
        set_tests_properties(ski_vm_tests_shard${SKI_SANITIZE_SHARD} PROPERTIES
          ENVIRONMENT
            "${SKI_VM_TEST_ENV};SKI_TEST_ONLY_MODULES=${group}"
          LABELS "core;sanitize-shard"
          TIMEOUT 600
        )
      endforeach()
    else()
      add_test(NAME ski_tests COMMAND ${SKI_TEST_COMMAND})
      add_test(NAME ski_vm_tests COMMAND ${SKI_TEST_COMMAND})
      set_tests_properties(ski_tests PROPERTIES
        ENVIRONMENT "${SKI_AST_TEST_ENV}"
        LABELS "core"
        RUN_SERIAL TRUE
        TIMEOUT 600
      )
      set_tests_properties(ski_vm_tests PROPERTIES
        ENVIRONMENT "${SKI_VM_TEST_ENV}"
        LABELS "core"
        RUN_SERIAL TRUE
        TIMEOUT 600
      )
    endif()
    if(NOT SKI_SANITIZE)
      foreach(tool_module IN ITEMS lint fmt lsp get build)
        if(tool_module STREQUAL "fmt")
          set(tool_test_name format_tests)
        else()
          set(tool_test_name ${tool_module}_tests)
        endif()
        add_test(NAME ${tool_test_name} COMMAND ${SKI_TEST_COMMAND})
        set_tests_properties(${tool_test_name} PROPERTIES
          ENVIRONMENT "SKI_TEST_ONLY_MODULES=${tool_module}"
          LABELS "tools"
          RUN_SERIAL TRUE
          TIMEOUT 600
        )
      endforeach()
    endif()
    if(NOT SKI_SANITIZE)
      add_test(
        NAME vm_differential_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/vm_differential.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(vm_differential_test PROPERTIES
        LABELS "core;differential"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
      if(SKI_ENABLE_JIT)
        add_test(
          NAME jit_smoke_test
          COMMAND ${Python3_EXECUTABLE}
                  ${CMAKE_CURRENT_SOURCE_DIR}/tests/jit_smoke.py
                  --bin $<TARGET_FILE:${PROJECT_NAME}>
        )
        set_tests_properties(jit_smoke_test PROPERTIES
          LABELS "core;jit"
          RUN_SERIAL TRUE
          TIMEOUT 300
        )
        add_test(
          NAME jit_differential_test
          COMMAND ${Python3_EXECUTABLE}
                  ${CMAKE_CURRENT_SOURCE_DIR}/tests/jit_differential.py
                  $<TARGET_FILE:${PROJECT_NAME}>
        )
        set_tests_properties(jit_differential_test PROPERTIES
          LABELS "core;jit"
          RUN_SERIAL TRUE
          TIMEOUT 300
        )
      endif()
      add_test(
        NAME gc_stress_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/gc_stress.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(gc_stress_test PROPERTIES
        LABELS "core"
        TIMEOUT 300
      )
      add_test(
        NAME thread_stress_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/thread_stress.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(thread_stress_test PROPERTIES
        LABELS "core"
        TIMEOUT 300
      )
      add_test(
        NAME worker_vm_stress_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/worker_vm_stress.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(worker_vm_stress_test PROPERTIES
        LABELS "core"
        TIMEOUT 300
      )
      add_test(
        NAME process_memory_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/process_memory.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(process_memory_test PROPERTIES
        LABELS "core"
        TIMEOUT 120
      )
      add_test(
        NAME sys_args_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/sys_args.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(sys_args_test PROPERTIES
        LABELS "core"
        TIMEOUT 120
      )
      add_test(
        NAME fs_helpers_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fs_helpers.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(fs_helpers_test PROPERTIES
        LABELS "core"
        TIMEOUT 120
      )
      add_test(
        NAME watch_mode_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/watch_mode.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(watch_mode_test PROPERTIES
        LABELS "core"
        TIMEOUT 120
      )
      if(TARGET ski_ffi_shim)
        add_test(
          NAME env_ffi_stress_test
          COMMAND ${Python3_EXECUTABLE}
                  ${CMAKE_CURRENT_SOURCE_DIR}/tests/env_ffi_stress.py
                  $<TARGET_FILE:${PROJECT_NAME}>
                  $<TARGET_FILE:ski_ffi_shim>
        )
        set_tests_properties(env_ffi_stress_test PROPERTIES
          LABELS "core"
          TIMEOUT 300
        )
      endif()
      if(SKI_MYSQL_PLUGIN_FOUND)
        add_test(
          NAME mysql_plugin_test
          COMMAND ${Python3_EXECUTABLE}
                  ${CMAKE_CURRENT_SOURCE_DIR}/tests/mysql_plugin.py
                  $<TARGET_FILE:${PROJECT_NAME}>
                  $<TARGET_FILE:ski_mysql_module>
        )
        set_tests_properties(mysql_plugin_test PROPERTIES
          LABELS "plugin"
          TIMEOUT 120
          ENVIRONMENT "SKI_TEST_MYSQL_INCLUDE_DIR=${MYSQL_INCLUDE_DIR}"
        )
      endif()
      add_test(
        NAME http_stress_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/http_stress.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(http_stress_test PROPERTIES
        LABELS "core"
        TIMEOUT 300
      )
      add_test(
        NAME http_drain_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/http_drain.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(http_drain_test PROPERTIES
        LABELS "core"
        TIMEOUT 120
      )
      add_test(
        NAME memory_soak_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/soak_memory.py
                --bin $<TARGET_FILE:${PROJECT_NAME}>
                --mode both
                --rounds 80
                --http-rounds 40
                --http-requests 5
                --max-growth-mb 32
                --check
      )
      set_tests_properties(memory_soak_test PROPERTIES
        LABELS "bench"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
      if(SKI_ENABLE_NIGHTLY)
        add_test(
          NAME nightly_soak_test
          COMMAND ${Python3_EXECUTABLE}
                  ${CMAKE_CURRENT_SOURCE_DIR}/tools/soak_memory.py
                  --bin $<TARGET_FILE:${PROJECT_NAME}>
                  --mode both
                  --rounds 600
                  --http-rounds 300
                  --http-requests 5
                  --max-growth-mb 64
                  --check
        )
        set_tests_properties(nightly_soak_test PROPERTIES
          LABELS "nightly;bench"
          RUN_SERIAL TRUE
          TIMEOUT 3600
        )
        if(TARGET ski_ffi_shim)
          add_test(
            NAME nightly_env_ffi_test
            COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/env_ffi_stress.py
                    $<TARGET_FILE:${PROJECT_NAME}>
                    $<TARGET_FILE:ski_ffi_shim>
          )
          set_tests_properties(nightly_env_ffi_test PROPERTIES
            ENVIRONMENT "SKI_STRESS_ROUNDS=200;SKI_STRESS_WORKERS=8"
            LABELS "nightly"
            RUN_SERIAL TRUE
            TIMEOUT 3600
          )
        endif()
      endif()
      add_test(
        NAME repl_flush_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/repl_flush.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(repl_flush_test PROPERTIES
        LABELS "core"
        TIMEOUT 60
      )
      add_test(
        NAME repl_prompt_placement_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/repl_prompt_placement.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(repl_prompt_placement_test PROPERTIES
        LABELS "core"
        TIMEOUT 60
      )
      add_test(
        NAME repl_popup_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/repl_popup_test.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(repl_popup_test PROPERTIES
        LABELS "core"
        TIMEOUT 60
        # POSIX drives the REPL through a pty and Windows through ConPTY.
        # Platforms with neither skip explicitly; repl_ui_test still covers
        # the popup logic everywhere.
        SKIP_RETURN_CODE 77
      )
      add_test(
        NAME repl_block_end_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/repl_block_end.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(repl_block_end_test PROPERTIES
        LABELS "core"
        TIMEOUT 60
      )
      add_test(
        NAME vm_bench_test
        COMMAND $<TARGET_FILE:${PROJECT_NAME}>
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_vm.ski
                --bin $<TARGET_FILE:${PROJECT_NAME}>
                --check
      )
      set_tests_properties(vm_bench_test PROPERTIES
        LABELS "bench"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
      add_test(
        NAME nn_bench_test
        COMMAND $<TARGET_FILE:${PROJECT_NAME}>
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_nn.ski
                --iterations 20
                --check
      )
      set_tests_properties(nn_bench_test PROPERTIES
        LABELS "bench"
        RUN_SERIAL TRUE
        TIMEOUT 120
      )
      add_test(
        NAME ml_bench_test
        COMMAND $<TARGET_FILE:${PROJECT_NAME}>
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_ml.ski
                --iterations 5
                --check
      )
      set_tests_properties(ml_bench_test PROPERTIES
        LABELS "bench"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
      add_test(
        NAME http_dispatch_bench_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_http.py
                --bin $<TARGET_FILE:${PROJECT_NAME}>
                --mode threads
                --strategy dispatch
                --requests 400
                --concurrency 8
                --workers 4
                --check-rate 1000
                --baseline
                ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/bench_http_baseline.json
                --max-regression 0.5
      )
      set_tests_properties(http_dispatch_bench_test PROPERTIES
        LABELS "bench"
        RUN_SERIAL TRUE
        TIMEOUT 120
      )
      add_test(
        NAME server_protocol_bench_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_server_protocol.py
                --bin $<TARGET_FILE:${PROJECT_NAME}>
                --mode fiber
                --requests 200
                --concurrency 4
                --check-rate 200
                --baseline
                ${CMAKE_CURRENT_SOURCE_DIR}/benchmarks/bench_server_protocol_baseline.json
                --max-regression 0.8
      )
      set_tests_properties(server_protocol_bench_test PROPERTIES
        LABELS "bench"
        RUN_SERIAL TRUE
        TIMEOUT 120
      )
      add_test(
        NAME thread_bench_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_threads.py
                --bin $<TARGET_FILE:${PROJECT_NAME}>
                --check
                --max-regression 0.6
      )
      set_tests_properties(thread_bench_test PROPERTIES
        LABELS "bench"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
    endif()
    if(SKI_SANITIZE)
      # LeakSanitizer run.  Known non-VM leaks are excluded:
      # - deep recursive struct print relies on freeval's depth guard;
      # - the optional FFI module has its own memory-block lifecycle.
      set(SKI_VM_LSAN_ENV
        "SKI_VM=1"
        "SKI_VM_MAX_DEPTH=128"
        "SKI_TEST_TIMEOUT=120"
        "SKI_TEST_SKIP=deep recursive struct print"
        "SKI_TEST_SKIP_SOURCE=std.ffi"
        "SKI_TEST_SKIP_MODULES=ffi_real"
        "ASAN_OPTIONS=detect_leaks=1"
        "SKI_FIBER_STACK_KB=8192"
        "SKI_MAX_CALL_DEPTH=128"
      )
      set(SKI_LSAN_SHARD 0)
      foreach(group IN LISTS SKI_LSAN_GROUPS)
        math(EXPR SKI_LSAN_SHARD "${SKI_LSAN_SHARD}+1")
        add_test(NAME ski_vm_lsan_tests_shard${SKI_LSAN_SHARD}
                 COMMAND ${SKI_TEST_COMMAND})
        set_tests_properties(
          ski_vm_lsan_tests_shard${SKI_LSAN_SHARD} PROPERTIES
          ENVIRONMENT
            "${SKI_VM_LSAN_ENV};SKI_TEST_ONLY_MODULES=${group}"
          LABELS "sanitize;lsan"
          TIMEOUT 1800
        )
      endforeach()
      add_test(
        NAME thread_leak_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/thread_leak.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(thread_leak_test PROPERTIES
        ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1"
        LABELS "sanitize;lsan"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
    endif()
    if(SKI_TSAN)
      add_test(
        NAME thread_tsan_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/thread_stress.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(thread_tsan_test PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:ignore_noninstrumented_modules=1"
        LABELS "sanitize;tsan"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
      add_test(NAME key_semantics_tsan_test COMMAND ${SKI_TEST_COMMAND})
      set_tests_properties(key_semantics_tsan_test PROPERTIES
        ENVIRONMENT
          "SKI_TEST_ONLY_MODULES=key_semantics;TSAN_OPTIONS=halt_on_error=1:ignore_noninstrumented_modules=1"
        LABELS "sanitize;tsan"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
      add_test(
        NAME worker_vm_tsan_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/worker_vm_stress.py
                $<TARGET_FILE:${PROJECT_NAME}>
      )
      set_tests_properties(worker_vm_tsan_test PROPERTIES
        ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:ignore_noninstrumented_modules=1"
        LABELS "sanitize;tsan"
        RUN_SERIAL TRUE
        TIMEOUT 300
      )
      if(TARGET ski_ffi_shim)
        add_test(
          NAME env_ffi_tsan_test
          COMMAND ${Python3_EXECUTABLE}
                  ${CMAKE_CURRENT_SOURCE_DIR}/tests/env_ffi_stress.py
                  $<TARGET_FILE:${PROJECT_NAME}>
                  $<TARGET_FILE:ski_ffi_shim>
        )
        set_tests_properties(env_ffi_tsan_test PROPERTIES
          ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:ignore_noninstrumented_modules=1;SKI_STRESS_ROUNDS=4"
          LABELS "sanitize;tsan"
          RUN_SERIAL TRUE
          TIMEOUT 300
        )
      endif()
      add_test(NAME net_tsan_test COMMAND ${SKI_TEST_COMMAND})
      set_tests_properties(net_tsan_test PROPERTIES
        ENVIRONMENT
          "SKI_TEST_ONLY_MODULES=net;SKI_TEST_TIMEOUT=180;TSAN_OPTIONS=halt_on_error=1:ignore_noninstrumented_modules=1"
        LABELS "sanitize;tsan"
        RUN_SERIAL TRUE
        TIMEOUT 600
      )
    endif()
    add_test(
      NAME encoding_tables_test
      COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_encoding_tables.py
              --check
    )
    set_tests_properties(encoding_tables_test PROPERTIES LABELS "data")
    add_test(
      NAME docs_sync_test
      COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_docs_sync.py
    )
    set_tests_properties(docs_sync_test PROPERTIES LABELS "docs")
    add_test(
      NAME boundary_check_test
      COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_boundaries.py
              --source-dir ${CMAKE_CURRENT_SOURCE_DIR}
              --build-dir ${CMAKE_CURRENT_BINARY_DIR}
    )
    set_tests_properties(boundary_check_test PROPERTIES LABELS "docs")
    add_test(
      NAME container_bench_test
      COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_containers.py
              --bin $<TARGET_FILE:${PROJECT_NAME}>
              --check
    )
    set_tests_properties(container_bench_test PROPERTIES
      LABELS "bench"
      TIMEOUT 180
      RUN_SERIAL TRUE
    )
    add_test(
      NAME inout_bench_test
      COMMAND ${Python3_EXECUTABLE}
              ${CMAKE_CURRENT_SOURCE_DIR}/tools/bench_inout.py
              --bin $<TARGET_FILE:${PROJECT_NAME}>
              --check
    )
    set_tests_properties(inout_bench_test PROPERTIES
      LABELS "bench"
      TIMEOUT 300
      RUN_SERIAL TRUE
    )
  else()
    message(WARNING "Python3 not found; ski_tests will not be registered")
  endif()
endif()

# Layer labels make it possible to run a subset of tests by std layer:
#   ctest -L layer-data
#   ctest -L layer-service
if(BUILD_TESTING)
  foreach(_test runtime_link_test gc_roots_test vm_link_test ski_vm_tests
                vm_differential_test jit_smoke_test jit_differential_test
                vm_bench_test)
    if(TEST ${_test})
      set_property(TEST ${_test} APPEND PROPERTY LABELS "layer-runtime")
    endif()
  endforeach()
  foreach(_test lexer_test tensor_kernel_test encoding_tables_test
                container_bench_test inout_bench_test
                docs_sync_test boundary_check_test)
    if(TEST ${_test})
      set_property(TEST ${_test} APPEND PROPERTY LABELS "layer-data")
    endif()
  endforeach()
  foreach(_test http1_parser_test http_stress_test http_drain_test
                fs_helpers_test sys_args_test env_ffi_stress_test
                watch_mode_test thread_stress_test thread_bench_test
                process_memory_test http_dispatch_bench_test
                server_protocol_bench_test)
    if(TEST ${_test})
      set_property(TEST ${_test} APPEND PROPERTY LABELS "layer-service")
    endif()
  endforeach()
  foreach(_test nn_bench_test ml_bench_test)
    if(TEST ${_test})
      set_property(TEST ${_test} APPEND PROPERTY LABELS "layer-compute")
    endif()
  endforeach()
endif()

# ---------------------------------------------------------------------------
# Installation and packaging
# ---------------------------------------------------------------------------
include(GNUInstallDirs)

set(SKI_VERSION "0.1.0" CACHE STRING
    "Release version used by installers and package metadata")

install(TARGETS ${PROJECT_NAME}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(WIN32 AND SKI_COPY_RUNTIME_DLLS AND
   CMAKE_VERSION VERSION_GREATER_EQUAL 3.14)
  # Let install(CODE) evaluate $<TARGET_FILE:...>.
  if(POLICY CMP0087)
    cmake_policy(SET CMP0087 NEW)
  endif()
  # The post-build step resolves the non-system runtime DLLs next to the
  # executable; install the same set so the packaged tree runs standalone.
  install(CODE "
    execute_process(
      COMMAND \"${CMAKE_COMMAND}\"
              -DBINARY=$<TARGET_FILE:${PROJECT_NAME}>
              -DDESTINATION=\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_BINDIR}
              -DEXTRA_DIRS=${SKI_COMPILER_DIR}
              -P \"${CMAKE_CURRENT_SOURCE_DIR}/tools/copy_windows_dlls.cmake\"
      RESULT_VARIABLE _ski_dll_result)
    if(NOT _ski_dll_result EQUAL 0)
      message(WARNING \"copy_windows_dlls failed: \${_ski_dll_result}\")
    endif()
  ")
endif()

install(FILES LICENSE README.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/${PROJECT_NAME})

# --- CPack -----------------------------------------------------------------
set(CPACK_PACKAGE_NAME "ski")
set(CPACK_PACKAGE_VENDOR "Ski")
set(CPACK_PACKAGE_CONTACT
    "https://github.com/skiscript/skiscript")
set(CPACK_PACKAGE_HOMEPAGE_URL
    "https://github.com/skiscript/skiscript")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Ski language interpreter, bytecode VM and JIT")
set(CPACK_PACKAGE_VERSION "${SKI_VERSION}")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Ski")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
set(CPACK_STRIP_FILES ON)

if(WIN32)
  set(CPACK_GENERATOR "NSIS;ZIP")
  set(CPACK_NSIS_DISPLAY_NAME "Ski")
  set(CPACK_NSIS_PACKAGE_NAME "Ski")
  set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)
  set(CPACK_NSIS_MODIFY_PATH ON)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(CPACK_NSIS_INSTALL_ROOT "$PROGRAMFILES64")
  endif()
elseif(APPLE)
  # "img": DragNDrop produces the .dmg disk image.
  set(CPACK_GENERATOR "DragNDrop;TGZ")
  set(CPACK_DMG_VOLUME_NAME "Ski")
  set(CPACK_DMG_FORMAT "UDZO")
else()
  set(CPACK_GENERATOR "DEB;RPM;TGZ")
  set(CPACK_DEBIAN_PACKAGE_SECTION "devel")
  set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
  # Let dpkg-shlibdeps derive shared-library dependencies at package time.
  set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  set(CPACK_RPM_PACKAGE_LICENSE "MIT")
  set(CPACK_RPM_PACKAGE_GROUP "Development/Tools")
  set(CPACK_RPM_FILE_NAME "RPM-DEFAULT")
endif()

include(CPack)
