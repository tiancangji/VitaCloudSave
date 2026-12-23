cmake_minimum_required(VERSION 3.16)
project(vitacloud_ui C CXX)

include("${VITASDK}/share/vita.cmake" REQUIRED)

set(PAF_SYSROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/paf_sysroot")
set(DEPS_SYSROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/sysroot")
set(PFS_USER_STUB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../build/pfs_user/stubs")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu11 -Wl,-q -Wall -O2 -ffunction-sections -fdata-sections -fno-builtin -fshort-wchar")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -std=gnu++11 -fno-rtti -fno-exceptions -Wl,-q -Wall -O2 -ffunction-sections -fdata-sections -fno-builtin -fshort-wchar -Wno-unused-function -Wno-sign-compare")

include_directories(
  "${PAF_SYSROOT}/include"
  "${DEPS_SYSROOT}/include"
  "${CMAKE_CURRENT_SOURCE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../modules"
)

link_directories(
  "${PAF_SYSROOT}/lib"
  "${DEPS_SYSROOT}/lib"
  "${PFS_USER_STUB_DIR}"
)

add_executable(${PROJECT_NAME}
  main.cpp
  paf_libc_shim.c
  tls_webdav.c
  pfs_zip.c
  rco_patch.c
)

set_target_properties(${PROJECT_NAME} PROPERTIES
  LINK_FLAGS "-nostartfiles -nostdlib -Wl,--gc-sections -Wl,-u,module_start,-u,module_stop -Wl,--no-wchar-size-warning"
  COMPILE_FLAGS "-D__declspec(__v__)=/**/"
)

target_link_libraries(${PROJECT_NAME}
  mbedtls
  mbedx509
  mbedcrypto
  z
  ScePaf_stub_weak
  SceCommonGuiDialog_stub_weak
  SceNetCtl_stub_weak
  SceNet_stub_weak
  SceAppMgr_stub
  SceIofilemgr_stub
  SceSysmem_stub
  SceLibKernel_stub
  SceKernelThreadMgr_stub
  SceRtc_stub
  SceVshBridge_stub_weak
  VcsPfsUser_stub_weak
  taihen_stub
  gcc
)

vita_create_self(vitacloud_ui.suprx ${PROJECT_NAME}
  CONFIG ${CMAKE_CURRENT_SOURCE_DIR}/exports.yml
  UNSAFE
)
