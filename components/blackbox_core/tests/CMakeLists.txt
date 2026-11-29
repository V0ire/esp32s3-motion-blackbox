cmake_minimum_required(VERSION 3.16)
project(blackbox_core_host_tests LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(BB_ENABLE_SANITIZERS "Build host tests with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

set(BB_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(LWRB_ROOT ${BB_ROOT}/vendor/lwrb)
set(BB_WARNINGS -Wall -Wextra -Werror)

if(BB_ENABLE_SANITIZERS)
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS "-fsanitize=address,undefined")
    set(CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=address,undefined")
    check_c_source_compiles("int main(void) { return 0; }" BB_SANITIZER_SUPPORTED)
    if(NOT BB_SANITIZER_SUPPORTED)
        message(FATAL_ERROR "BB_ENABLE_SANITIZERS=ON but the compiler cannot build/link -fsanitize=address,undefined")
    endif()
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

add_library(bb_lwrb STATIC ${LWRB_ROOT}/lwrb.c ${LWRB_ROOT}/lwrb_ex.c)
target_include_directories(bb_lwrb PUBLIC ${LWRB_ROOT}/include)
target_compile_options(bb_lwrb PRIVATE ${BB_WARNINGS})

add_library(bb_lwrb_legacy STATIC ${LWRB_ROOT}/lwrb.c ${LWRB_ROOT}/lwrb_ex.c)
target_include_directories(bb_lwrb_legacy PUBLIC ${LWRB_ROOT}/include)
target_compile_definitions(bb_lwrb_legacy PUBLIC LWRB_DEV)
target_compile_options(bb_lwrb_legacy PRIVATE ${BB_WARNINGS})

add_library(bb_core STATIC ${BB_ROOT}/blackbox_core.c)
target_include_directories(bb_core PUBLIC ${BB_ROOT}/include ${LWRB_ROOT}/include)
target_link_libraries(bb_core PUBLIC bb_lwrb)
target_compile_options(bb_core PRIVATE ${BB_WARNINGS})

add_executable(test_lwrb_records test_lwrb.c)
target_link_libraries(test_lwrb_records PRIVATE bb_lwrb)
target_compile_options(test_lwrb_records PRIVATE ${BB_WARNINGS})

add_executable(test_lwrb_legacy test_lwrb.c)
target_link_libraries(test_lwrb_legacy PRIVATE bb_lwrb_legacy)
target_compile_options(test_lwrb_legacy PRIVATE ${BB_WARNINGS})

add_executable(test_core test_core.c)
target_link_libraries(test_core PRIVATE bb_core)
target_compile_options(test_core PRIVATE ${BB_WARNINGS})

enable_testing()
add_test(NAME lwrb_records COMMAND test_lwrb_records)
add_test(NAME lwrb_legacy COMMAND test_lwrb_legacy)
add_test(NAME blackbox_core COMMAND test_core)
set_tests_properties(lwrb_records lwrb_legacy blackbox_core PROPERTIES TIMEOUT 60)
