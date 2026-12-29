# What the Vulkan and the Deko3D frame generation share for Lossless Scaling 3.3 and later. See README.md.
#
# A project that has the translator of dxvk/ already names it in LSFG_DXVK_LIBRARY, and its directory in LSFG_DXVK_DIR.
file(GLOB LSFG_SHARED_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/src/*.cpp")
if(NOT LSFG_DXVK_LIBRARY)
	set(LSFG_DXVK_DIR "${CMAKE_CURRENT_LIST_DIR}/dxvk")
	file(GLOB LSFG_DXVK_SOURCES CONFIGURE_DEPENDS
		"${LSFG_DXVK_DIR}/src/dxbc/*.cpp"
		"${LSFG_DXVK_DIR}/src/spirv/*.cpp"
		"${LSFG_DXVK_DIR}/src/util/*.cpp")
endif()
add_library(lsfg-shared STATIC ${LSFG_SHARED_SOURCES} ${LSFG_DXVK_SOURCES})
set_target_properties(lsfg-shared PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
# Its own Vulkan names have to be found before real Vulkan headers, and nobody else may see them.
target_include_directories(lsfg-shared BEFORE PRIVATE
	"${CMAKE_CURRENT_LIST_DIR}/public"
	"${CMAKE_CURRENT_LIST_DIR}/dxvk/include"
	"${LSFG_DXVK_DIR}/include/dxbc"
	"${LSFG_DXVK_DIR}/include/dxvk"
	"${LSFG_DXVK_DIR}/include/spirv"
	"${LSFG_DXVK_DIR}/include/util")
target_include_directories(lsfg-shared INTERFACE "${CMAKE_CURRENT_LIST_DIR}/public")
target_link_libraries(lsfg-shared PRIVATE ${LSFG_DXVK_LIBRARY})
target_compile_options(lsfg-shared PRIVATE -fexceptions -w)
