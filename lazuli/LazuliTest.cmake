include_guard(GLOBAL)

if (NOT (DEFINED LAZULI_DIR AND LAZULI_DIR))
	message(FATAL_ERROR
		"LazuliTests.cmake should not be run before Lazuli.cmake"
		)
endif()

# Option to allow skipping R-based tests if R is not available
option(LAZULI_SKIP_TESTS "Build without tests (R is no longer required)" OFF)

if (LAZULI_SKIP_TESTS)
	message("Skipping Lazuli tests")
	return()
endif()

# Try to find Rscript in the PATH
find_program(RSCRIPT_EXECUTABLE NAMES Rscript)

if(NOT RSCRIPT_EXECUTABLE)
	message(FATAL_ERROR
		"Rscript not found! R is required for tests.\n"
		"If you want to build without tests, re-run cmake with:\n"
		"    -DLAZULI_SKIP_TESTS=ON"
	)
endif()

file(GLOB LAZULI_TEST_SOURCES CONFIGURE_DEPENDS
	${LAZULI_DIR}/src/test/*.cpp
	${LAZULI_DIR}/src/test/*.hpp)
add_executable(Lazuli_test ${LAZULI_TEST_SOURCES})
copy_proj_db_after_build(Lazuli_test)

target_include_directories(Lazuli_test PRIVATE ${LAZULI_EXTERNAL_INCLUDES})
target_link_libraries(Lazuli_test PRIVATE ${LAZULI_EXTERNAL_LINKS})
target_link_libraries(Lazuli_test PRIVATE ${LAZULI_INTERNAL_LINKS})

find_package(GTest REQUIRED)
target_include_directories(Lazuli_test PRIVATE ${GTEST_INCLUDE_DIRS})
target_link_libraries(Lazuli_test PRIVATE ${GTEST_LIBRARIES})

find_package(yaml-cpp REQUIRED)
target_link_libraries(Lazuli_test PRIVATE yaml-cpp)

target_precompile_headers(Lazuli_test PRIVATE ${LAZULI_DIR}/src/test/test_pch.hpp)

if (MSVC)
	target_compile_options(Lazuli_test PRIVATE /W3 /WX)
else()
	target_compile_options(Lazuli_test PRIVATE -Wall -WExtra -Werror)
endif()	

set(R_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/src/test/testdata/RunAllTestScripts.R")
set(TESTDATA_INPUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/src/test/testdata")
set(TESTDATA_OUTPUT_DIR "${CMAKE_BINARY_DIR}/testdata_output")

file(GLOB TEST_INPUTS CONFIGURE_DEPENDS
	"${TESTDATA_INPUT_DIR}/*.tif"
	"${TESTDATA_INPUT_DIR}/*.laz")
add_custom_command(
    OUTPUT ${TESTDATA_OUTPUT_DIR}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${TESTDATA_OUTPUT_DIR}
    COMMAND ${RSCRIPT_EXECUTABLE} ${R_SCRIPT} ${TESTDATA_INPUT_DIR} ${TESTDATA_OUTPUT_DIR}
    DEPENDS ${R_SCRIPT} ${TEST_INPUTS}
    COMMENT "Generating expected outputs with LidR"
)
add_custom_target(run_r ALL DEPENDS ${TESTDATA_OUTPUT_DIR})

add_dependencies(Lazuli_test run_r)

target_compile_definitions(Lazuli_test PRIVATE
    TESTDATA_INPUT_DIR="${TESTDATA_INPUT_DIR}"
    TESTDATA_OUTPUT_DIR="${TESTDATA_OUTPUT_DIR}"
)

# A small program that stands in for FUSION2's pipeline.exe in the tests of the FUSION2 Pipeline tab.
# It is named pipeline.exe like the real one, so it goes in its own folder.
add_executable(pipeline_stand_in ${LAZULI_DIR}/src/test/pipeline_stand_in/pipeline_stand_in.cpp)
set_target_properties(pipeline_stand_in PROPERTIES
	OUTPUT_NAME pipeline
	RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/pipeline_stand_in/$<CONFIG>"
)
add_dependencies(Lazuli_test pipeline_stand_in)
target_compile_definitions(Lazuli_test PRIVATE PIPELINE_STAND_IN_DIR="${CMAKE_BINARY_DIR}/pipeline_stand_in/$<CONFIG>")

file(GLOB ALL_R_SCRIPTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/test/testdata/*.R")
file(GLOB ALL_YAML CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/test/testdata/*.yaml")
list(APPEND LAZULI_SCRIPTS
    ${CMAKE_CURRENT_LIST_FILE}
	${ALL_R_SCRIPTS}
	${ALL_YAML}
)






