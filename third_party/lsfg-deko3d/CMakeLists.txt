# Copyright 2026 Dolphin Emulator Project
# Copyright 2026 PalindromicBreadLoaf (palindromicbreadloaf@tuta.com)
# SPDX-License-Identifier: GPL-2.0-or-later

find_package(Git QUIET)

function(lsfg_revision directory out_var)
  set(_revision "unknown")
  if(GIT_FOUND)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
      WORKING_DIRECTORY "${directory}"
      OUTPUT_VARIABLE _output
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
      RESULT_VARIABLE _result)
    if(_result EQUAL 0 AND _output)
      set(_revision "${_output}")
    endif()
  endif()
  set(${out_var} "${_revision}" PARENT_SCOPE)
endfunction()

set(_spirv_cross_root "${DEKO_SPIRV_CROSS_ROOT}")

lsfg_revision("${_spirv_cross_root}" LSFG_SPIRV_CROSS_COMMIT)
if(DEFINED SWITCH_UAM2RT_REVISION)
  # (Switch 2: uam2rt's version keys the shader cache)
  set(LSFG_UAM_COMMIT "${SWITCH_UAM2RT_REVISION}")
else()
  lsfg_revision("${UAM_ROOT}" LSFG_UAM_COMMIT)
  string(APPEND LSFG_UAM_COMMIT "-${UAM_PATCHES_HASH}")
endif()
configure_file(version.hpp.in "${CMAKE_CURRENT_BINARY_DIR}/include/lsfg/common/version.hpp" @ONLY)

add_library(lsfg_spirv_cross STATIC
  "${_spirv_cross_root}/spirv_cfg.cpp"
  "${_spirv_cross_root}/spirv_cross.cpp"
  "${_spirv_cross_root}/spirv_cross_parsed_ir.cpp"
  "${_spirv_cross_root}/spirv_glsl.cpp"
  "${_spirv_cross_root}/spirv_parser.cpp"
)
target_include_directories(lsfg_spirv_cross SYSTEM PUBLIC "${_spirv_cross_root}")
target_compile_options(lsfg_spirv_cross PRIVATE -w -fexceptions)
set_target_properties(lsfg_spirv_cross PROPERTIES INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(lsfg_spirv_cross PRIVATE -fno-lto)

# (Lossless Scaling 3.3's shaders and LSFG 4, also for the Vulkan frame generation)
if(NOT TARGET lsfg-shared)
  add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../lsfg-shared" "${CMAKE_BINARY_DIR}/lsfg-shared")
endif()

add_library(lsfg STATIC
  src/binding.cpp
  src/cache_format.cpp
  src/cache_load.cpp
  src/cache_store.cpp
  src/compile_uam.cpp
  src/dksh.cpp
  src/error.cpp
  src/image_graph.cpp
  src/layout.cpp
  src/pe_resources.cpp
  src/prepare.cpp
  src/schedule.cpp
  src/sha256.cpp
  src/shader_set.cpp
  src/spirv_module.cpp
  src/translate.cpp
)
target_include_directories(lsfg
PUBLIC
  include
  "${CMAKE_CURRENT_BINARY_DIR}/include"
PRIVATE
  "${CMAKE_SOURCE_DIR}/src"
  "${CMAKE_SOURCE_DIR}/src/Cafe/HW/Latte/Renderer/Deko3D"
)
set_target_properties(lsfg PROPERTIES CXX_STANDARD 20 CXX_EXTENSIONS OFF)
target_compile_options(lsfg PRIVATE -w)
set_source_files_properties(src/translate.cpp PROPERTIES COMPILE_OPTIONS "-fexceptions;-fno-lto")
target_link_libraries(lsfg PRIVATE lsfg-shared lsfg_spirv_cross uam)
