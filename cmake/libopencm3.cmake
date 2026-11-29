include(FetchContent)

# Pin the source and its checksum: a fresh build uses the same library version.
FetchContent_Declare(libopencm3
    URL https://codeload.github.com/libopencm3/libopencm3/tar.gz/a3977e14519e4cff8d1feb96445655465797908b
    URL_HASH SHA256=7d9c78b85f0896cbf72b03dab49c027e7a0d6770813dae9cb86fcd9dca9560ec
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(libopencm3)

find_program(HOST_MAKE_EXECUTABLE NAMES gmake make REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
get_filename_component(ARM_TOOLCHAIN_BIN "${CMAKE_C_COMPILER}" DIRECTORY)

# Upstream uses GNU Make, even when the application uses Ninja. Run its
# incremental build on each invocation so edits to a local library are picked up.
add_custom_target(libopencm3-build
    COMMAND "${HOST_MAKE_EXECUTABLE}" -C "${libopencm3_SOURCE_DIR}"
        TARGETS=stm32/h7 "PREFIX=${ARM_TOOLCHAIN_BIN}/arm-none-eabi-"
    BYPRODUCTS
        "${libopencm3_SOURCE_DIR}/lib/libopencm3_stm32h7.a"
        "${libopencm3_SOURCE_DIR}/include/libopencm3/stm32/h7/nvic.h"
    USES_TERMINAL VERBATIM)

add_library(opencm3 STATIC IMPORTED)
set_target_properties(opencm3 PROPERTIES
    IMPORTED_LOCATION "${libopencm3_SOURCE_DIR}/lib/libopencm3_stm32h7.a"
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${libopencm3_SOURCE_DIR}/include"
    INTERFACE_INCLUDE_DIRECTORIES "${libopencm3_SOURCE_DIR}/include")
add_dependencies(opencm3 libopencm3-build)
