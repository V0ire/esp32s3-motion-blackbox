cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS ../components)
set(COMPONENTS main blackbox_storage)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32s3_sd_test)
