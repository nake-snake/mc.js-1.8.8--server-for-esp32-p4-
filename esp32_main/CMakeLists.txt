# The following lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32p4_mc_server)

# 人数上限 100：CONFIG_LWIP_MAX_SOCKETS=128 超过 61，按 lwip Kconfig 指引
# 必须把 FD_SETSIZE 设为 socket 数 + 标准输入输出等预留 fd（+8=136）。
# FD_SETSIZE 来自 newlib 的 sys/types.h，vfs 与 lwip 都包含它，
# 因此给 newlib 组件加全局编译定义（PUBLIC 传播给依赖它的组件）。
# 需在 project() 之后设置（此前组件尚未注册）。
idf_component_get_property(newlib_comp newlib COMPONENT_LIB)
target_compile_definitions(${newlib_comp} PUBLIC FD_SETSIZE=136)
