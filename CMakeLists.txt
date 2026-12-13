# 设置cmake的最低版本和项目名称
cmake_minimum_required(VERSION 3.0)
project(mprpc)

# 生成debug版本，可以进行gdb调试
set(CMAKE_BUILD_TYPE "Debug")

# 设置项目可执行文件输出的路径
set(EXECUTABLE_OUTPUT_PATH ${PROJECT_SOURCE_DIR}/bin)
# 设置项目库文件输出的路径
set(LIBRARY_OUTPUT_PATH ${PROJECT_SOURCE_DIR}/lib)

# prometheus-cpp：本地优先用 third_party（不入库），CI 环境用 builder 镜像内装到 /usr/local 的版本
if(EXISTS ${PROJECT_SOURCE_DIR}/third_party/prometheus-cpp/include)
  set(PROMETHEUS_CPP_ROOT ${PROJECT_SOURCE_DIR}/third_party/prometheus-cpp)
else()
  set(PROMETHEUS_CPP_ROOT /usr/local)
endif()

# 设置项目编译头文件搜索路径 -I
include_directories(${PROJECT_SOURCE_DIR}/src/include)
include_directories(${PROMETHEUS_CPP_ROOT}/include)
include_directories(${PROJECT_SOURCE_DIR}/example)
# 设置项目库文件搜索路径 -L
link_directories(${PROJECT_SOURCE_DIR}/lib)
link_directories(${PROMETHEUS_CPP_ROOT}/lib)

# src包含了mprpc框架所有的相关代码
add_subdirectory(src)
# example包含了mprpc框架使用的示例代码
add_subdirectory(example)