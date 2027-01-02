cmake_minimum_required(VERSION 3.20)
project(FUSION2 VERSION 0.0.8 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Choose the type of build." FORCE)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Release>:-ffunction-sections>
        $<$<CONFIG:Release>:-fdata-sections>
    )
    add_link_options(
        $<$<CONFIG:Release>:-Wl,--gc-sections>
        $<$<CONFIG:Release>:-s>
    )
endif()

if(MSVC)
    # Link the C runtime statically (/MT) so each exe is self-contained.
    # This matches vcpkg's x64-windows-static triplet, which builds GDAL,
    # PROJ, and LASzip the same way; mixing /MT and /MD fails to link.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    # Drop unused functions and merge identical ones in Release builds.
    # /Gy is an MSVC flag, so it is limited to C and C++ files.
    add_compile_options($<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/Gy>)
    add_link_options(
        $<$<CONFIG:Release>:/OPT:REF>
        $<$<CONFIG:Release>:/OPT:ICF>
    )
endif()

# Find GDAL using CMake Config mode to automatically pull in static dependencies
find_package(GDAL CONFIG REQUIRED)

# Copy PROJ's proj.db (vendored by build_gdal_minimal.ps1 -- see its
# Install-ProjDb function) next to this build's own executables, in the
# proj_data/ subfolder GDALRaster.cpp's EnsureRegistered() looks for beside
# each tool's own exe. Without it, PROJ searches for a database it never
# finds and prints a warning on every single process launch; measured
# wall-clock impact was within noise, so this is a correctness/noise fix,
# not a performance one. A configure-time copy is enough since proj.db
# doesn't change between builds.
set(PROJ_DB_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/deps/gdal_minimal/share/proj/proj.db")
if(MSVC)
    # An MSVC build takes PROJ from vcpkg, so use the proj.db of that same
    # PROJ version. PROJ_DIR is set by find_package(GDAL), which finds PROJ.
    set(PROJ_DB_SOURCE "${PROJ_DIR}/proj.db")
endif()
if(EXISTS "${PROJ_DB_SOURCE}")
    file(COPY "${PROJ_DB_SOURCE}" DESTINATION "${CMAKE_BINARY_DIR}/proj_data")
else()
    message(WARNING "proj.db not found at ${PROJ_DB_SOURCE} -- re-run build_gdal_minimal.ps1 to vendor it. Built tools will fall back to PROJ's default (slower, warning-emitting) search at runtime.")
endif()

# LASzip has no exported CMake config (see build_laszip_minimal.ps1, which
# vendors it the same way build_gdal_minimal.ps1 vendors GDAL) -- locate its
# static libs and headers directly instead of find_package().
set(LASZIP_MINIMAL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/deps/laszip_minimal")
if(MSVC)
    # An MSVC build cannot link the MinGW .a files in deps/laszip_minimal.
    # It takes LASzip from vcpkg (port laszip, triplet x64-windows-static),
    # whose lib and include folders the vcpkg toolchain file puts on the
    # search path; the headers sit in include/laszip/ as in the MinGW copy.
    # vcpkg keeps a Release copy in lib/ and a Debug copy in debug/lib/,
    # built against different C runtimes, so each build type is pointed at
    # its own copy; a plain find_library() can return the Debug one.
    set(VCPKG_TRIPLET_DIR "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
    find_library(LASZIP_RELEASE_LIBRARY NAMES laszip3 PATHS "${VCPKG_TRIPLET_DIR}/lib" NO_DEFAULT_PATH)
    find_library(LASZIP_DEBUG_LIBRARY NAMES laszip3 PATHS "${VCPKG_TRIPLET_DIR}/debug/lib" NO_DEFAULT_PATH)
    if(NOT LASZIP_RELEASE_LIBRARY)
        message(FATAL_ERROR "Static LASzip not found under ${VCPKG_TRIPLET_DIR}/lib -- run: vcpkg install laszip --triplet x64-windows-static")
    endif()
    if(LASZIP_DEBUG_LIBRARY)
        set(LASZIP_BASE_LIBRARY optimized ${LASZIP_RELEASE_LIBRARY} debug ${LASZIP_DEBUG_LIBRARY})
    else()
        set(LASZIP_BASE_LIBRARY ${LASZIP_RELEASE_LIBRARY})
    endif()
    # laszip_api.h includes <laszip_common.h> without the laszip/ folder, so
    # vcpkg's include/laszip folder is searched too. Without this line the
    # build found the header only in deps/laszip_minimal, which a fresh clone
    # does not have.
    include_directories("${VCPKG_TRIPLET_DIR}/include/laszip")
else()
    find_library(LASZIP_BASE_LIBRARY NAMES laszip3 PATHS "${LASZIP_MINIMAL_DIR}/lib" NO_DEFAULT_PATH)
    if(NOT LASZIP_BASE_LIBRARY)
        message(FATAL_ERROR "Minimal static LASzip not found under ${LASZIP_MINIMAL_DIR} -- run build_laszip_minimal.ps1 first.")
    endif()
endif()

# Include directories
include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${LASZIP_MINIMAL_DIR}/include
    ${LASZIP_MINIMAL_DIR}/include/laszip
    ${CMAKE_CURRENT_SOURCE_DIR}/deps/sqlite3_amalgamation
)

# Core static library
add_library(fusion_core STATIC
    src/libfusion_core/GDALRaster.cpp
    src/libfusion_core/RasterPointReader.cpp
    src/libfusion_core/LASPointCloud.cpp
    src/libfusion_core/InputResolver.cpp
    src/libfusion_core/InputFileLog.cpp
    src/libfusion_core/RasterFileWriter.cpp
    src/libfusion_core/MergedPointCloudReader.cpp
    src/libfusion_core/SpatialMask.cpp
    src/libfusion_core/PolygonFeatureSet.cpp
    src/libfusion_core/SurfaceStats.cpp
    src/libfusion_core/PointCloudStats.cpp
    src/libfusion_core/HeightRounding.cpp
    src/libfusion_core/SpectralChannels.cpp
    src/libfusion_core/COPCIndex.cpp
    src/libfusion_core/BatchPipeline.cpp
    src/libfusion_core/TilePointSource.cpp
    src/libfusion_core/StatusMessenger.cpp
    src/libfusion_core/ExperimentalMetrics.cpp
    src/libfusion_core/ProcessRunner.cpp
    src/libfusion_core/StageRegistry.cpp
    src/libfusion_core/PipelineState.cpp
    src/libfusion_core/RunFolder.cpp
    src/libfusion_core/StagePlan.cpp
    src/libfusion_core/PointFilter.cpp
    src/libfusion_core/TableWriter.cpp
    src/libfusion_core/ChmSmoothing.cpp
    src/libfusion_core/TreeDetection.cpp
    src/libfusion_core/GroundFilter.cpp
    src/libfusion_core/PointDensity.cpp
    src/libfusion_core/ProjSupport.cpp
    src/libfusion_core/CoordRef.cpp
    src/libfusion_core/CoordTransform.cpp
    src/libfusion_core/LasCrs.cpp
    src/libfusion_core/CrsOptions.cpp
    src/libfusion_core/SurfaceReader.cpp
    src/libfusion_core/CellGrid.cpp
    src/libfusion_core/TerrainMetrics.cpp
    src/libfusion_core/CanopySurfaceMetrics.cpp
    src/libfusion_core/GeoPackageWriter.cpp
    src/libfusion_core/LengthOption.cpp
    src/libfusion_core/PointFileRun.cpp
    src/libfusion_core/OutputGrid.cpp
    src/libfusion_core/GroundLookup.cpp
    src/libfusion_core/QualityReport.cpp
    src/libfusion_core/IntensityImage.cpp
    src/libfusion_core/Flightlines.cpp
    src/libfusion_core/GridOriginOptions.cpp
    deps/sqlite3_amalgamation/sqlite3.c
)

# The project version, recorded in the metadata files the tools write
# (set on the files that write them)
set_source_files_properties(src/libfusion_core/HeightRounding.cpp src/libfusion_core/RunFolder.cpp PROPERTIES
    COMPILE_DEFINITIONS "FUSION2_VERSION=\"${PROJECT_VERSION}\""
)

# GDAL's GeoPackage driver runs on the one SQLite linked into each tool, and
# that is this copy, not the toolchain's. It needs the spatial index (RTREE),
# and it asks SQLite which table a result column came from (COLUMN_METADATA).
set_source_files_properties(deps/sqlite3_amalgamation/sqlite3.c PROPERTIES
    COMPILE_DEFINITIONS "SQLITE_ENABLE_RTREE;SQLITE_ENABLE_COLUMN_METADATA"
)

target_link_libraries(fusion_core PUBLIC GDAL::GDAL)

if(MSVC)
    # GDAL::GDAL from vcpkg already carries PROJ, libtiff, curl, and the
    # rest of its static dependencies, so only LASzip is added here.
    target_link_libraries(fusion_core PUBLIC ${LASZIP_BASE_LIBRARY})
elseif(WIN32)
    # When linking static GDAL/PROJ from MinGW/Rtools, resolve circular/transitive static references with linker group.
    # LASzip's laszip_api3 (references symbols defined in laszip3's
    # laszip_dll.cpp) is folded into this same group rather than given its
    # own -- a separate start-group/end-group pair here previously broke
    # resolution of unrelated symbols (libcrypto's zlib/winsock refs) by
    # splitting what GNU ld needs to treat as one atomic resolution pass.
    # deflate, nghttp2, psl, brotlidec, and brotlicommon ship as static
    # libraries in Rtools 4.5 but not in Rtools 4.3. GDAL is vendored with
    # GDAL_USE_CURL=OFF/GDAL_USE_DEFLATE=OFF (see build_gdal_minimal.ps1),
    # so libgdal.a itself never calls into them, but PROJ pulls in the
    # toolchain's static libcurl (found transitively via
    # find_dependency(PROJ CONFIG)), and Rtools 4.5's libcurl.a references
    # nghttp2/psl/brotli symbols. Each is added to the group only when the
    # toolchain actually has it, so the same file links under either Rtools.
    set(FUSION_OPTIONAL_CURL_DEPS "")
    foreach(optional_lib nghttp2 psl brotlidec brotlicommon deflate)
        find_library(FUSION_LIB_${optional_lib} NAMES ${optional_lib})
        if(FUSION_LIB_${optional_lib})
            list(APPEND FUSION_OPTIONAL_CURL_DEPS ${optional_lib})
        endif()
    endforeach()
    message(STATUS "Optional static curl dependencies linked: ${FUSION_OPTIONAL_CURL_DEPS}")

    target_link_libraries(fusion_core PUBLIC
        -Wl,--start-group
        ${LASZIP_BASE_LIBRARY}
        iconv
        jpeg
        z
        bz2
        zstd
        lzma
        lz4
        Lerc
        aec
        webp
        sharpyuv
        bcrypt
        ws2_32
        crypt32
        wldap32
        secur32
        ssl
        crypto
        ssh2
        gcrypt
        gpg-error
        idn2
        unistring
        ${FUSION_OPTIONAL_CURL_DEPS}
        -Wl,--end-group
    )
endif()

# Core Executables
add_executable(gridmetrics src/tools/gridmetrics/gridmetrics.cpp)
target_link_libraries(gridmetrics PRIVATE fusion_core)

add_executable(clipdata src/tools/clipdata/clipdata.cpp)
target_link_libraries(clipdata PRIVATE fusion_core)

add_executable(groundfilter src/tools/groundfilter/groundfilter.cpp)
target_link_libraries(groundfilter PRIVATE fusion_core)

add_executable(canopymodel src/tools/canopymodel/canopymodel.cpp)
target_link_libraries(canopymodel PRIVATE fusion_core)

add_executable(catalog src/tools/catalog/catalog.cpp)
target_link_libraries(catalog PRIVATE fusion_core)

# Analytical & Utility Suite Executables
add_executable(canopymaxima src/tools/canopymaxima/canopymaxima.cpp)
target_link_libraries(canopymaxima PRIVATE fusion_core)

add_executable(treeseg src/tools/treeseg/treeseg.cpp)
target_link_libraries(treeseg PRIVATE fusion_core)

add_executable(cloudmetrics src/tools/cloudmetrics/cloudmetrics.cpp)
target_link_libraries(cloudmetrics PRIVATE fusion_core)

add_executable(topometrics src/tools/topometrics/topometrics.cpp)
target_link_libraries(topometrics PRIVATE fusion_core)

add_executable(canopystats src/tools/canopystats/canopystats.cpp)
target_link_libraries(canopystats PRIVATE fusion_core)

add_executable(gridsurfacestats src/tools/gridsurfacestats/gridsurfacestats.cpp)
target_link_libraries(gridsurfacestats PRIVATE fusion_core)

add_executable(densitymetrics src/tools/densitymetrics/densitymetrics.cpp)
target_link_libraries(densitymetrics PRIVATE fusion_core)

add_executable(filterdata src/tools/filterdata/filterdata.cpp)
target_link_libraries(filterdata PRIVATE fusion_core)

add_executable(thindata src/tools/thindata/thindata.cpp)
target_link_libraries(thindata PRIVATE fusion_core)

add_executable(returndensity src/tools/returndensity/returndensity.cpp)
target_link_libraries(returndensity PRIVATE fusion_core)

# Acquisition products: quality report, flightlines, intensity image
add_executable(qareport src/tools/qareport/qareport.cpp)
target_link_libraries(qareport PRIVATE fusion_core)

add_executable(flightlines src/tools/flightlines/flightlines.cpp)
target_link_libraries(flightlines PRIVATE fusion_core)

add_executable(intensityimage src/tools/intensityimage/intensityimage.cpp)
target_link_libraries(intensityimage PRIVATE fusion_core)

# Multi-tool batch pipeline orchestrator (tiles/buffers the input once and
# chains any of the above tools per tile as child processes -- see
# src/tools/pipeline/pipeline.cpp)
add_executable(pipeline src/tools/pipeline/pipeline.cpp)
target_link_libraries(pipeline PRIVATE fusion_core)

# Lightweight test harness: plain assert-style checks (no GoogleTest/Catch2
# dependency), registered with CTest so `ctest --test-dir build` runs them
# the normal way. See tests/cpp/test_assert.h for the CHECK() macro.
enable_testing()
add_executable(fusion_tests
    tests/cpp/test_main.cpp
    tests/cpp/test_point_filter.cpp
    tests/cpp/test_point_cloud_stats.cpp
    tests/cpp/test_las_writer.cpp
    tests/cpp/test_chm_smoothing.cpp
    tests/cpp/test_trees.cpp
    tests/cpp/test_table_writer.cpp
    tests/cpp/test_ground_filter.cpp
    tests/cpp/test_raster_sampling.cpp
    tests/cpp/test_surface_stats.cpp
    tests/cpp/test_stage_registry.cpp
    tests/cpp/test_point_density.cpp
    tests/cpp/test_argument_parser.cpp
    tests/cpp/test_tile_cell.cpp
    tests/cpp/test_tile_point_source.cpp
    tests/cpp/test_pipeline_state.cpp
    tests/cpp/test_run_folder.cpp
    tests/cpp/test_stage_plan.cpp
    tests/cpp/test_height_rounding.cpp
    tests/cpp/test_crs.cpp
    tests/cpp/test_las_reprojection.cpp
    tests/cpp/test_crs_options.cpp
    tests/cpp/test_surface_reader.cpp
    tests/cpp/test_terrain_metrics.cpp
    tests/cpp/test_canopy_surface_metrics.cpp
    tests/cpp/test_input_file_log.cpp
    tests/cpp/test_raster_writer.cpp
    tests/cpp/test_geopackage_writer.cpp
    tests/cpp/test_acquisition.cpp
    tests/cpp/test_grid_origin.cpp
)
target_link_libraries(fusion_tests PRIVATE fusion_core)
add_test(NAME fusion_tests COMMAND fusion_tests)

# List the tools for build.ps1: every program above whose source is under
# src/tools/. Keep this block last, so it sees every add_executable().
get_property(ALL_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
set(FUSION_TOOL_NAMES "")
foreach(target_name IN LISTS ALL_TARGETS)
    get_target_property(target_type ${target_name} TYPE)
    get_target_property(target_sources ${target_name} SOURCES)
    if(target_type STREQUAL "EXECUTABLE" AND target_sources MATCHES "src/tools/")
        string(APPEND FUSION_TOOL_NAMES "${target_name}\n")
    endif()
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/fusion_tools.txt" "${FUSION_TOOL_NAMES}")
