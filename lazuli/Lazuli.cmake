include_guard(GLOBAL)

message("Inside Lazuli.cmake")

set(LAZULI_DIR ${CMAKE_CURRENT_LIST_DIR})

list(APPEND LAZULI_SCRIPTS
    ${CMAKE_CURRENT_LIST_FILE}
)

set(LAZULIGISCMAKE_PATH "${LAZULI_DIR}/src/gis/LazuliGis.cmake" CACHE PATH "Path to LazuliGis.cmake")
include(${LAZULIGISCMAKE_PATH})

file(GLOB LAZULI_PARAMETERS_SOURCES CONFIGURE_DEPENDS
	${LAZULI_DIR}/src/parameters/*.hpp
	${LAZULI_DIR}/src/parameters/*.cpp)

file(GLOB LAZULI_RUN_SOURCES CONFIGURE_DEPENDS
	${LAZULI_DIR}/src/run/*.hpp
	${LAZULI_DIR}/src/run/*.cpp)

file(GLOB LAZULI_UTILS_SOURCES CONFIGURE_DEPENDS
	${LAZULI_DIR}/src/utils/*.cpp
	${LAZULI_DIR}/src/utils/*.hpp)

file(GLOB LAZULI_ALGO_SOURCES CONFIGURE_DEPENDS
	${LAZULI_DIR}/src/algorithms/*.cpp
	${LAZULI_DIR}/src/algorithms/*.hpp)

file(GLOB LAZULI_IMGUI_SOURCES CONFIGURE_DEPENDS
	${LAZULI_DIR}/src/imgui/*.cpp
	${LAZULI_DIR}/src/imgui/*.h)

set(LAZULI_EXE_SOURCES
	${LAZULI_DIR}/src/Lazuli.cpp
	${LAZULI_DIR}/src/Lazuli.hpp
	${LAZULI_DIR}/src/LazuliTypeDefs.hpp
	${LAZULI_DIR}/src/Lazuli.rc
	)

add_executable(Lazuli WIN32 ${LAZULI_EXE_SOURCES})
# Allow per-worktree exe naming: cmake -DLAZULI_OUTPUT_NAME=Lazuli_cat22 ...
set(LAZULI_OUTPUT_NAME "Lazuli" CACHE STRING "Output executable base name (use worktree folder name for feature branches)")
set_target_properties(Lazuli PROPERTIES OUTPUT_NAME "${LAZULI_OUTPUT_NAME}")
# A static build embeds proj.db in the exe (LAZULI_RUNTIME_BUNDLE), so it ships without a loose copy.
if (NOT LAZULI_STATIC_BUILD)
	copy_proj_db_after_build(Lazuli)
endif()

add_library(Lazuli_algorithms STATIC ${LAZULI_ALGO_SOURCES})
add_library(Lazuli_params OBJECT ${LAZULI_PARAMETERS_SOURCES})
add_library(Lazuli_run OBJECT ${LAZULI_RUN_SOURCES})
add_library(Lazuli_utils STATIC ${LAZULI_UTILS_SOURCES})
add_library(Lazuli_imgui STATIC ${LAZULI_IMGUI_SOURCES})

find_package(Boost COMPONENTS program_options REQUIRED)
find_package(glfw3 REQUIRED)
find_package(OpenGL REQUIRED)
find_package(unofficial-libharu CONFIG REQUIRED)
find_package(GDAL REQUIRED)
find_package(ZLIB REQUIRED)


# Cat 36: force NFD on Windows to honor our defaultPath via IFileDialog::SetFolder
# instead of SetDefaultFolder. SetDefaultFolder lets Windows' per-app MRU override
# our path, which defeats the per-button last-directory behavior — see
# nfd_win.cpp:260 comment.
set(NFD_OVERRIDE_RECENT_WITH_DEFAULT ON CACHE BOOL "Use defaultPath instead of recent folder on Windows" FORCE)
add_subdirectory(${LAZULI_DIR}/src/nativefiledialog-extended nfd)

set(LAZULI_EXTERNAL_INCLUDES
	${LAZULIGIS_INCLUDES}
	${Boost_INCLUDE_DIRS}
	${glfw_INCLUDE_DIRS}
	${OpenGL_INCLUDE_DIRS}
	${LIBHARU_INCLUDE_DIRS}
	${LAZULI_DIR}/src/nativefiledialog-extended/src/include
	${GDAL_INCLUDE_DIRS}
	)

set(LAZULI_EXTERNAL_LINKS
	${LAZULIGIS_LINKS}
	${Boost_LIBRARIES}
	glfw
	OpenGL::GL
	unofficial::libharu::hpdf
	nfd
	GDAL::GDAL
	)

set(LAZULI_INTERNAL_LINKS
	Lazuli_algorithms
	Lazuli_params
	Lazuli_run
	Lazuli_utils
	Lazuli_imgui
	)
	
target_include_directories(Lazuli_algorithms PRIVATE ${LAZULI_EXTERNAL_INCLUDES})
target_include_directories(Lazuli_params PRIVATE ${LAZULI_EXTERNAL_INCLUDES})
target_include_directories(Lazuli_run PRIVATE ${LAZULI_EXTERNAL_INCLUDES})
target_include_directories(Lazuli_utils PRIVATE ${LAZULI_EXTERNAL_INCLUDES})
target_include_directories(Lazuli_imgui PRIVATE ${LAZULI_EXTERNAL_INCLUDES})

target_link_libraries(Lazuli_utils PRIVATE GDAL::GDAL ZLIB::ZLIB)

target_include_directories(Lazuli PRIVATE ${LAZULI_EXTERNAL_INCLUDES})
target_link_libraries(Lazuli PRIVATE ${LAZULI_EXTERNAL_LINKS})
target_link_libraries(Lazuli PRIVATE ${LAZULI_INTERNAL_LINKS})

set(LAZULI_RUNTIME_BUNDLE "" CACHE FILEPATH "Optional runtime_bundle.bin to embed as RCDATA in Lazuli.exe")
if (WIN32 AND LAZULI_RUNTIME_BUNDLE)
	file(TO_CMAKE_PATH "${LAZULI_RUNTIME_BUNDLE}" LAZULI_RUNTIME_BUNDLE_CMAKE)
	target_compile_definitions(Lazuli PRIVATE
		LAZULI_EMBED_RUNTIME_DATA=1
		LAZULI_RUNTIME_BUNDLE_PATH="${LAZULI_RUNTIME_BUNDLE_CMAKE}")
	set_source_files_properties(${LAZULI_DIR}/src/Lazuli.rc PROPERTIES OBJECT_DEPENDS "${LAZULI_RUNTIME_BUNDLE}")
endif()

if (LAZULI_STATIC_BUILD AND WIN32)
	target_link_libraries(Lazuli PRIVATE ws2_32 crypt32 wldap32 normaliz secur32 bcrypt rpcrt4)
endif()

# Route every C++ new/delete in Lazuli through mimalloc, a per-thread allocator,
# instead of the shared Windows heap. On the stock heap, many threads building
# per-cell lists of heights wait on each other and the run slows to a few busy
# cores as memory grows. On by default; when mimalloc is not installed for the
# triplet, the build warns and keeps the stock heap. Turn off with
# -DLAZULI_USE_MIMALLOC=OFF (or LAZULI_USE_MIMALLOC=0 in the environment when
# building with build.ps1).
option(LAZULI_USE_MIMALLOC "Replace operator new/delete with mimalloc" ON)
if (LAZULI_USE_MIMALLOC)
	find_package(mimalloc CONFIG QUIET)
	if (mimalloc_FOUND)
		target_link_libraries(Lazuli PRIVATE mimalloc-static)
		target_compile_definitions(Lazuli PRIVATE LAZULI_USE_MIMALLOC=1)
		message(STATUS "Lazuli: using mimalloc for operator new/delete")
	else()
		message(WARNING "mimalloc not found for this triplet; building with the stock heap. Install it with: vcpkg install mimalloc:<triplet>")
	endif()
endif()

target_compile_definitions(Lazuli_params PRIVATE LAZULI_VERSION_STRING="${PROJECT_VERSION}")
target_compile_definitions(Lazuli PRIVATE LAZULI_VERSION_STRING="${PROJECT_VERSION}")

# build.ps1 writes the build ID into a header in the build folder and passes its
# path here, so an ordinary build changes no file under version control. Without
# it, src/build_stamp.hpp is used.
set(LAZULI_BUILD_STAMP_FILE "" CACHE FILEPATH "Header that defines LAZULI_BUILD_ID")
if (LAZULI_BUILD_STAMP_FILE)
	file(TO_CMAKE_PATH "${LAZULI_BUILD_STAMP_FILE}" LAZULI_BUILD_STAMP_CMAKE)
	target_compile_definitions(Lazuli_params PRIVATE LAZULI_BUILD_STAMP_FILE="${LAZULI_BUILD_STAMP_CMAKE}")
	target_compile_definitions(Lazuli PRIVATE LAZULI_BUILD_STAMP_FILE="${LAZULI_BUILD_STAMP_CMAKE}")
endif()

target_precompile_headers(Lazuli_params PRIVATE ${LAZULI_DIR}/src/parameters/param_pch.hpp)
target_precompile_headers(Lazuli_run PRIVATE ${LAZULI_DIR}/src/run/run_pch.hpp)
target_precompile_headers(Lazuli_algorithms PRIVATE ${LAZULI_DIR}/src/algorithms/algo_pch.hpp)

if (MSVC)
	target_compile_options(Lazuli PRIVATE /W3 /WX)
	target_compile_options(Lazuli_utils PRIVATE /W3 /WX)
	target_compile_options(Lazuli_params PRIVATE /W3 /WX)
	target_compile_options(Lazuli_algorithms PRIVATE /W3 /WX)
	target_compile_options(Lazuli_run PRIVATE /W3 /WX)
	target_compile_options(nfd PRIVATE /W0)
	target_compile_options(Lazuli_imgui PRIVATE /W0)
else()
	target_compile_options(Lazuli PRIVATE -Wall -Wextra -Werror)
	target_compile_options(Lazuli_utils PRIVATE -Wall -Wextra -Werror)
	target_compile_options(Lazuli_params PRIVATE -Wall -Wextra -Werror)
	target_compile_options(Lazuli_algorithms PRIVATE -Wall -Wextra -Werror)
	target_compile_options(Lazuli_run PRIVATE -Wall -Wextra -Werror)
endif()