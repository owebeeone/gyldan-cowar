if(GYLDAN_COWAR_FETCH_GOOGLETEST)
    include(FetchContent)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(googletest GIT_REPOSITORY https://github.com/google/googletest.git GIT_TAG 52eb8108c5bdec04579160ae17225d66034bd723 SYSTEM FIND_PACKAGE_ARGS NAMES GTest)
    FetchContent_MakeAvailable(googletest)
else()
    find_package(GTest REQUIRED)
endif()
include(GoogleTest)
add_executable(cowar_tests archive_test.cpp gyldan_lock_test.cpp)
target_link_libraries(cowar_tests PRIVATE gyldan_cowar_native GTest::gtest_main)
gtest_discover_tests(cowar_tests)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_test(NAME cowar.cli COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/roundtrip.py $<TARGET_FILE:cowar>)
if(APPLE)
    add_test(NAME cowar.apfs COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/apfs_roundtrip.py $<TARGET_FILE:cowar>)
    set_tests_properties(cowar.apfs PROPERTIES SKIP_RETURN_CODE 77)
endif()
if(PROJECT_IS_TOP_LEVEL)
    add_test(NAME cowar.install_consumer COMMAND ${CMAKE_COMMAND}
        "-Dproject_build=${PROJECT_BINARY_DIR}" "-Dfixture=${CMAKE_CURRENT_SOURCE_DIR}/consumer"
        "-Dwork=${CMAKE_CURRENT_BINARY_DIR}/installed-$<CONFIG>" "-Dconfig=$<CONFIG>"
        "-Dgenerator=${CMAKE_GENERATOR}" "-Darchitecture=${CMAKE_GENERATOR_PLATFORM}"
        "-Dcowar_source=${PROJECT_SOURCE_DIR}" "-Dcxx_flags=${CMAKE_CXX_FLAGS}"
        "-Dlinker_flags=${CMAKE_EXE_LINKER_FLAGS}" "-Dtoolset=${CMAKE_GENERATOR_TOOLSET}" "-Dcompiler=${CMAKE_CXX_COMPILER}"
        "-Dosx_arch=${CMAKE_OSX_ARCHITECTURES}" "-Dbase_config=${gyldan-base_DIR}"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/install_consumer.cmake)
endif()
