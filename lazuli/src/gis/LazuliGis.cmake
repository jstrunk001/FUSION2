include_guard(GLOBAL)

set(PROJ_DB_PATH "" CACHE FILEPATH "Path to proj.db")
if(NOT EXISTS "${PROJ_DB_PATH}")
    message(WARNING "proj.db not found at: ${PROJ_DB_PATH}\n"
	"If you need LazuliGis to handle proj.db, please specify it using -DPROJ_DB_PATH")
endif()

function(copy_proj_db_after_build target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJ_DB_PATH}"
            "$<TARGET_FILE_DIR:${target}>/proj.db"
        COMMENT "Copying proj.db to output directory for ${target}"
    )
endfunction()

option(LAZULIGIS_AUTO_INIT "Call lazuliGisInit before main" ON)

set(LAZULIGIS_DIR ${CMAKE_CURRENT_LIST_DIR})

file(GLOB LAZULIGIS_SOURCES CONFIGURE_DEPENDS
	${LAZULIGIS_DIR}/src/*.hpp
	${LAZULIGIS_DIR}/src/*.cpp)

#not using add_subdirectory here because lazperf generates a very annoying number of targets
file(GLOB_RECURSE LAZPERF_FILES CONFIGURE_DEPENDS 
	${LAZULIGIS_DIR}/src/lazperf/cpp/lazperf/*.cpp
	${LAZULIGIS_DIR}/src/lazperf/cpp/lazperf/*.hpp
)

file(GLOB WHEREAMI_SOURCES CONFIGURE_DEPENDS
	${LAZULIGIS_DIR}/src/whereami/*.h
	${LAZULIGIS_DIR}/src/whereami/*.c)

add_library(LazuliGis STATIC ${LAZULIGIS_SOURCES})
add_library(lazperf STATIC ${LAZPERF_FILES})
add_library(whereami STATIC ${WHEREAMI_SOURCES})

find_package(GDAL CONFIG QUIET)
if(GDAL_FOUND)
    # Modern GDAL (3.5+) CONFIG mode — get include dirs from the target
    get_target_property(_gdal_inc GDAL::GDAL INTERFACE_INCLUDE_DIRECTORIES)
    if(_gdal_inc)
        set(GDAL_INCLUDE_DIRS ${_gdal_inc})
    endif()
    set(GDAL_LIBRARIES GDAL::GDAL)
else()
    # Legacy MODULE mode fallback
    find_package(GDAL 3.11 REQUIRED)
endif()
find_package(GeoTIFF 1.7.4 REQUIRED)
find_package(PROJ 9.6.1 REQUIRED)
find_package(xtl 0.8.0 REQUIRED)

set(LAZULIGIS_EXTERNAL_INCLUDES
	${GDAL_INCLUDE_DIRS}
	${GeoTIFF_INCLUDE_DIRS}
	${PROJ_INCLUDE_DIR}
	${xtl_INCLUDE_DIRS}
	${LAZULIGIS_DIR}/src/lazperf/cpp
	${LAZULIGIS_DIR}/src/whereami
	)

set(LAZULIGIS_EXTERNAL_LINKS
	${GDAL_LIBRARIES}
	${GeoTIFF_LIBRARIES}
	${PROJ_LIBRARIES}
	lazperf
	whereami
	)

target_include_directories(LazuliGis PRIVATE ${LAZULIGIS_EXTERNAL_INCLUDES})
target_precompile_headers(LazuliGis PRIVATE ${LAZULIGIS_DIR}/src/gis_pch.hpp)

if(LAZULIGIS_AUTO_INIT)
    target_compile_definitions(LazuliGis PRIVATE LAZULIGIS_AUTO_INIT)
endif()

set(LAZULIGIS_INCLUDES
	${LAZULIGIS_EXTERNAL_INCLUDES}
	${LAZULIGIS_DIR}/src
	)
set(LAZULIGIS_LINKS
	${LAZULIGIS_EXTERNAL_LINKS}
	LazuliGis
	)

if (MSVC)
	target_compile_options(LazuliGis PRIVATE /W3 /WX)
	target_compile_options(lazperf PRIVATE /W0)
else()
	target_compile_options(LazuliGis PRIVATE -Wall -Wextra -Werror)
endif()
