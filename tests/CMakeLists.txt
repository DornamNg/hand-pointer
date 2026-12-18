add_executable(test_stereo_unpacker test_stereo_unpacker.cpp)

target_link_libraries(test_stereo_unpacker PRIVATE hand_pointer_core)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_stereo_unpacker PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME stereo_unpacker COMMAND test_stereo_unpacker)

add_executable(test_dataset_reader test_dataset_reader.cpp)

target_link_libraries(test_dataset_reader PRIVATE hand_pointer_core)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_dataset_reader PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME dataset_reader COMMAND test_dataset_reader)

add_executable(test_metadata_timestamp test_metadata_timestamp.cpp)

target_link_libraries(test_metadata_timestamp PRIVATE hand_pointer_core)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_metadata_timestamp
        PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME metadata_timestamp COMMAND test_metadata_timestamp)

add_executable(test_stereo_triangulator test_stereo_triangulator.cpp)

target_link_libraries(test_stereo_triangulator PRIVATE hand_pointer_core)
target_compile_definitions(test_stereo_triangulator PRIVATE
    HAND_POINTER_CALIBRATION_PATH="${CMAKE_SOURCE_DIR}/dataset/calibration/calibration.bin")

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_stereo_triangulator
        PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME stereo_triangulator COMMAND test_stereo_triangulator)

add_executable(test_hand_pairer test_hand_pairer.cpp)

target_link_libraries(test_hand_pairer PRIVATE hand_pointer_core)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_hand_pairer PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME hand_pairer COMMAND test_hand_pairer)

add_executable(test_pinch_state_machine test_pinch_state_machine.cpp)
target_link_libraries(test_pinch_state_machine PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_pinch_state_machine
        PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME pinch_state_machine COMMAND test_pinch_state_machine)

add_executable(test_pointer_mapper test_pointer_mapper.cpp)
target_link_libraries(test_pointer_mapper PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_pointer_mapper PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME pointer_mapper COMMAND test_pointer_mapper)

add_executable(test_one_euro_filter test_one_euro_filter.cpp)
target_link_libraries(test_one_euro_filter PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_one_euro_filter PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME one_euro_filter COMMAND test_one_euro_filter)

add_executable(test_hand_backend_contract test_hand_backend_contract.cpp)
target_link_libraries(test_hand_backend_contract PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_hand_backend_contract
        PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME hand_backend_contract COMMAND test_hand_backend_contract)

add_executable(test_image_conversion test_image_conversion.cpp)
target_link_libraries(test_image_conversion PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_image_conversion PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME image_conversion COMMAND test_image_conversion)

add_executable(test_cv10_calibration_loader
    test_cv10_calibration_loader.cpp)
target_link_libraries(test_cv10_calibration_loader PRIVATE hand_pointer_core)
target_compile_definitions(test_cv10_calibration_loader PRIVATE
    HAND_POINTER_CALIBRATION_PATH="${CMAKE_SOURCE_DIR}/dataset/calibration/calibration.bin")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_cv10_calibration_loader
        PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME cv10_calibration_loader COMMAND test_cv10_calibration_loader)

add_executable(test_fisheye_kb4 test_fisheye_kb4.cpp)
target_link_libraries(test_fisheye_kb4 PRIVATE hand_pointer_core)
target_compile_definitions(test_fisheye_kb4 PRIVATE
    HAND_POINTER_CALIBRATION_PATH="${CMAKE_SOURCE_DIR}/dataset/calibration/calibration.bin")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_fisheye_kb4 PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME fisheye_kb4 COMMAND test_fisheye_kb4)

add_executable(test_checkerboard test_checkerboard.cpp)
target_link_libraries(test_checkerboard PRIVATE hand_pointer_core)
target_compile_definitions(test_checkerboard PRIVATE
    HAND_POINTER_CALIBRATION_PATH="${CMAKE_SOURCE_DIR}/dataset/calibration/calibration.bin")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_checkerboard PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME checkerboard COMMAND test_checkerboard)

add_executable(test_board_indexing test_board_indexing.cpp)

target_link_libraries(test_board_indexing PRIVATE hand_pointer_core)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_board_indexing PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME board_indexing COMMAND test_board_indexing)

# The pointer contract's claims are geometric, so they can be checked without a
# device: a real packet log, replayed through the same maths a consumer uses.
# Registered as a test because every one of these claims was wrong at some
# point today -- the axis signs, the yaw direction, and the meaning of "eye
# through fingertip" -- and a claim that is not executed will drift again.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME pointer_contract
        COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_SOURCE_DIR}/tools/pointer_contract_check.py
            ${CMAKE_CURRENT_SOURCE_DIR}/data/pointer-golden.txt)
else()
    message(WARNING "python3 not found: pointer_contract test is not registered")
endif()

add_executable(test_roi_window test_roi_window.cpp)
target_link_libraries(test_roi_window PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_roi_window PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME roi_window COMMAND test_roi_window)

add_executable(test_gesture_classifier test_gesture_classifier.cpp)
target_link_libraries(test_gesture_classifier PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_gesture_classifier PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME gesture_classifier COMMAND test_gesture_classifier)

add_executable(test_gesture_stabilizer test_gesture_stabilizer.cpp)
target_link_libraries(test_gesture_stabilizer PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_gesture_stabilizer PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME gesture_stabilizer COMMAND test_gesture_stabilizer)

add_executable(test_variant_self_check test_variant_self_check.cpp)
target_link_libraries(test_variant_self_check PRIVATE hand_pointer_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_variant_self_check PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME variant_self_check COMMAND test_variant_self_check)
