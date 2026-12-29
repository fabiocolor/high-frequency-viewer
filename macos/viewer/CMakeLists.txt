# HighFrequencyView.app: the menu-bar lens and the DPX/EXR file viewer.
add_executable(hfview MACOSX_BUNDLE main.mm lens.mm filter.mm viewer.mm)
target_compile_options(hfview PRIVATE -fobjc-arc -Wall)
target_link_libraries(hfview PRIVATE hf_engine hf_image_io "-framework AppKit" "-framework Carbon" "-framework CoreMedia"
  "-framework CoreVideo" "-framework IOSurface" "-framework Metal" "-framework QuartzCore" "-framework ScreenCaptureKit"
  "-framework ServiceManagement" "-framework UniformTypeIdentifiers")
set_target_properties(hfview PROPERTIES
  OUTPUT_NAME "HighFrequencyView"
  MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in)
