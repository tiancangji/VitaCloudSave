cmake_minimum_required(VERSION 3.16)
project(vitacloud_shell_native C)

include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -fno-builtin -Wl,-q -Wall -O2 -nostdlib")

add_executable(${PROJECT_NAME} main.c)

target_link_libraries(${PROJECT_NAME}
  taihen_stub
  SceLibKernel_stub
  SceKernelThreadMgr_stub
  SceIofilemgr_stub
)

vita_create_self(vitacloud_shell.suprx ${PROJECT_NAME}
  CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml
  UNSAFE
)
