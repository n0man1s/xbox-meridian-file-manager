# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds the tests, together with all code of the app that can run on a PC. run.sh uses this file, and runs the tests
# on disk images. The app for the Xbox is built with the Makefile in the parent folder.
cmake_minimum_required(VERSION 3.16)
project(meridian_file_manager_tests C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(ROOT ${CMAKE_SOURCE_DIR}/..)
add_compile_options(-Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all)
add_link_options(-fsanitize=address,undefined)

add_library(fatfs STATIC ${ROOT}/third_party/fatfs/ff.c ${ROOT}/third_party/fatfs/ffsystem.c
                         ${ROOT}/third_party/fatfs/ffunicode.c)
target_include_directories(fatfs PUBLIC ${ROOT}/third_party/fatfs)

file(GLOB NTFS_SOURCES CONFIGURE_DEPENDS ${ROOT}/third_party/ntfs-3g/libntfs-3g/*.c)
add_library(ntfs STATIC ${NTFS_SOURCES} ${ROOT}/third_party/ntfs-3g/port/ntfs_port.c)
target_include_directories(ntfs PUBLIC ${ROOT}/third_party/ntfs-3g/port ${ROOT}/third_party/ntfs-3g/include
                                PRIVATE ${ROOT}/third_party/ntfs-3g/include/ntfs-3g)
target_compile_definitions(ntfs PUBLIC HAVE_CONFIG_H)
target_compile_options(ntfs PUBLIC -Wno-address-of-packed-member -Wno-attributes
                            PRIVATE -Wno-type-limits -Wno-sign-compare
                                    -fno-sanitize=shift) # it shifts negative numbers to the left

file(GLOB CORE_SOURCES CONFIGURE_DEPENDS ${ROOT}/src/core/*.cpp)
add_library(core STATIC ${CORE_SOURCES} image_device.cpp)
target_include_directories(core PUBLIC ${ROOT}/src ${CMAKE_SOURCE_DIR})
target_link_libraries(core PUBLIC fatfs PRIVATE ntfs)

foreach(TEST block_cache_test volume_test partition_test format_test file_operation_test replacement_test text_document_test text_file_test critical_items_test program_info_test size_test ntfs_test damaged_drive_test endurance_test fragmentation_test)
    add_executable(${TEST} ${TEST}.cpp)
    target_link_libraries(${TEST} core)
endforeach()

# Everything of the user interface is portable, too.
find_package(Threads REQUIRED)
file(GLOB UI_SOURCES CONFIGURE_DEPENDS ${ROOT}/src/ui/*.cpp)
add_executable(ui_test ui_test.cpp ${UI_SOURCES})
target_link_libraries(ui_test core Threads::Threads)

add_executable(button_reader_test button_reader_test.cpp ${ROOT}/src/ui/button_reader.cpp)
target_link_libraries(button_reader_test core)

# The code that looks after the drives is made for the Xbox, but does not notice if that is simulated.
add_executable(drive_manager_test drive_manager_test.cpp ${ROOT}/src/xbox/drive_manager.cpp ${ROOT}/src/xbox/hard_drive.cpp
               ${ROOT}/src/xbox/usb_disk.cpp)
target_include_directories(drive_manager_test BEFORE PRIVATE simulated_xbox)
target_compile_definitions(drive_manager_test PRIVATE __stdcall=) # the calling convention of the Xbox kernel
target_link_libraries(drive_manager_test core Threads::Threads)

add_executable(memory_test memory_test.cpp)
target_include_directories(memory_test BEFORE PRIVATE simulated_xbox)
target_link_libraries(memory_test core)

add_executable(television_test television_test.cpp ${ROOT}/src/xbox/television.cpp ${ROOT}/src/ui/canvas.cpp ${ROOT}/src/ui/font.cpp
               ${ROOT}/src/ui/font_data.cpp)
target_include_directories(television_test BEFORE PRIVATE simulated_xbox)
target_link_libraries(television_test core)
