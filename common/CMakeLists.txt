# Shared by the macOS and Linux programs: the image reader, zlib and the test probe.
include(FetchContent)
# zlib for ZIP-compressed OpenEXR, pinned to the 1.3.1 release tarball (as in windows/viewer).
FetchContent_Declare(zlib
  URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
  URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR do-not-add)
FetchContent_MakeAvailable(zlib)
file(GLOB HF_ZLIB_SOURCES ${zlib_SOURCE_DIR}/*.c)
add_library(hf_zlib STATIC ${HF_ZLIB_SOURCES})
target_include_directories(hf_zlib PUBLIC ${zlib_SOURCE_DIR})
target_compile_definitions(hf_zlib PRIVATE HAVE_UNISTD_H=1)
target_compile_options(hf_zlib PRIVATE -w)

add_library(hf_image_io STATIC
  ${PROJECT_SOURCE_DIR}/third_party/adr-image-io/image_io.cpp
  ${PROJECT_SOURCE_DIR}/third_party/adr-image-io/exr_piz.cpp)
target_include_directories(hf_image_io PUBLIC ${PROJECT_SOURCE_DIR}/third_party/adr-image-io)
target_compile_definitions(hf_image_io PRIVATE ADR_CLI_HAVE_ZLIB=1)
target_link_libraries(hf_image_io PRIVATE hf_zlib)

add_executable(hfview_probe probe.cpp)
target_link_libraries(hfview_probe PRIVATE hf_engine hf_image_io)
