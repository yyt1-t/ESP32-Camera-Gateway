# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

# 自定义组件目录（BSP）
set(EXTRA_COMPONENT_DIRS component)

# 项目路径含中文时 ccache 4.12.1 会报 Illegal byte sequence，禁用 ccache
set(CCACHE_ENABLE OFF)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32_camera_gateway)
