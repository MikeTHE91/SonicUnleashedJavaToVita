cmake_minimum_required(VERSION 3.16)

option(BUILD_HEADLESS "Build Linux/host headless verification binary instead of PS Vita VPK" OFF)

if(NOT BUILD_HEADLESS)
  if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
    if(DEFINED ENV{VITASDK})
      set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain file")
    else()
      message(FATAL_ERROR "Please define VITASDK or pass -DBUILD_HEADLESS=ON for host test builds.")
    endif()
  endif()
endif()

project(SonicUnleashedVita LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CORE_SOURCES
  src/main.cpp
  src/jvm/jar_loader.cpp
  src/jvm/class_file.cpp
  src/jvm/jvm.cpp
  src/j2me/graphics.cpp
  src/j2me/midp_runtime.cpp
  src/audio/midi_synth.cpp
)

if(BUILD_HEADLESS)
  add_executable(sonic_headless
    ${CORE_SOURCES}
    src/platform/platform_headless.cpp
  )
  target_compile_options(sonic_headless PRIVATE -O2 -Wall -Wextra)
  target_link_libraries(sonic_headless PRIVATE m)
else()
  include("${VITASDK}/share/vita.cmake" REQUIRED)

  set(VITA_APP_NAME "Sonic Unleashed")
  set(VITA_TITLEID  "SOUN00129")
  set(VITA_VERSION  "01.29")

  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -ffast-math -Wall -Wno-unused-parameter")

  add_executable(${PROJECT_NAME}
    ${CORE_SOURCES}
    src/platform/platform_vita.cpp
  )

  target_link_libraries(${PROJECT_NAME}
    vita2d
    freetype
    png
    jpeg
    z
    m
    SceDisplay_stub
    SceGxm_stub
    SceSysmodule_stub
    SceCtrl_stub
    SceTouch_stub
    SceAudio_stub
    ScePower_stub
    ScePgf_stub
    ScePvf_stub
    SceCommonDialog_stub
    SceAppMgr_stub
  )

  vita_create_self(eboot.bin ${PROJECT_NAME})

  vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} eboot.bin
    VERSION ${VITA_VERSION}
    NAME ${VITA_APP_NAME}
    FILE sce_sys/icon0.png sce_sys/icon0.png
    FILE sce_sys/pic0.png sce_sys/pic0.png
    FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
    FILE sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
    FILE sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
    FILE data/bezel.png data/bezel.png
    FILE Sonic-Unleashed_J2ME_EN_v129.jar data/Sonic-Unleashed_J2ME_EN_v129.jar
  )
endif()
