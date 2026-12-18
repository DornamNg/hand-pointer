cmake_minimum_required(VERSION 3.20)

project(hvr_hand_pointer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(hand_pointer_core
    camera/cv10_metadata.cpp
    camera/dataset_writer.cpp
    core/src/board_indexing.cpp
    core/src/camera_calibration.cpp
    core/src/checkerboard.cpp
    core/src/cv10_calibration_loader.cpp
    core/src/cv10_fisheye_kb4.cpp
    core/src/dataset_reader.cpp
    core/src/hand_backend.cpp
    core/src/gesture_classifier.cpp
    core/src/gesture_stabilizer.cpp
    core/src/hand_pairer.cpp
    core/src/image_conversion.cpp
    core/src/one_euro_filter.cpp
    core/src/pinch_state_machine.cpp
    core/src/pointer_mapper.cpp
    core/src/roi_window.cpp
    core/src/stereo_unpacker.cpp
    core/src/stereo_triangulator.cpp
    core/src/variant_self_check.cpp
)

target_include_directories(hand_pointer_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/core/include
        ${CMAKE_CURRENT_SOURCE_DIR}/camera
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/eigen
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(hand_pointer_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

if(NOT ANDROID)
    add_executable(hand-pointer-calib-check tools/calib_check/main.cpp)
    target_link_libraries(hand-pointer-calib-check PRIVATE hand_pointer_core)

    # Offline fixture generator: a synthetic stereo .hvrds rendered through the
    # real calibration, so the acceptance chain can be exercised without a phone.
    add_executable(hand-pointer-synth-board tools/calib_check/synth.cpp)
    target_link_libraries(hand-pointer-synth-board PRIVATE hand_pointer_core)

    # Measures the stereo extrinsic from checkerboard captures. calibration.bin
    # turned out not to describe the delivered stream, so this is the only source
    # of a trustworthy right-to-left transform.
    add_executable(hand-pointer-extrinsic-solve tools/extrinsic_solve/main.cpp)
    target_link_libraries(hand-pointer-extrinsic-solve PRIVATE hand_pointer_core)

    # Replays a recorded gap track through PinchStateMachine so the C++ rules can
    # be diffed frame by frame against the Python reference implementation.
    add_executable(hand-pointer-pinch-replay tools/pinch_replay/main.cpp)
    target_link_libraries(hand-pointer-pinch-replay PRIVATE hand_pointer_core)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(hand-pointer-calib-check
            PRIVATE -Wall -Wextra -Wpedantic)
        target_compile_options(hand-pointer-synth-board
            PRIVATE -Wall -Wextra -Wpedantic)
        target_compile_options(hand-pointer-extrinsic-solve
            PRIVATE -Wall -Wextra -Wpedantic)
        target_compile_options(hand-pointer-pinch-replay
            PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

if(ANDROID)
    # Android 16 devices may boot with 16 KB pages; a 4 KB-aligned binary is
    # rejected at exec time there. Requesting 16 KB alignment is harmless on a
    # 4 KB device, so it is always on rather than something to remember.
    add_link_options("-Wl,-z,max-page-size=16384")

    add_library(hand_pointer_camera camera/v4l2_source.cpp)
    target_include_directories(hand_pointer_camera
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/camera
    )
    target_link_libraries(hand_pointer_camera PUBLIC hand_pointer_core)

    add_executable(hand-pointer-probe probe/native/main.cpp)
    target_link_libraries(hand-pointer-probe PRIVATE
        hand_pointer_camera
        hand_pointer_core
    )
    set_target_properties(hand-pointer-probe PROPERTIES
        BUILD_RPATH "$ORIGIN"
        INSTALL_RPATH "$ORIGIN"
    )

    option(HAND_POINTER_WITH_MEDIAPIPE
        "Link the MediaPipe hand backend shared library" OFF)
    if(HAND_POINTER_WITH_MEDIAPIPE)
        if(NOT MEDIAPIPE_BACKEND_LIBRARY)
            message(FATAL_ERROR
                "MEDIAPIPE_BACKEND_LIBRARY must point to the Bazel-built shared library")
        endif()
        target_compile_definitions(hand-pointer-probe
            PRIVATE HAND_POINTER_WITH_MEDIAPIPE=1)
        target_include_directories(hand-pointer-probe PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/core/include)
        # 后端产物没有 lib 前缀（bazel 直接产出 hvr_mediapipe_hand_backend.so）。
        # target_link_libraries 收全路径时会改写成 -L<dir> -lhvr_mediapipe_hand_backend，
        # 而 lld 按 -l 只找 libhvr_mediapipe_hand_backend.so，于是链接失败。
        # 用 -l:<精确文件名> 绕过前缀规则；该 .so 没有 SONAME，这样 DT_NEEDED
        # 正好是文件名本身，设备上靠 LD_LIBRARY_PATH 就能解析。
        get_filename_component(_hvr_backend_dir "${MEDIAPIPE_BACKEND_LIBRARY}" DIRECTORY)
        get_filename_component(_hvr_backend_name "${MEDIAPIPE_BACKEND_LIBRARY}" NAME)
        target_link_directories(hand-pointer-probe PRIVATE "${_hvr_backend_dir}")
        target_link_libraries(hand-pointer-probe PRIVATE "-l:${_hvr_backend_name}")
    endif()

    option(HAND_POINTER_ANDROID_JNI
        "Build the JNI bridge library for the Android hand-pointer app" OFF)
    if(HAND_POINTER_ANDROID_JNI)
        if(NOT MEDIAPIPE_BACKEND_LIBRARY)
            message(FATAL_ERROR
                "MEDIAPIPE_BACKEND_LIBRARY must point to the Bazel-built shared library")
        endif()
        # The Bazel artifact has no lib prefix, but the APK packages it as
        # libhvr_mediapipe_hand_backend.so so the Android linker extracts and
        # resolves the DT_NEEDED entry. Linking against a symlink carrying the
        # lib prefix makes the recorded NEEDED name match the packaged file.
        set(_jni_backend_dir "${CMAKE_BINARY_DIR}/jni-link")
        file(MAKE_DIRECTORY "${_jni_backend_dir}")
        file(CREATE_LINK "${MEDIAPIPE_BACKEND_LIBRARY}"
            "${_jni_backend_dir}/libhvr_mediapipe_hand_backend.so" SYMBOLIC)
        add_library(handpointer_jni SHARED
            android/handpointer-app/native/handpointer_jni.cpp)
        target_include_directories(handpointer_jni PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/core/include)
        target_link_directories(handpointer_jni PRIVATE "${_jni_backend_dir}")
        target_link_libraries(handpointer_jni PRIVATE
            hand_pointer_core
            "-l:libhvr_mediapipe_hand_backend.so"
            log)
        set_target_properties(handpointer_jni PROPERTIES
            BUILD_RPATH "$ORIGIN"
            INSTALL_RPATH "$ORIGIN")
    endif()
endif()
