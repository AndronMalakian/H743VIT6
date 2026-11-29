cmake_minimum_required(VERSION 3.24)

project(weact_h743_display VERSION 0.2.0 LANGUAGES C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LCD_EXTERNAL "Use a WeAct 1.8-inch ST7735 on header P2" OFF)
if(LCD_EXTERNAL)
    set(LCD_HEIGHT 128)
    set(LCD_SPI_DEFAULT 15)
    set(ANIMATION_FPS_DEFAULT 40)
else()
    set(LCD_HEIGHT 80)
    set(LCD_SPI_DEFAULT 30)
    set(ANIMATION_FPS_DEFAULT 120)
endif()
set(LCD_SPI_MHZ ${LCD_SPI_DEFAULT} CACHE STRING "LCD SPI clock: 15 (datasheet), 30 or 60 (panel overclock)")
set_property(CACHE LCD_SPI_MHZ PROPERTY STRINGS 15 30 60)
if(NOT LCD_SPI_MHZ MATCHES "^(15|30|60)$")
    message(FATAL_ERROR "LCD_SPI_MHZ must be 15, 30 or 60")
endif()
set(ANIMATION_FPS ${ANIMATION_FPS_DEFAULT} CACHE STRING "Uniform animation presentation rate (30..120 FPS)")
if(NOT ANIMATION_FPS MATCHES "^[0-9]+$" OR ANIMATION_FPS LESS 30 OR ANIMATION_FPS GREATER 120)
    message(FATAL_ERROR "ANIMATION_FPS must be an integer from 30 to 120")
endif()
math(EXPR FRAME_SPI_LOAD "${ANIMATION_FPS} * 160 * ${LCD_HEIGHT} * 16 * 100")
math(EXPR FRAME_SPI_BUDGET "${LCD_SPI_MHZ} * 1000000 * 95")
if(FRAME_SPI_LOAD GREATER FRAME_SPI_BUDGET)
    math(EXPR MAX_ANIMATION_FPS "${FRAME_SPI_BUDGET} / (160 * ${LCD_HEIGHT} * 16 * 100)")
    message(FATAL_ERROR "ANIMATION_FPS exceeds the SPI budget (maximum ${MAX_ANIMATION_FPS} FPS)")
endif()

if(NOT CMAKE_CROSSCOMPILING)
    message(FATAL_ERROR "Use cmake --preset debug or cmake/arm-none-eabi.cmake")
endif()
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

include(cmake/libopencm3.cmake)

set(MCU_FLAGS -mcpu=cortex-m7 -mthumb -mfpu=fpv5-d16 -mfloat-abi=hard)
set(LINKER_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/ld/stm32h743vi.ld")

add_executable(firmware
    src/main.c src/board.c src/lcd_bus.c src/display.c src/graphics.c src/animation.c
    src/usb_video.c src/mcu_temperature.c)
set_target_properties(firmware PROPERTIES SUFFIX ".elf")
target_include_directories(firmware PRIVATE include "${libopencm3_SOURCE_DIR}/lib/usb")
target_compile_definitions(firmware PRIVATE STM32H7 STM32H743xx
    LCD_SPI_MHZ=${LCD_SPI_MHZ} ANIMATION_FPS=${ANIMATION_FPS}
    $<$<BOOL:${LCD_EXTERNAL}>:LCD_EXTERNAL>)
target_compile_options(firmware PRIVATE
    ${MCU_FLAGS}
    -Wall -Wextra -Wshadow -Wundef -Wstrict-prototypes -Wmissing-prototypes
    -ffunction-sections -fdata-sections -fno-common
    $<$<CONFIG:Debug>:-Og;-g3>
    $<$<CONFIG:Release>:-O3;-g3>
)
target_link_libraries(firmware PRIVATE opencm3 m)
target_link_options(firmware PRIVATE
    ${MCU_FLAGS}
    -nostartfiles --specs=nano.specs --specs=nosys.specs
    "-T${LINKER_SCRIPT}"
    "-L${libopencm3_SOURCE_DIR}/lib"
    -Wl,--gc-sections -Wl,--print-memory-usage
    "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/firmware.map"
)
set_property(TARGET firmware APPEND PROPERTY LINK_DEPENDS
    "${LINKER_SCRIPT}" "${libopencm3_SOURCE_DIR}/lib/cortex-m-generic.ld")
add_custom_command(TARGET firmware POST_BUILD
    COMMAND "${CMAKE_SIZE}" "$<TARGET_FILE:firmware>"
    VERBATIM)

add_custom_command(
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/firmware.bin" "${CMAKE_CURRENT_BINARY_DIR}/firmware.hex"
    COMMAND "${CMAKE_OBJCOPY}" -O binary "$<TARGET_FILE:firmware>" firmware.bin
    COMMAND "${CMAKE_OBJCOPY}" -O ihex "$<TARGET_FILE:firmware>" firmware.hex
    DEPENDS firmware
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    VERBATIM)
add_custom_target(images ALL DEPENDS
    "${CMAKE_CURRENT_BINARY_DIR}/firmware.bin" "${CMAKE_CURRENT_BINARY_DIR}/firmware.hex")

find_program(OPENOCD_EXECUTABLE NAMES openocd)
if(OPENOCD_EXECUTABLE)
    set(OPENOCD_CONFIG "${CMAKE_CURRENT_SOURCE_DIR}/openocd.cfg")
    add_custom_target(flash
        COMMAND "${OPENOCD_EXECUTABLE}" -f "${OPENOCD_CONFIG}"
            -c "program {$<TARGET_FILE:firmware>} verify reset exit"
        DEPENDS firmware
        USES_TERMINAL VERBATIM)
    add_custom_target(debug-server
        COMMAND "${OPENOCD_EXECUTABLE}" -f "${OPENOCD_CONFIG}"
        USES_TERMINAL VERBATIM)
endif()

find_program(ARM_GDB_EXECUTABLE NAMES arm-none-eabi-gdb gdb-multiarch)
if(ARM_GDB_EXECUTABLE)
    add_custom_target(debug
        COMMAND "${ARM_GDB_EXECUTABLE}" -q "$<TARGET_FILE:firmware>"
            -x "${CMAKE_CURRENT_SOURCE_DIR}/debug.gdb"
        DEPENDS firmware
        USES_TERMINAL VERBATIM)
endif()
