# high-frequency-view: the lens and the DPX/EXR file viewer (GTK 3, X11/XWayland, OpenGL 3.3).
find_package(PkgConfig REQUIRED)
pkg_check_modules(HF_LINUX REQUIRED IMPORTED_TARGET gtk+-3.0 x11 xext xcomposite xdamage egl opengl)
add_executable(hfview app.cpp lens.cpp filter.cpp)
target_compile_options(hfview PRIVATE -Wall)
target_link_libraries(hfview PRIVATE hf_engine hf_image_io PkgConfig::HF_LINUX)
set_target_properties(hfview PROPERTIES OUTPUT_NAME "high-frequency-view")
install(TARGETS hfview RUNTIME DESTINATION bin)
install(FILES high-frequency-view.desktop DESTINATION share/applications)
