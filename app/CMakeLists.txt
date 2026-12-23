cmake_minimum_required(VERSION 3.16)
project(VitaCloudSave C)

include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "VitaCloudSave")
set(VITA_TITLEID  "VCS000001")
set(VITA_VERSION  "02.16")

set(SYSROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/sysroot")
set(PFS_USER_STUB_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../build/pfs_user/stubs")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -O2")

include_directories(
  "${CMAKE_CURRENT_SOURCE_DIR}/src"
  "${CMAKE_CURRENT_SOURCE_DIR}/../modules"
  "${SYSROOT}/include"
)

link_directories(
  "${SYSROOT}/lib"
  "${PFS_USER_STUB_DIR}"
)

add_executable(${PROJECT_NAME}
  src/main.c
  src/config.c
  src/game_info.c
  src/pfs_save.c
  src/webdav.c
  src/ui.c
  src/ime.c
)

target_link_libraries(${PROJECT_NAME}
  VcsPfsUser_stub
  taihen_stub
  vita2d
  curl
  mbedtls
  mbedx509
  mbedcrypto
  everest
  p256m
  zip
  zstd
  lzma
  bz2
  crypto
  png16
  jpeg
  freetype
  z
  pthread
  m
  SceDisplay_stub
  SceGxm_stub
  SceSysmodule_stub
  SceCtrl_stub
  SceTouch_stub
  ScePgf_stub
  ScePvf_stub
  SceCommonDialog_stub
  SceAppMgr_stub
  SceAppUtil_stub
  SceNet_stub
  SceNetCtl_stub
  SceRtc_stub
  SceVshBridge_stub
)

vita_create_self(eboot.bin ${PROJECT_NAME} UNSAFE)

vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE "${CMAKE_CURRENT_SOURCE_DIR}/sce_sys/icon0.png"                        sce_sys/icon0.png
  FILE "${CMAKE_CURRENT_SOURCE_DIR}/sce_sys/livearea/contents/bg.png"         sce_sys/livearea/contents/bg.png
  FILE "${CMAKE_CURRENT_SOURCE_DIR}/sce_sys/livearea/contents/startup.png"    sce_sys/livearea/contents/startup.png
  FILE "${CMAKE_CURRENT_SOURCE_DIR}/sce_sys/livearea/contents/template.xml"   sce_sys/livearea/contents/template.xml
  FILE "${CMAKE_CURRENT_SOURCE_DIR}/../build/pfs_kernel/vcs_pfs_kernel.skprx" sce_module/vcs_pfs_kernel.skprx
  FILE "${CMAKE_CURRENT_SOURCE_DIR}/../build/pfs_user/vcs_pfs_user.suprx"     sce_module/vcs_pfs_user.suprx
  FILE "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/certs/cacert.pem"          data/cacert.pem
)
