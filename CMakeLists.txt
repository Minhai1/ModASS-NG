cmake_minimum_required(VERSION 3.25)

project(ModASSNG VERSION 0.7.6 LANGUAGES CXX)

option(MODASS_BUILD_TESTS "Build ModASS-NG tests" ON)
option(MODASS_ENABLE_TEXT_RENDERER "Build the FreeType/HarfBuzz text renderer" ON)
option(MODASS_BUILD_MPC_FILTER "Build the MPC-HC DirectShow subtitle provider" ON)
option(MODASS_BUILD_AVISYNTH_PLUGIN "Build the AviSynth+/MeGUI video filter" OFF)

if(MSVC)
    add_compile_options(/utf-8)
endif()

add_library(modass_core
    src/color.cpp
    src/parser.cpp
    src/evaluator.cpp
    src/reference_renderer.cpp
)

if(MODASS_ENABLE_TEXT_RENDERER)
    find_package(Freetype REQUIRED)
    find_package(harfbuzz CONFIG REQUIRED)
    find_path(FRIBIDI_INCLUDE_DIR NAMES fribidi/fribidi.h REQUIRED)
    if(DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
        set(FRIBIDI_ROOT "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}")
        find_library(FRIBIDI_LIBRARY_RELEASE NAMES fribidi
            PATHS "${FRIBIDI_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
        find_library(FRIBIDI_LIBRARY_DEBUG NAMES fribidi
            PATHS "${FRIBIDI_ROOT}/debug/lib" NO_DEFAULT_PATH)
        if(FRIBIDI_LIBRARY_DEBUG)
            set(FRIBIDI_LIBRARIES
                optimized "${FRIBIDI_LIBRARY_RELEASE}"
                debug "${FRIBIDI_LIBRARY_DEBUG}")
        else()
            set(FRIBIDI_LIBRARIES "${FRIBIDI_LIBRARY_RELEASE}")
        endif()
    else()
        find_library(FRIBIDI_LIBRARY NAMES fribidi REQUIRED)
        set(FRIBIDI_LIBRARIES "${FRIBIDI_LIBRARY}")
    endif()
    target_sources(modass_core PRIVATE
        src/text_renderer.cpp
        src/video_compositor.cpp
    )
    target_include_directories(modass_core PRIVATE ${FRIBIDI_INCLUDE_DIR})
    target_link_libraries(modass_core PUBLIC
        Freetype::Freetype
        harfbuzz::harfbuzz
        ${FRIBIDI_LIBRARIES}
    )
    target_compile_definitions(modass_core PUBLIC MODASS_HAS_TEXT_RENDERER=1)
    if(WIN32)
        target_sources(modass_core PRIVATE src/gpu_d3d11.cpp)
        target_link_libraries(modass_core PUBLIC advapi32 gdi32 PRIVATE d3d11 d3dcompiler)
    else()
        target_sources(modass_core PRIVATE src/gpu_stub.cpp)
    endif()
endif()

if(WIN32 AND MODASS_ENABLE_TEXT_RENDERER AND MODASS_BUILD_AVISYNTH_PLUGIN)
    find_path(MODASS_AVISYNTH_INCLUDE_DIR NAMES avisynth.h PATH_SUFFIXES avisynth REQUIRED)
    add_library(modass-avisynth MODULE src/avisynth_plugin.cpp)
    target_include_directories(modass-avisynth PRIVATE ${MODASS_AVISYNTH_INCLUDE_DIR})
    target_link_libraries(modass-avisynth PRIVATE modass_core)
    target_compile_definitions(modass-avisynth PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        MODASS_VERSION_TEXT="${PROJECT_VERSION}"
    )
    target_compile_features(modass-avisynth PRIVATE cxx_std_20)
    set_target_properties(modass-avisynth PROPERTIES
        PREFIX ""
        OUTPUT_NAME "ModASSAvisynth"
    )
endif()

target_include_directories(modass_core PUBLIC include)
target_compile_features(modass_core PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(modass_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(modass_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(modass-inspect src/main.cpp)
target_link_libraries(modass-inspect PRIVATE modass_core)

if(WIN32 AND MODASS_ENABLE_TEXT_RENDERER AND MODASS_BUILD_MPC_FILTER)
    add_library(modass-mpc-filter SHARED
        src/mpc_filter.cpp
        src/mpc_filter.def
    )
    target_link_libraries(modass-mpc-filter PRIVATE
        modass_core
        ole32
        advapi32
        strmiids
        mfuuid
    )
    target_compile_definitions(modass-mpc-filter PRIVATE
        UNICODE
        _UNICODE
        MODASS_VERSION=L"${PROJECT_VERSION}"
    )
    set_target_properties(modass-mpc-filter PROPERTIES
        OUTPUT_NAME "ModASSMpcFilter"
    )

    add_executable(modass-mpc-probe src/mpc_probe.cpp)
    target_include_directories(modass-mpc-probe PRIVATE include)
    target_link_libraries(modass-mpc-probe PRIVATE ole32 strmiids)
    target_compile_definitions(modass-mpc-probe PRIVATE UNICODE _UNICODE)
endif()

if(MODASS_BUILD_TESTS)
    enable_testing()
    add_executable(modass-tests tests/test_main.cpp)
    target_link_libraries(modass-tests PRIVATE modass_core)
    add_test(NAME modass-tests COMMAND modass-tests)
    if(TARGET modass-mpc-filter)
        add_executable(modass-mpc-filter-test tests/mpc_filter_test.cpp)
        target_include_directories(modass-mpc-filter-test PRIVATE include)
        target_link_libraries(modass-mpc-filter-test PRIVATE ole32 strmiids)
        target_compile_features(modass-mpc-filter-test PRIVATE cxx_std_20)
        target_compile_definitions(modass-mpc-filter-test PRIVATE UNICODE _UNICODE)
        add_test(NAME modass-mpc-filter-test COMMAND modass-mpc-filter-test
            $<TARGET_FILE:modass-mpc-filter>
            ${CMAKE_CURRENT_SOURCE_DIR}/samples/vsfiltermod-gradient.ass)
    endif()
    if(TARGET modass-avisynth)
        add_executable(modass-avisynth-host tests/avisynth_host.cpp)
        target_include_directories(modass-avisynth-host PRIVATE ${MODASS_AVISYNTH_INCLUDE_DIR})
        target_compile_definitions(modass-avisynth-host PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_features(modass-avisynth-host PRIVATE cxx_std_20)
        file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/samples/vsfiltermod-gradient.ass"
             MODASS_AVISYNTH_TEST_ASS)
        file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/modass-avisynth-smoke-$<CONFIG>.avs"
            CONTENT "LoadPlugin(\"$<TARGET_FILE:modass-avisynth>\")\nBlankClip(width=640, height=360, length=150, fps=25, pixel_type=\"YV12\", color=$000000)\nModASS(\"${MODASS_AVISYNTH_TEST_ASS}\", backend=\"auto\")\nTrim(25, 25)\n")
        add_test(NAME modass-avisynth-smoke COMMAND modass-avisynth-host
            "${CMAKE_CURRENT_BINARY_DIR}/modass-avisynth-smoke-$<CONFIG>.avs")
    endif()
endif()
