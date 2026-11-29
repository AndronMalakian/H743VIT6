cmake_minimum_required(VERSION 3.24)
project(display_host_tools LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
add_library(renderer STATIC ../src/graphics.c ../src/animation.c)
target_include_directories(renderer PUBLIC ../include)
target_compile_options(renderer PRIVATE -Wall -Wextra -Werror)
target_link_libraries(renderer PUBLIC m)

add_executable(render-preview render_preview.c)
target_link_libraries(render-preview PRIVATE renderer)

enable_testing()
add_executable(graphics-tests ../tests/graphics_test.c)
target_link_libraries(graphics-tests PRIVATE renderer)
# Keep assertions enabled even when the native tools are built in Release.
target_compile_options(graphics-tests PRIVATE -UNDEBUG)
add_test(NAME graphics COMMAND graphics-tests)

add_executable(display-tests ../tests/display_test.c ../src/display.c)
target_include_directories(display-tests PRIVATE ../include)
target_compile_options(display-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_test(NAME display COMMAND display-tests)

add_executable(display-external-tests ../tests/display_test.c ../src/display.c)
target_include_directories(display-external-tests PRIVATE ../include)
target_compile_definitions(display-external-tests PRIVATE LCD_EXTERNAL)
target_compile_options(display-external-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_test(NAME display-external COMMAND display-external-tests)

add_executable(frame-pacer-tests ../tests/frame_pacer_test.c)
target_include_directories(frame-pacer-tests PRIVATE ../include)
target_compile_options(frame-pacer-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
add_test(NAME frame-pacer COMMAND frame-pacer-tests)

option(ENABLE_SANITIZERS "Run the native renderer with ASan and UBSan" OFF)
if(ENABLE_SANITIZERS)
    foreach(target renderer render-preview graphics-tests display-tests display-external-tests frame-pacer-tests)
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${target} PUBLIC -fsanitize=address,undefined)
    endforeach()
endif()
