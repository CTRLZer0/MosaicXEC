cmake_minimum_required(VERSION 3.24)
project(MosaicXECConsumer LANGUAGES CXX)

find_package(MosaicXEC CONFIG REQUIRED)

add_executable(mosaicxec_package_consumer main.cpp)
target_compile_features(mosaicxec_package_consumer PRIVATE cxx_std_20)
target_link_libraries(mosaicxec_package_consumer PRIVATE mosaicxec::core)
