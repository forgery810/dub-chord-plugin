cmake_minimum_required(VERSION 3.21)

# Pre-project() macOS universal binary & deployment target settings
if(CMAKE_HOST_APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS deployment version")
    set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64" CACHE STRING "macOS Universal Binary architectures")
endif()

# Enable both C and CXX (required on macOS CMake)
project(DubSynth VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(PLUGIN_MANUFACTURER_CODE "Frgy")
set(PLUGIN_CODE              "Dub1")
set(DUBSYNTH_VST3_BUNDLE_ID  "com.forgery.dubsynth.vst3")
set(DUBSYNTH_AU_BUNDLE_ID    "com.forgery.dubsynth.au")

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    set(CMAKE_OBJCXX_EXTENSIONS OFF)

    # Use -O3 (never -ffast-math) for Clang / AppleClang Release builds
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|AppleClang")
        add_compile_options($<$<CONFIG:Release>:-O3>)
    endif()

    set(MACOS_COMMON_FLAGS
        -Wall -Wextra -Wno-pragma-pack -fvisibility=hidden
    )

    # Pre-generate 8-byte PkgInfo file to avoid shell-quoting issues with spaces in bundle names
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/PkgInfo" "BNDL${PLUGIN_MANUFACTURER_CODE}")

    # -----------------------------------------------------------------------
    # 1. macOS Universal VST3 Bundle: Dub Synth.vst3
    # -----------------------------------------------------------------------
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info-VST3.plist.in"
        "${CMAKE_CURRENT_BINARY_DIR}/Info-VST3.plist"
        @ONLY
    )

    add_library(DubSynth_VST3 MODULE
        src/DubSynthFL.cpp
        src/DubSynthGUI_Mac.mm
    )
    target_include_directories(DubSynth_VST3 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(DubSynth_VST3 PRIVATE
        ${MACOS_COMMON_FLAGS}
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
    )
    target_link_libraries(DubSynth_VST3 PRIVATE
        "-framework Cocoa"
        "-framework CoreGraphics"
        "-framework CoreText"
        "-framework CoreFoundation"
    )
    set_target_properties(DubSynth_VST3 PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "vst3"
        OUTPUT_NAME "Dub Synth"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info-VST3.plist"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${DUBSYNTH_VST3_BUNDLE_ID}"
    )
    add_custom_command(TARGET DubSynth_VST3 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_CURRENT_BINARY_DIR}/PkgInfo"
            "$<TARGET_BUNDLE_CONTENT_DIR:DubSynth_VST3>/PkgInfo"
        COMMENT "Writing PkgInfo for Dub Synth.vst3"
    )

    # -----------------------------------------------------------------------
    # 2. macOS Universal AUv2 Component Bundle: Dub Synth.component
    # -----------------------------------------------------------------------
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info-AU.plist.in"
        "${CMAKE_CURRENT_BINARY_DIR}/Info-AU.plist"
        @ONLY
    )

    add_library(DubSynth_AU MODULE
        src/DubSynthAU.mm
        src/DubSynthGUI_Mac.mm
    )
    target_include_directories(DubSynth_AU PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_definitions(DubSynth_AU PRIVATE DUBSYNTH_AU_BUILD=1)
    target_compile_options(DubSynth_AU PRIVATE
        ${MACOS_COMMON_FLAGS}
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
    )
    target_link_libraries(DubSynth_AU PRIVATE
        "-framework AudioToolbox"
        "-framework AudioUnit"
        "-framework CoreAudio"
        "-framework Cocoa"
        "-framework CoreGraphics"
        "-framework CoreText"
        "-framework CoreFoundation"
    )
    set_target_properties(DubSynth_AU PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "component"
        OUTPUT_NAME "Dub Synth"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info-AU.plist"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${DUBSYNTH_AU_BUNDLE_ID}"
    )
    add_custom_command(TARGET DubSynth_AU POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
            "${CMAKE_CURRENT_BINARY_DIR}/PkgInfo"
            "$<TARGET_BUNDLE_CONTENT_DIR:DubSynth_AU>/PkgInfo"
        COMMENT "Writing PkgInfo for Dub Synth.component"
    )

    # -----------------------------------------------------------------------
    # 3. macOS VST3 Validator & Adversarial DSP Safety Test Tools
    # -----------------------------------------------------------------------
    add_executable(test_vst3_mac
        tools/test_vst3_mac.cpp
    )
    target_include_directories(test_vst3_mac PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(test_vst3_mac PRIVATE -Wall -Wextra -Wno-pragma-pack)
    target_link_libraries(test_vst3_mac PRIVATE "-framework CoreFoundation")

    add_executable(test_dsp_safety
        tools/test_dsp_safety.cpp
    )
    target_include_directories(test_dsp_safety PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_options(test_dsp_safety PRIVATE -Wall -Wextra -Wno-pragma-pack)
endif()
