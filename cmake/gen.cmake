# Recompiler-generated C11 modules (generated locally in build/gen from game/system/; never committed).
# SNX_VARIANT: empty — default (build/gen), rus — Russian variant (build/gen-rus).
set(SNX_VARIANT "" CACHE STRING "Game variant: empty (default) or rus")
if(SNX_VARIANT)
  set(hp3_gen_default "${PROJECT_SOURCE_DIR}/build/gen-${SNX_VARIANT}")
elseif(NINTENDO_SWITCH AND EXISTS "${PROJECT_SOURCE_DIR}/build/gen-f32")
  # Switch release performance: auto-use SNX_FPU_FLOAT32=1 generated tree when present
  set(hp3_gen_default "${PROJECT_SOURCE_DIR}/build/gen-f32")
else()
  set(hp3_gen_default "${PROJECT_SOURCE_DIR}/build/gen")
endif()
set(SNX_GEN_DIR "${hp3_gen_default}" CACHE PATH "Directory containing recomp output")
message(STATUS "HP3NX gen dir: ${SNX_GEN_DIR}")
option(SNX_TRACE "Function entry ring buffer (debug)" OFF)
option(SNX_FPU_FLOAT32 "Use native float in pure f32 x87 functions" OFF)
option(SNX_FPU_SINGLE "24-bit x87 precision mode (matches PC D3D8 without FPU_PRESERVE)" OFF)

# Guest registers pinned to ARM64 x19-x28 (runtime/gen_rt.h, abi.h): GCC ARM64 only (Apple Clang unsupported).
if(NINTENDO_SWITCH)
  option(SNX_PIN "Pin guest registers to host ARM64 registers (GCC)" ON)
elseif(UNIX AND NOT APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$" AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
  option(SNX_PIN "Pin guest registers to host ARM64 registers (GCC)" OFF)
endif()
if(SNX_PIN)
  add_compile_definitions(SNX_PIN)
endif()

if(NINTENDO_SWITCH)
  # GCC PGO: gen writes *.gcda to sdmc:/switch/hp3/pgo; use reads profile from SNX_PGO_DIR.
  set(SNX_PGO "" CACHE STRING "GCC PGO mode: empty, gen, or use")
  set(SNX_PGO_DIR "${PROJECT_SOURCE_DIR}/build/pgo" CACHE PATH "Profile directory (*.gcda) for SNX_PGO=use")
  if(SNX_PGO STREQUAL "gen")
    add_compile_options(-fprofile-generate=/switch/hp3/pgo -fprofile-prefix-path=${CMAKE_BINARY_DIR}
                        -fprofile-update=single)
    add_link_options(-fprofile-generate)
    add_compile_definitions(SNX_PGO_GEN)
  elseif(SNX_PGO STREQUAL "use")
    add_compile_options(-fprofile-use=${SNX_PGO_DIR} -fprofile-prefix-path=${CMAKE_BINARY_DIR}
                        -freorder-blocks-and-partition -fprofile-correction -Wno-missing-profile
                        -Wno-coverage-mismatch)
    if(EXISTS "${PROJECT_SOURCE_DIR}/tools/cc_partition.sh")
      set(CMAKE_C_COMPILER_LAUNCHER "${PROJECT_SOURCE_DIR}/tools/cc_partition.sh")
    endif()
  elseif(SNX_PGO)
    message(FATAL_ERROR "SNX_PGO must be empty, gen, or use")
  endif()
endif()

set(SNX_GEN_FLAGS
    $<$<BOOL:${SNX_TRACE}>:-DSNX_TRACE>
    $<$<BOOL:${SNX_FPU_FLOAT32}>:-DSNX_FPU_FLOAT32>
    $<$<BOOL:${SNX_FPU_SINGLE}>:-DSNX_FPU_SINGLE>
    -Wno-unused-label -Wno-parentheses-equality -Wno-unused-variable
    -Wno-unused-but-set-variable -Wno-unused-function -fno-strict-aliasing
    -fno-math-errno -fno-trapping-math)
if(SNX_PIN)
  # CPU *c is pinned in x28 (runtime/gen_rt.h): -ffixed-x28 preserves x28 across all guest functions
  list(APPEND SNX_GEN_FLAGS -ffixed-x28)
endif()

# hp3_gen_module(<stem>) -> STATIC target hp3_gen_<stem> if ${SNX_GEN_DIR}/<stem> exists
function(hp3_gen_module stem)
  set(dir "${SNX_GEN_DIR}/${stem}")
  if(NOT EXISTS "${dir}")
    return()
  endif()
  file(GLOB srcs CONFIGURE_DEPENDS "${dir}/*.c")
  if(NOT srcs)
    return()
  endif()
  add_library(hp3_gen_${stem} STATIC ${srcs})
  target_include_directories(hp3_gen_${stem} PRIVATE ${PROJECT_SOURCE_DIR})
  target_compile_options(hp3_gen_${stem} PRIVATE ${SNX_GEN_FLAGS} $<$<CONFIG:Debug>:-O1>)
endfunction()

# Definitive 12 HP3 runtime PE modules matching recomp/addrmap.json
set(HP3_GEN_STEMS msvcr70 core fire ipdrv hppoa_exe window windrv engine d3ddrv gui kwgame alaudio)
set(SNX_GEN_STEMS ${HP3_GEN_STEMS})

set(_hp3_gen_targets "")
foreach(s ${HP3_GEN_STEMS})
  hp3_gen_module(${s})
  if(TARGET hp3_gen_${s})
    list(APPEND _hp3_gen_targets hp3_gen_${s})
  endif()
endforeach()

if(EXISTS "${SNX_GEN_DIR}/hle_stubs.c")
  add_library(hp3_gen_hle_stubs STATIC "${SNX_GEN_DIR}/hle_stubs.c")
  target_include_directories(hp3_gen_hle_stubs PRIVATE ${PROJECT_SOURCE_DIR})
  list(APPEND _hp3_gen_targets hp3_gen_hle_stubs)
endif()

add_library(hp3_gen INTERFACE)
if(_hp3_gen_targets)
  target_link_libraries(hp3_gen INTERFACE ${_hp3_gen_targets})
endif()
