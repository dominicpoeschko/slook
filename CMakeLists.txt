cmake_minimum_required(VERSION 3.28)

# The version is the release: a push to master with one that has no tag yet offers it (.github/workflows/ci.yml).
project(slook VERSION 0.1.0 LANGUAGES CXX)

# aglio (and glaze behind it) from its master, unless the project brought it already: a firmware has it from uc_log, which
# it adds before slook. A FETCHCONTENT_SOURCE_DIR_AGLIO (a local checkout) decides which one.
if(NOT TARGET aglio::aglio)
    include(FetchContent)
    FetchContent_Declare(
        cmake_helpers
        GIT_REPOSITORY https://github.com/dominicpoeschko/cmake_helpers.git
        GIT_TAG master)
    FetchContent_MakeAvailable(cmake_helpers)

    include(${cmake_helpers_SOURCE_DIR}/FindOrFetch.cmake)

    find_or_fetch_package(
        aglio
        GIT_REPOSITORY
        https://github.com/dominicpoeschko/aglio.git
        GIT_TAG
        master)
endif()

add_library(slook INTERFACE)
target_include_directories(slook INTERFACE src)
# aglio needs C++23 (std::expected in the packager, glaze reflection).
target_compile_features(slook INTERFACE cxx_std_23)
target_link_libraries(slook INTERFACE aglio::aglio)

add_library(slook::slook ALIAS slook)

# slook::kvasir_net: slook over the Kvasir network stack (src/slook/kvasir_net.hpp: Kvasir::Net's UDP sockets, the SDK's
# StaticFunction/StaticString/StaticVector), for a firmware that has kvasir_devices (kvasir::devices carries
# Kvasir::Net).
add_library(slook_kvasir_net INTERFACE)
target_link_libraries(slook_kvasir_net INTERFACE slook kvasir::devices)
add_library(slook::kvasir_net ALIAS slook_kvasir_net)
