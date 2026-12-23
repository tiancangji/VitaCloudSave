cmake_minimum_required(VERSION 3.16)
project(vcs_pfs_user C)

include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -O3 -nostdlib")

link_directories("${CMAKE_CURRENT_BINARY_DIR}/../pfs_kernel/stubs")

add_executable(${PROJECT_NAME} main.c)

target_link_libraries(${PROJECT_NAME}
  VcsPfsKernel_stub
)

vita_create_self(vcs_pfs_user.suprx ${PROJECT_NAME}
  CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml
  UNSAFE
)
