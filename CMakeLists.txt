cmake_minimum_required(VERSION 3.28)
project(cotw_fsr VERSION 1.0.0 LANGUAGES CXX RC ASM_MASM)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "The game is 64-bit: configure with -A x64.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)

set(AMD_FSR ${CMAKE_SOURCE_DIR}/third_party/amd-fsr)
set(AMD_FSR_DLLS ${AMD_FSR}/bin/amd_fidelityfx_loader_dx12.dll ${AMD_FSR}/bin/amd_fidelityfx_upscaler_dx12.dll)

# The compute shaders (the depth copy, and the sRGB encode after FSR 3), compiled to headers at build time.
find_program(FXC fxc REQUIRED
  HINTS "$ENV{WindowsSdkVerBinPath}/x64" "C:/Program Files (x86)/Windows Kits/10/bin/${CMAKE_VS_WINDOWS_TARGET_PLATFORM_VERSION}/x64")
set(GEN ${CMAKE_BINARY_DIR}/generated)
add_custom_command(
  OUTPUT ${GEN}/depth_copy_cs.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}
  COMMAND ${FXC} /nologo /T cs_5_0 /E main /O3 /Vn g_depth_copy_cs /Fh ${GEN}/depth_copy_cs.h ${CMAKE_SOURCE_DIR}/src/depth_copy.hlsl
  DEPENDS ${CMAKE_SOURCE_DIR}/src/depth_copy.hlsl
  VERBATIM)
add_custom_command(
  OUTPUT ${GEN}/srgb_encode_cs.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${GEN}
  COMMAND ${FXC} /nologo /T cs_5_0 /E main /O3 /Vn g_srgb_encode_cs /Fh ${GEN}/srgb_encode_cs.h ${CMAKE_SOURCE_DIR}/src/srgb_encode.hlsl
  DEPENDS ${CMAKE_SOURCE_DIR}/src/srgb_encode.hlsl
  VERBATIM)

# Code with no D3D in it, shared by the mod and the tests.
add_library(cotw_core STATIC src/config.cpp src/frame_math.cpp src/log.cpp src/timing.cpp)
target_include_directories(cotw_core PUBLIC src)

# FSR on the mod's own D3D12 device.
add_library(cotw_upscaler STATIC src/upscaler.cpp ${GEN}/depth_copy_cs.h ${GEN}/srgb_encode_cs.h)
target_include_directories(cotw_upscaler PUBLIC src ${GEN} ${AMD_FSR}/api/include ${AMD_FSR}/upscalers/include)
target_link_libraries(cotw_upscaler PUBLIC cotw_core d3d11 d3d12 dxgi dxguid)

# The function-table hooks, linked into the mod and into frame_test.
add_library(cotw_hooks STATIC src/hooks.cpp src/label.cpp)
target_link_libraries(cotw_hooks PUBLIC cotw_upscaler gdi32)
target_compile_definitions(cotw_hooks PRIVATE COTW_FSR_VERSION="${PROJECT_VERSION}")

# The mod: a d3d11.dll the game loads from its own folder instead of the system one.
configure_file(src/version.rc.in ${GEN}/version.rc @ONLY)
add_library(cotw_fsr SHARED src/proxy.cpp src/proxy_thunks.asm src/d3d11.def ${GEN}/version.rc)
set_target_properties(cotw_fsr PROPERTIES OUTPUT_NAME d3d11)
target_link_libraries(cotw_fsr PRIVATE cotw_hooks)
add_custom_command(TARGET cotw_fsr POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${AMD_FSR_DLLS} $<TARGET_FILE_DIR:cotw_fsr>
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/cotw-fsr.ini $<TARGET_FILE_DIR:cotw_fsr>
  VERBATIM)

# The player's folder: cmake --install build --config Release --prefix dist
install(TARGETS cotw_fsr RUNTIME DESTINATION .)
install(FILES ${AMD_FSR_DLLS} cotw-fsr.ini packaging/INSTALL.txt DESTINATION .)
install(FILES ${AMD_FSR}/license.md DESTINATION . RENAME AMD-FSR-LICENSE.txt)
install(FILES LICENSE DESTINATION . RENAME LICENSE.txt)

# The release zip, with the player's files at its root: cpack -C Release --config build/CPackConfig.cmake
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME "COTW-FSR-${PROJECT_VERSION}")
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
set(CPACK_PACKAGE_DIRECTORY ${CMAKE_BINARY_DIR}/package)
include(CPack)

enable_testing()

add_executable(proxy_test tests/proxy_test.cpp)
target_link_libraries(proxy_test PRIVATE version d3d12)
target_compile_definitions(proxy_test PRIVATE COTW_FSR_VERSION="${PROJECT_VERSION}")
add_dependencies(proxy_test cotw_fsr)
add_test(NAME proxy_test COMMAND proxy_test $<TARGET_FILE:cotw_fsr>)

add_executable(math_test tests/math_test.cpp)
target_link_libraries(math_test PRIVATE cotw_core)
add_test(NAME math_test COMMAND math_test)

add_executable(config_test tests/config_test.cpp)
target_link_libraries(config_test PRIVATE cotw_core)
add_test(NAME config_test COMMAND config_test)

add_executable(timing_test tests/timing_test.cpp)
target_link_libraries(timing_test PRIVATE cotw_core)
add_test(NAME timing_test COMMAND timing_test)

# Needs a D3D12 graphics card; exits 77 (skipped) on a machine without one.
add_executable(upscaler_test tests/upscaler_test.cpp)
target_link_libraries(upscaler_test PRIVATE cotw_upscaler)
add_custom_command(TARGET upscaler_test POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${AMD_FSR_DLLS} $<TARGET_FILE_DIR:upscaler_test>
  VERBATIM)
add_test(NAME upscaler_test COMMAND upscaler_test)
set_tests_properties(upscaler_test PROPERTIES SKIP_RETURN_CODE 77)

# The TAA -> FSR frame path on a real graphics card; exits 77 (skipped) without one.
add_executable(frame_test tests/frame_test.cpp)
target_link_libraries(frame_test PRIVATE cotw_hooks)
add_custom_command(TARGET frame_test POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${AMD_FSR_DLLS} $<TARGET_FILE_DIR:frame_test>
  VERBATIM)
add_test(NAME frame_test COMMAND frame_test)
set_tests_properties(frame_test PROPERTIES SKIP_RETURN_CODE 77)

add_executable(hooks_test tests/hooks_test.cpp)
target_include_directories(hooks_test PRIVATE src)
add_dependencies(hooks_test cotw_fsr)
add_test(NAME hooks_test COMMAND hooks_test $<TARGET_FILE:cotw_fsr>)
