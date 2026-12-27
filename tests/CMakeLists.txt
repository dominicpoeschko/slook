# slook's host tests: cmake -S tests -B build/tests -G Ninja && cmake --build build/tests && ctest --test-dir
# build/tests
#
# A project of its own, so a lone checkout builds it: slook from the directory above, which fetches aglio; Kvasir_SDK -
# its static containers and StaticFunction, the firmware's side of the test, and its warning list - as the sibling
# checkout, KVASIR_ROOT, else a shallow clone (headers only, nothing of it is built).
cmake_minimum_required(VERSION 3.28)

project(slook_tests LANGUAGES CXX)

# no C++ modules here; without this CMake 3.28+ scans and builds `import std` for gcc 16 (its std.cc warns -Wundef)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

include(FetchContent)

if(NOT KVASIR_ROOT)
    get_filename_component(beside "${CMAKE_CURRENT_LIST_DIR}/../../Kvasir_SDK" ABSOLUTE)
    if(IS_DIRECTORY "${beside}/src/kvasir")
        set(KVASIR_ROOT "${beside}")
    else()
        FetchContent_Declare(
            kvasir_sdk
            GIT_REPOSITORY https://github.com/kvasir-io/Kvasir_SDK.git
            GIT_TAG master
            GIT_SHALLOW TRUE
            GIT_SUBMODULES "" SOURCE_SUBDIR fetch-only)
        FetchContent_MakeAvailable(kvasir_sdk)
        set(KVASIR_ROOT "${kvasir_sdk_SOURCE_DIR}")
    endif()
endif()
message(STATUS "slook tests: KVASIR_ROOT=${KVASIR_ROOT}")

add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/.. ${CMAKE_BINARY_DIR}/slook_build)

enable_testing()

add_executable(slook_test slook_test.cpp)
target_include_directories(slook_test SYSTEM PRIVATE ${KVASIR_ROOT}/src)
target_link_libraries(slook_test PRIVATE slook::slook)
# The firmware's warnings and language settings (no exceptions, no RTTI); on clang ASan and UBSan. Less
# -Wlifetime-safety-invalidation, as aglio's own build has it (cmake_helpers' list): clang 23 calls any mutation of a
# container parameter an invalidation, so aglio::encode's `out.resize(n)` before `out.size()` warns.
include(${KVASIR_ROOT}/cmake/kvasir_warnings.cmake)
kvasir_host_test_flags(slook_test CLANG_OPTIONS -Wno-lifetime-safety-invalidation)
add_test(NAME slook_test COMMAND slook_test)
set_tests_properties(slook_test PROPERTIES ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")

# The PC's side, slook/boost_asio.hpp: Boost.Asio where it is installed, as the header itself chooses, else the
# standalone asio, fetched. It needs exceptions, so not the firmware's language settings above.
find_path(slook_boost_include boost/asio.hpp)
find_package(Threads REQUIRED)
add_executable(slook_asio_test slook_asio_test.cpp)
target_link_libraries(slook_asio_test PRIVATE slook::slook Threads::Threads)
if(NOT slook_boost_include)
    FetchContent_Declare(
        asio
        GIT_REPOSITORY https://github.com/chriskohlhoff/asio.git
        GIT_TAG asio-1-40-0
        GIT_SHALLOW TRUE
        SOURCE_SUBDIR fetch-only)
    FetchContent_MakeAvailable(asio)
    target_include_directories(slook_asio_test SYSTEM PRIVATE ${asio_SOURCE_DIR}/include)
endif()
target_compile_options(slook_asio_test PRIVATE -Wall -Wextra)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(sanitizers -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_compile_options(slook_asio_test PRIVATE ${sanitizers} -g)
    target_link_options(slook_asio_test PRIVATE ${sanitizers})
endif()
add_test(NAME slook_asio_test COMMAND slook_asio_test)
