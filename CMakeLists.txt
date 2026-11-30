cmake_minimum_required(VERSION 3.16)
project(pyr53 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(PYR53_NATIVE "Enable -march=native (AVX2 on x86_64)" ON)
option(PYR53_SCALAR_ONLY "Force portable scalar fallback" OFF)

set(FSE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fse)
set(FSE_SRCS
    ${FSE_DIR}/entropy_common.c
    ${FSE_DIR}/fse_compress.c
    ${FSE_DIR}/fse_decompress.c
    ${FSE_DIR}/fseU16.c
    ${FSE_DIR}/hist.c
    ${FSE_DIR}/debug.c
)

add_library(pyr53_lib STATIC src/pyr53.cpp ${FSE_SRCS})
target_include_directories(pyr53_lib PUBLIC include PRIVATE src ${FSE_DIR})
target_compile_definitions(pyr53_lib PRIVATE FSEU16_MAX_SYMBOL_VALUE=1023)
if(PYR53_SCALAR_ONLY)
    target_compile_definitions(pyr53_lib PRIVATE PYR53_SCALAR_ONLY)
elseif(PYR53_NATIVE AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(pyr53_lib PRIVATE -O3 -march=native)
endif()

add_executable(pyr53 src/pyr53_cli.cpp)
target_link_libraries(pyr53 PRIVATE pyr53_lib)
target_include_directories(pyr53 PRIVATE src)

enable_testing()
add_executable(test_roundtrip tests/test_roundtrip.cpp)
target_link_libraries(test_roundtrip PRIVATE pyr53_lib)
add_test(NAME roundtrip COMMAND test_roundtrip)
