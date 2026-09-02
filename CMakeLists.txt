cmake_minimum_required(VERSION 3.24)

project(MosaicXEC VERSION 0.1.0 LANGUAGES CXX)

option(MOSAICXEC_BUILD_TESTS "Build MosaicXEC contract tests" ON)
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
    src/XECTranslationImage.cpp
    src/XECExecutor.cpp
    src/XECMemoizedExecutor.cpp
    src/XECRegionOptimizer.cpp
    src/XECExecutionPlanCache.cpp
    src/XECRegionResultCache.cpp
    src/XECReplicatedExecutor.cpp
    src/XECWaveKernelPlan.cpp
    src/XECCanonicalKernelPlan.cpp
    src/XECCanonicalAOTExecutor.cpp
    src/XECCanonicalCoverage.cpp
    src/XECExecutionEngine.cpp
    src/XECVectorState.cpp
    src/XECVectorKernelExecutor.cpp
    src/XECPackedSIMDExecutor.cpp
    src/XECStaticStencil.cpp
    src/XECProfiler.cpp
    src/XECAdaptiveCostModel.cpp
    src/XECAdaptiveScheduler.cpp
    src/XECPersistentState.cpp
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
    add_executable(mosaicxec-cpu-bench tools/xec-cpu-bench/main.cpp)
    target_link_libraries(mosaicxec-cpu-bench PRIVATE mosaicxec::core)
    mosaicxec_warnings(mosaicxec-cpu-bench)

    add_executable(mosaicxec-vector-bench tools/xec-vector-bench/main.cpp)
    target_link_libraries(mosaicxec-vector-bench PRIVATE mosaicxec::core)
    mosaicxec_warnings(mosaicxec-vector-bench)

    add_executable(mosaicxec-packed-pair-bench tools/xec-packed-pair-bench/main.cpp)
    target_link_libraries(mosaicxec-packed-pair-bench PRIVATE mosaicxec::core)
    mosaicxec_warnings(mosaicxec-packed-pair-bench)

    add_executable(mosaicxec-canonical-aot-bench tools/xec-canonical-aot-bench/main.cpp)
    target_link_libraries(mosaicxec-canonical-aot-bench PRIVATE mosaicxec::core)
    mosaicxec_warnings(mosaicxec-canonical-aot-bench)

    add_executable(mosaicxec-native-reference-bench tools/xec-native-reference-bench/main.cpp)
    target_link_libraries(mosaicxec-native-reference-bench PRIVATE mosaicxec::core)
    mosaicxec_warnings(mosaicxec-native-reference-bench)

    if(TARGET mosaicxec_metal)
        add_executable(mosaicxec-bench tools/xec-bench/main.cpp)
        target_link_libraries(mosaicxec-bench PRIVATE mosaicxec::core mosaicxec::metal)
        mosaicxec_warnings(mosaicxec-bench)
    endif()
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
    add_test(NAME mosaicxec_execution_contracts COMMAND mosaicxec_execution_contracts)

    add_executable(mosaicxec_cpu_region_contracts tests/cpu_region_contracts.cpp)
    target_link_libraries(mosaicxec_cpu_region_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_cpu_region_contracts COMMAND mosaicxec_cpu_region_contracts)

    add_executable(mosaicxec_region_optimizer_contracts tests/region_optimizer_contracts.cpp)
    target_link_libraries(mosaicxec_region_optimizer_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_region_optimizer_contracts COMMAND mosaicxec_region_optimizer_contracts)

    add_executable(mosaicxec_execution_plan_cache_contracts tests/execution_plan_cache_contracts.cpp)
    target_link_libraries(mosaicxec_execution_plan_cache_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_execution_plan_cache_contracts COMMAND mosaicxec_execution_plan_cache_contracts)

    add_executable(mosaicxec_static_stencil_contracts tests/static_stencil_contracts.cpp)
    target_link_libraries(mosaicxec_static_stencil_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_static_stencil_contracts COMMAND mosaicxec_static_stencil_contracts)

    add_executable(mosaicxec_replicated_executor_contracts tests/replicated_executor_contracts.cpp)
    target_link_libraries(mosaicxec_replicated_executor_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_replicated_executor_contracts COMMAND mosaicxec_replicated_executor_contracts)

    add_executable(mosaicxec_vector_kernel_contracts tests/vector_kernel_contracts.cpp)
    target_link_libraries(mosaicxec_vector_kernel_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_vector_kernel_contracts COMMAND mosaicxec_vector_kernel_contracts)

    add_executable(mosaicxec_canonical_kernel_plan_contracts tests/canonical_kernel_plan_contracts.cpp)
    target_link_libraries(mosaicxec_canonical_kernel_plan_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_canonical_kernel_plan_contracts COMMAND mosaicxec_canonical_kernel_plan_contracts)

    add_executable(mosaicxec_canonical_aot_executor_contracts tests/canonical_aot_executor_contracts.cpp)
    target_link_libraries(mosaicxec_canonical_aot_executor_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_canonical_aot_executor_contracts COMMAND mosaicxec_canonical_aot_executor_contracts)

    add_executable(mosaicxec_canonical_coverage_contracts tests/canonical_coverage_contracts.cpp)
    target_link_libraries(mosaicxec_canonical_coverage_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_canonical_coverage_contracts COMMAND mosaicxec_canonical_coverage_contracts)

    add_executable(mosaicxec_execution_engine_contracts tests/execution_engine_contracts.cpp)
    target_link_libraries(mosaicxec_execution_engine_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_execution_engine_contracts COMMAND mosaicxec_execution_engine_contracts)

    add_executable(mosaicxec_packed_vector_state_contracts tests/packed_vector_state_contracts.cpp)
    target_link_libraries(mosaicxec_packed_vector_state_contracts PRIVATE mosaicxec::core)
    add_test(NAME mosaicxec_packed_vector_state_contracts COMMAND mosaicxec_packed_vector_state_contracts)
endif()
