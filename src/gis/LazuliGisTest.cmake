file(GLOB LAZULIGIS_TEST_SOURCES
	${LAZULIGIS_DIR}/src/test/*.hpp
	${LAZULIGIS_DIR}/src/test/*.cpp)

add_compile_definitions(LAZULIGISTESTFILES="${LAZULIGIS_DIR}/src/test/testfiles/")
add_executable(LazuliGis_test ${LAZULIGIS_TEST_SOURCES})
find_package(GTest REQUIRED)
target_include_directories(LazuliGis_test PRIVATE ${LAZULIGIS_EXTERNAL_INCLUDES})
target_link_libraries(LazuliGis_test PRIVATE ${LAZULIGIS_EXTERNAL_LINKS})
target_link_libraries(LazuliGis_test PRIVATE LazuliGis)
target_include_directories(LazuliGis_test PRIVATE ${GTEST_INCLUDE_DIRS})
target_link_libraries(LazuliGis_test PRIVATE ${GTEST_BOTH_LIBRARIES})
copy_proj_db_after_build(LazuliGis_test)

if (MSVC)
	target_compile_options(LazuliGis_test PRIVATE /W3 /WX)
else()
	target_compile_options(LazuliGis_test PRIVATE -Wall -Wextra -Werror)
endif()

