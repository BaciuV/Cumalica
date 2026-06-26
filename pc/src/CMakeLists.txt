# Cumalica PC client — communication core + console harness.

option(CUMALICA_USE_FFMPEG          "Build the FFmpeg H.264 decoder backend" OFF)
option(CUMALICA_USE_MEDIAFOUNDATION "Build the Media Foundation virtual camera backend" OFF)

# ---- communication / core library (no heavy deps; builds out of the box) ----
add_library(cumalica_core STATIC
    common/json.cpp
    net/tcp_client.cpp
    net/adb_transport.cpp
    net/usb_tether.cpp
    net/discovery.cpp
    protocol/messages.cpp
    session/device_session.cpp
    video/h264_decoder.cpp
    output/virtual_camera.cpp
)

target_include_directories(cumalica_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(cumalica_core PUBLIC cxx_std_20)

if (WIN32)
    target_link_libraries(cumalica_core PUBLIC Ws2_32 Iphlpapi)
endif()

# ---- optional: FFmpeg decoder backend ----
# Point CUMALICA_FFMPEG_ROOT at a vcpkg-installed triplet dir (containing
# include/, lib/, bin/). Built here against C:/cvcpkg/inst/x64-windows because the
# Windows user profile path contains spaces, which FFmpeg's build refuses.
if (CUMALICA_USE_FFMPEG)
    if (NOT CUMALICA_FFMPEG_ROOT)
        message(FATAL_ERROR "Set -DCUMALICA_FFMPEG_ROOT=<vcpkg triplet dir> with FFmpeg")
    endif()
    target_include_directories(cumalica_core PUBLIC "${CUMALICA_FFMPEG_ROOT}/include")
    target_link_directories(cumalica_core PUBLIC "${CUMALICA_FFMPEG_ROOT}/lib")
    target_link_libraries(cumalica_core PUBLIC avcodec avutil swscale)
    target_compile_definitions(cumalica_core PUBLIC CUMALICA_USE_FFMPEG)
    set(CUMALICA_FFMPEG_BIN "${CUMALICA_FFMPEG_ROOT}/bin" CACHE INTERNAL "")
endif()

# ---- optional: Media Foundation virtual camera backend ----
if (CUMALICA_USE_MEDIAFOUNDATION AND WIN32)
    target_compile_definitions(cumalica_core PUBLIC CUMALICA_USE_MEDIAFOUNDATION)
    target_link_libraries(cumalica_core PUBLIC
        mfsensorgroup mf mfplat mfreadwrite mfuuid ole32)

    # The virtual-camera media source DLL, loaded by the Windows Frame Server.
    # Register once with: tools\register_vcam.ps1  (admin).
    add_library(cumalica_vcam SHARED
        vcam/dll.cpp
        vcam/media_source.cpp
        vcam/media_stream.cpp
        vcam/vcam_log.cpp
        vcam/vcam.def
    )
    target_include_directories(cumalica_vcam PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_features(cumalica_vcam PRIVATE cxx_std_20)
    target_compile_definitions(cumalica_vcam PRIVATE CUMALICA_USE_MEDIAFOUNDATION)
    target_link_libraries(cumalica_vcam PRIVATE
        mfsensorgroup mfplat mf mfuuid mfreadwrite ole32 ksuser strmiids)
endif()

# ---- console client / protocol test harness ----
add_executable(cumalica app/main.cpp)
target_link_libraries(cumalica PRIVATE cumalica_core)
set_property(TARGET cumalica PROPERTY CXX_STANDARD 20)

# ---- GUI app (the DroidCam-like window) ----
if (WIN32)
    add_executable(cumalica_gui WIN32
        gui/winmain.cpp
        gui/main_window.cpp
        gui/clip_source.cpp
        output/preview_window.cpp
    )
    target_link_libraries(cumalica_gui PRIVATE cumalica_core
        user32 gdi32 comctl32 gdiplus mfplat mfreadwrite mfuuid ole32)
    set_property(TARGET cumalica_gui PROPERTY CXX_STANDARD 20)

    # Copy FFmpeg runtime DLLs next to the executables so they launch standalone.
    if (CUMALICA_USE_FFMPEG AND CUMALICA_FFMPEG_BIN)
        file(GLOB _ff_dlls "${CUMALICA_FFMPEG_BIN}/*.dll")
        foreach(tgt cumalica cumalica_gui)
            add_custom_command(TARGET ${tgt} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_ff_dlls} $<TARGET_FILE_DIR:${tgt}>
                COMMAND_EXPAND_LISTS)
        endforeach()
    endif()
endif()
