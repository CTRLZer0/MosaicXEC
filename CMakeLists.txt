cmake_minimum_required(VERSION 3.24)

project(MosaicXEC VERSION 0.1.0 LANGUAGES CXX)

option(MOSAICXEC_BUILD_TESTS "Build MosaicXEC contract tests" ON)
option(MOSAICXEC_BUILD_METAL "Build Apple Metal execution tiers" ${APPLE})
option(MOSAICXEC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

add_library(mosaicxec_core
    src/XIRAnalysis.cpp
    src/XIRRegisterUsage.cpp
    src/XIRLiveness.cpp
    src/XIRDataflow.cpp
    src/XIRMemoryFootprint.cpp
    src/XECHostServices.cpp
)
add_library(mosaicxec::core ALIAS mosaicxec_core)

target_compile_features(mosaicxec_core PUBLIC cxx_std_20)
target_include_directories(mosaicxec_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

if(MSVC)
    target_compile_options(mosaicxec_core PRIVATE /W4)
    if(MOSAICXEC_WARNINGS_AS_ERRORS)
        target_compile_options(mosaicxec_core PRIVATE /WX)
    endif()
else()
    target_compile_options(mosaicxec_core PRIVATE -Wall -Wextra -Wpedantic)
    if(MOSAICXEC_WARNINGS_AS_ERRORS)
        target_compile_options(mosaicxec_core PRIVATE -Werror)
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS mosaicxec_core EXPORT MosaicXECTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT MosaicXECTargets
    FILE MosaicXECTargets.cmake
    NAMESPACE mosaicxec::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/MosaicXEC)

if(MOSAICXEC_BUILD_TESTS)
    enable_testing()
    add_executable(mosaicxec_core_contracts tests/core_contracts.cpp)
    target_link_libraries(mosaicxec_core_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_core_contracts COMMAND mosaicxec_core_contracts)

    add_executable(mosaicxec_host_services_contracts tests/host_services_contracts.cpp)
    target_link_libraries(mosaicxec_host_services_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_host_services_contracts COMMAND mosaicxec_host_services_contracts)
endif()
