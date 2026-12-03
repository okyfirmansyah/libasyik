cmake_minimum_required(VERSION 3.14)

# include/libasyik/version.hpp is the one place the version is set
file(STRINGS ${CMAKE_CURRENT_LIST_DIR}/include/libasyik/version.hpp LIBASYIK_VERSION_DEFINES
     REGEX "#define LIBASYIK_VERSION_(MAJOR|MINOR|PATCH) ")
string(REGEX REPLACE "[^;]*_(MAJOR|MINOR|PATCH) +([0-9]+)" "\\2" LIBASYIK_VERSION_PARTS "${LIBASYIK_VERSION_DEFINES}")
string(REPLACE ";" "." LIBASYIK_VERSION "${LIBASYIK_VERSION_PARTS}")
project(libasyik VERSION ${LIBASYIK_VERSION})

# CMAKE_INSTALL_INCLUDEDIR and CMAKE_INSTALL_LIBDIR, used by install() below
include(GNUInstallDirs)

SET(LIBASYIK_ENABLE_SOCI ON CACHE BOOL "Libasyik Enable SOCI")
SET(LIBASYIK_ENABLE_SSL_SERVER ON CACHE BOOL "Libasyik Enable SSL/HTTPS Server Support")

# Instrument both the library and the tests for gcov/lcov. The library must be
# instrumented too, otherwise src/*.cpp never shows up in the coverage report.
# -fprofile-update=atomic: counters are hit from many threads (async() worker
# pool, multi-service tests); plain counters race and go negative.
option(LIBASYIK_ENABLE_COVERAGE "Build libasyik and its tests with coverage instrumentation" OFF)
if(LIBASYIK_ENABLE_COVERAGE AND NOT MSVC)
    set(LIBASYIK_COVERAGE_FLAGS -O0 -g --coverage -fprofile-update=atomic)
endif()

# "address" or "thread". Needs a Boost built with the same sanitizer, see
# tools/build_sanitizer_boost.sh: an ordinary Boost.Context switches stacks
# without telling the sanitizer, which then crashes or reports nonsense.
set(LIBASYIK_SANITIZER "" CACHE STRING "Build with a sanitizer: address or thread")
if(LIBASYIK_SANITIZER)
    if(LIBASYIK_SANITIZER STREQUAL "address")
        add_compile_definitions(BOOST_USE_ASAN)
    elseif(LIBASYIK_SANITIZER STREQUAL "thread")
        add_compile_definitions(BOOST_USE_TSAN)
        add_compile_options(
            $<$<COMPILE_LANGUAGE:CXX>:--include=${CMAKE_CURRENT_SOURCE_DIR}/tools/tsan_gcc10.hpp>)
    else()
        message(FATAL_ERROR "LIBASYIK_SANITIZER must be address or thread")
    endif()
    add_compile_definitions(BOOST_USE_UCONTEXT)
    add_compile_options(-fsanitize=${LIBASYIK_SANITIZER} -fno-omit-frame-pointer -g -O1)
    add_link_options(-fsanitize=${LIBASYIK_SANITIZER})
endif()

add_subdirectory(src)

# Unit tests, with the bundled Catch2 (the SQL cases need a PostgreSQL server).
# On by default only when libasyik is the top-level project, not when it is
# pulled in with add_subdirectory() or FetchContent.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(LIBASYIK_IS_TOP_LEVEL ON)
else()
    set(LIBASYIK_IS_TOP_LEVEL OFF)
endif()
option(LIBASYIK_BUILD_TESTS "Build the libasyik_test executable and the bundled Catch2" ${LIBASYIK_IS_TOP_LEVEL})
if(LIBASYIK_BUILD_TESTS)
    add_subdirectory(external/Catch2)
    add_subdirectory(tests)
endif()

# Optional soak (long-running stability) test executable, run locally:
#   cmake -DLIBASYIK_BUILD_SOAK=ON ..  &&  ./tests/soak/libasyik_soak --help
option(LIBASYIK_BUILD_SOAK "Build the libasyik_soak stability test executable" OFF)
if(LIBASYIK_BUILD_SOAK)
    add_subdirectory(tests/soak)
endif()

# Optional benchmark executables (built in Release/-O3 regardless of parent build type)
# Enable with:  cmake -DLIBASYIK_BUILD_BENCHMARKS=ON ..
option(LIBASYIK_BUILD_BENCHMARKS "Build HTTP benchmark server executables" OFF)
if(LIBASYIK_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()

target_include_directories(${PROJECT_NAME} PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/include>"
                                                  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")

target_include_directories(${PROJECT_NAME} INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/include>"
                                                     "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")

# aixlog and cppcodec are header-only and used by libasyik's public headers
# (service.hpp, internal/digestauth.hpp), so consumers need them too: from the
# source tree when libasyik is added with add_subdirectory(), from the
# installed copy (see install() below) after find_package().
target_include_directories(${PROJECT_NAME} PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/external/aixlog/include>"
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_LIST_DIR}/external/cppcodec>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/${PROJECT_NAME}/external>")

target_compile_features(${PROJECT_NAME} PUBLIC cxx_std_17)

install(
  TARGETS ${PROJECT_NAME}
  EXPORT ${PROJECT_NAME}
  DESTINATION  "${CMAKE_INSTALL_LIBDIR}"
)

install(
    DIRECTORY ${PROJECT_SOURCE_DIR}/include/
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

install(
    DIRECTORY ${PROJECT_SOURCE_DIR}/external/aixlog/include/
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/${PROJECT_NAME}/external/"
)

install(
    DIRECTORY ${PROJECT_SOURCE_DIR}/external/cppcodec/
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/${PROJECT_NAME}/external/"
)

# The config finds libasyik's dependencies for the consumer, which depend on
# the build options; the version file makes find_package(libasyik 1.10) work.
include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${PROJECT_NAME}-config.cmake.in
    ${PROJECT_BINARY_DIR}/${PROJECT_NAME}-config.cmake
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${PROJECT_NAME}"
)
write_basic_package_version_file(
    ${PROJECT_BINARY_DIR}/${PROJECT_NAME}-config-version.cmake
    COMPATIBILITY SameMajorVersion
)
install(
    FILES ${PROJECT_BINARY_DIR}/${PROJECT_NAME}-config.cmake
          ${PROJECT_BINARY_DIR}/${PROJECT_NAME}-config-version.cmake
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${PROJECT_NAME}"
)

# Not libasyik.cmake: the exported file loads its per-configuration parts with
# a libasyik-*.cmake glob, which would pick up the config files above too
install(
    EXPORT ${PROJECT_NAME}
    FILE ${PROJECT_NAME}-targets.cmake
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/${PROJECT_NAME}"
)