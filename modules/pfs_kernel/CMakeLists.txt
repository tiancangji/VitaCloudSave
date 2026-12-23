cmake_minimum_required(VERSION 3.16)
project(vcs_pfs_kernel C)

include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -O3 -fno-inline -nostdlib")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fno-rtti -fno-exceptions")

add_executable(${PROJECT_NAME} main.c)

target_link_libraries(${PROJECT_NAME}
  taihenForKernel_stub
  taihenModuleUtils_stub
  SceSysmemForDriver_stub
  SceSysclibForDriver_stub
  SceThreadmgrForDriver_stub
  SceCpuForDriver_stub
  SceModulemgrForKernel_stub
)

vita_create_self(vcs_pfs_kernel.skprx ${PROJECT_NAME}
  CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml
  UNSAFE
)
