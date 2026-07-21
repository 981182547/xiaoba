# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

if(WIN32)
    set(CMAKE_NINJA_FORCE_RESPONSE_FILE ON CACHE BOOL "" FORCE)
endif()

# Add this line to disable the specific warning
add_compile_options(-Wno-missing-field-initializers)

list(APPEND EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/local_components/espressif__esp_mmap_assets"
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# "Trim" the build. Include the minimal set of components, main, and anything it depends on.
idf_build_set_property(MINIMAL_BUILD ON)
idf_build_set_property(COMPONENTS esp_emote_gen_player APPEND)
idf_build_set_property(COMPONENTS espressif__esp_mmap_assets APPEND)

set(PROJECT_VER "2.2.5")
project(xiaozhi)
