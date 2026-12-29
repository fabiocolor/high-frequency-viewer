# Windows viewer (hfview.exe): Explorer's "Open in High frequency view".
include(FetchContent)
# zlib for ZIP-compressed OpenEXR, pinned to the 1.3.1 release tarball.
FetchContent_Declare(zlib
  URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
  URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
  DOWNLOAD_EXTRACT_TIMESTAMP TRUE
  SOURCE_SUBDIR do-not-add)  # sources only; built below as one static library
FetchContent_MakeAvailable(zlib)
file(GLOB HF_ZLIB_SOURCES ${zlib_SOURCE_DIR}/*.c)
add_library(hf_zlib STATIC ${HF_ZLIB_SOURCES})
target_include_directories(hf_zlib PUBLIC ${zlib_SOURCE_DIR})
target_compile_definitions(hf_zlib PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
target_compile_options(hf_zlib PRIVATE /W0)

add_library(hf_image_io STATIC
  ${PROJECT_SOURCE_DIR}/third_party/adr-image-io/image_io.cpp
  ${PROJECT_SOURCE_DIR}/third_party/adr-image-io/exr_piz.cpp)
target_include_directories(hf_image_io PUBLIC ${PROJECT_SOURCE_DIR}/third_party/adr-image-io)
target_compile_definitions(hf_image_io PRIVATE ADR_CLI_HAVE_ZLIB=1 _CRT_SECURE_NO_WARNINGS)
target_link_libraries(hf_image_io PRIVATE hf_zlib)

add_executable(hfview WIN32 hfview.cpp lens.cpp hfview.rc hfview.manifest)
target_compile_definitions(hfview PRIVATE UNICODE _UNICODE)
target_link_libraries(hfview PRIVATE hf_engine hf_image_io dwmapi shell32 ole32 oleaut32 comdlg32 d3d11 dxgi d3dcompiler)
set_target_properties(hfview PROPERTIES OUTPUT_NAME "HighFrequencyView")

# Reads frames through the viewer's own code path (sequence + image IO + engine) for tests.
add_executable(hfview_probe probe.cpp)
target_compile_definitions(hfview_probe PRIVATE UNICODE _UNICODE)
target_link_libraries(hfview_probe PRIVATE hf_engine hf_image_io)
