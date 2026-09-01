cmake_minimum_required(VERSION 3.24)

project(MosaicXEC VERSION 0.1.0 LANGUAGES CXX)

option(MOSAICXEC_BUILD_TESTS "Build MosaicXEC contract tests" ON)
option(MOSAICXEC_BUILD_DBT "Build the reusable DBT frontend contracts" ON)
option(MOSAICXEC_BUILD_METAL "Build Apple Metal execution tiers" ${APPLE})
option(MOSAICXEC_BUILD_BENCHMARKS "Build MosaicXEC benchmark tools" OFF)
option(MOSAICXEC_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

add_library(mosaicxec_core
    src/XIRAnalysis.cpp
    src/XIRRegisterUsage.cpp
    src/XIRLiveness.cpp
    src/XIRDataflow.cpp
    src/XIRMemoryFootprint.cpp
    src/XECHostServices.cpp
    src/XECTranslationCache.cpp
    src/XECExecutor.cpp
    src/XECProfiler.cpp
    src/XECAdaptiveCostModel.cpp
    src/XECAdaptiveScheduler.cpp
    src/XECBatchGeometry.cpp
    src/XECHotBlockAdmission.cpp
    src/XECInFlightOwnership.cpp
    src/XECMemoryHazardTracker.cpp
    src/XECStitchPlan.cpp
    src/XECStitchCache.cpp
    src/XECTraceProfiler.cpp
    src/XECTracePlanner.cpp
    src/XECTraceMaterializer.cpp
    src/XECVirtualJIT.cpp
    src/XECJITBridge.cpp
    src/XECARM64Gateway.cpp
)
add_library(mosaicxec::core ALIAS mosaicxec_core)
set_target_properties(mosaicxec_core PROPERTIES EXPORT_NAME core)
target_compile_features(mosaicxec_core PUBLIC cxx_std_20)
target_include_directories(mosaicxec_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

if(MOSAICXEC_BUILD_DBT)
    add_library(mosaicxec_dbt src/TranslationEngine.cpp)
    add_library(mosaicxec::dbt ALIAS mosaicxec_dbt)
    set_target_properties(mosaicxec_dbt PROPERTIES EXPORT_NAME dbt)
    target_compile_features(mosaicxec_dbt PUBLIC cxx_std_20)
    target_include_directories(mosaicxec_dbt PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
    target_link_libraries(mosaicxec_dbt PUBLIC mosaicxec::core)
endif()

if(MOSAICXEC_BUILD_METAL)
    add_library(mosaicxec_metal
        src/metal/MetalHotBlock.cpp
        src/metal/XECAdaptiveMetalBridge.cpp)
    add_library(mosaicxec::metal ALIAS mosaicxec_metal)
    set_target_properties(mosaicxec_metal PROPERTIES EXPORT_NAME metal)
    target_compile_features(mosaicxec_metal PUBLIC cxx_std_20)
    target_include_directories(mosaicxec_metal PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
    target_link_libraries(mosaicxec_metal PUBLIC mosaicxec::core)

    if(APPLE)
        enable_language(OBJCXX)
        include(CheckOBJCXXSourceCompiles)
        set(CMAKE_REQUIRED_FLAGS "-fobjc-arc")
        set(CMAKE_REQUIRED_LIBRARIES "-framework Metal;-framework Foundation")
        check_objcxx_source_compiles([[#import <Metal/Metal.h>
int main() {
#if __has_include(<Metal/Metal.h>)
    id<MTL4CommandQueue> q = nil;
    id<MTL4CommandAllocator> a = nil;
    id<MTL4CommandBuffer> b = nil;
    (void)q; (void)a; (void)b;
    return 0;
#else
    return 1;
#endif
}]] MOSAICXEC_SDK_HAS_METAL4)
        unset(CMAKE_REQUIRED_FLAGS)
        unset(CMAKE_REQUIRED_LIBRARIES)

        target_sources(mosaicxec_metal PRIVATE
            src/metal/MetalExecutionCapabilities.mm
            src/metal/MetalExecutionSessionV3.mm
            src/metal/MetalExecutionSessionV3Factory.cpp
            src/metal/MetalStitchCompiler.mm)
        if(MOSAICXEC_SDK_HAS_METAL4)
            target_sources(mosaicxec_metal PRIVATE src/metal/Metal4SubmissionRuntime.mm)
            target_compile_definitions(mosaicxec_metal PRIVATE MOSAIC_HAS_METAL4_XEC=1)
        else()
            target_sources(mosaicxec_metal PRIVATE src/metal/Metal4SubmissionRuntimeUnavailable.cpp)
            target_compile_definitions(mosaicxec_metal PRIVATE MOSAIC_HAS_METAL4_XEC=0)
        endif()
        set_source_files_properties(
            src/metal/MetalExecutionCapabilities.mm
            src/metal/MetalExecutionSessionV3.mm
            src/metal/MetalStitchCompiler.mm
            src/metal/Metal4SubmissionRuntime.mm
            PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        target_link_libraries(mosaicxec_metal PRIVATE "-framework Foundation" "-framework Metal")
    else()
        target_sources(mosaicxec_metal PRIVATE
            src/metal/GPUExecutionEngineUnavailable.cpp
            src/metal/Metal4SubmissionRuntimeUnavailable.cpp
            src/metal/MetalStitchCompilerUnavailable.cpp)
        target_compile_definitions(mosaicxec_metal PRIVATE MOSAIC_HAS_METAL4_XEC=0)
    endif()
endif()

function(mosaicxec_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
        if(MOSAICXEC_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        if(MOSAICXEC_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()
mosaicxec_warnings(mosaicxec_core)
if(TARGET mosaicxec_dbt)
    mosaicxec_warnings(mosaicxec_dbt)
endif()
if(TARGET mosaicxec_metal)
    mosaicxec_warnings(mosaicxec_metal)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(MOSAICXEC_INSTALL_CMAKEDIR "${CMAKE_INSTALL_LIBDIR}/cmake/MosaicXEC")
configure_package_config_file(cmake/MosaicXECConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/MosaicXECConfig.cmake"
    INSTALL_DESTINATION "${MOSAICXEC_INSTALL_CMAKEDIR}")
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/MosaicXECConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}" COMPATIBILITY SameMajorVersion)

set(_mosaicxec_install_targets mosaicxec_core)
if(TARGET mosaicxec_dbt)
    list(APPEND _mosaicxec_install_targets mosaicxec_dbt)
endif()
if(TARGET mosaicxec_metal)
    list(APPEND _mosaicxec_install_targets mosaicxec_metal)
endif()
install(TARGETS ${_mosaicxec_install_targets} EXPORT MosaicXECTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT MosaicXECTargets FILE MosaicXECTargets.cmake
    NAMESPACE mosaicxec:: DESTINATION "${MOSAICXEC_INSTALL_CMAKEDIR}")
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/MosaicXECConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/MosaicXECConfigVersion.cmake"
    DESTINATION "${MOSAICXEC_INSTALL_CMAKEDIR}")

if(MOSAICXEC_BUILD_BENCHMARKS)
    if(NOT TARGET mosaicxec_metal)
        message(FATAL_ERROR "MOSAICXEC_BUILD_BENCHMARKS requires MOSAICXEC_BUILD_METAL")
    endif()
    add_executable(mosaicxec-bench tools/xec-bench/main.cpp)
    target_link_libraries(mosaicxec-bench PRIVATE mosaicxec::core mosaicxec::metal)
    mosaicxec_warnings(mosaicxec-bench)
endif()

if(MOSAICXEC_BUILD_TESTS)
    enable_testing()
    add_executable(mosaicxec_core_contracts tests/core_contracts.cpp)
    target_link_libraries(mosaicxec_core_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_core_contracts COMMAND mosaicxec_core_contracts)

    add_executable(mosaicxec_host_services_contracts tests/host_services_contracts.cpp)
    target_link_libraries(mosaicxec_host_services_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_host_services_contracts COMMAND mosaicxec_host_services_contracts)

    add_executable(mosaicxec_translation_cache_contracts tests/translation_cache_contracts.cpp)
    target_link_libraries(mosaicxec_translation_cache_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_translation_cache_contracts COMMAND mosaicxec_translation_cache_contracts)

    add_executable(mosaicxec_execution_contracts tests/execution_contracts.cpp)
    target_link_libraries(mosaicxec_execution_contracts PRIVATE mosaicxec::core)
    if(TARGET mosaicxec_dbt)
        target_link_libraries(mosaicxec_execution_contracts PRIVATE mosaicxec::dbt)
        target_compile_definitions(mosaicxec_execution_contracts PRIVATE MOSAICXEC_HAS_DBT=1)
    else()
        target_compile_definitions(mosaicxec_execution_contracts PRIVATE MOSAICXEC_HAS_DBT=0)
    endif()
    add_test(NAME mosaicxec_execution_contracts COMMAND mosaicxec_execution_contracts)
endif()
