cmake_minimum_required(VERSION 3.14)

if(NOT DEFINED ENV{VITASDK})
  message(FATAL_ERROR "VITASDK is not set")
endif()

set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "Vita toolchain")
project(pt19plus_runner C CXX)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)
set(VITA_MKSFOEX_FLAGS "-d ATTRIBUTE2=12")

set(CMAKE_C_STANDARD 99)
set(PORT_VERSION "01.01" CACHE STRING "Vita APP_VER (NN.NN)")
set(PORT_BUILD_LABEL "source" CACHE STRING "Build label")
set(PORT_BUILD_DATE "local" CACHE STRING "Build date")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O2 -Wall -Wextra -mfloat-abi=softfp")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -mfloat-abi=softfp")

set(BUTTERSCOTCH_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/butterscotch" CACHE PATH "Butterscotch source dir")
set(VITAGL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/vitaGL" CACHE PATH "vitaGL dir")

file(GLOB BS_COMMON_SOURCES ${BUTTERSCOTCH_DIR}/src/*.c)
file(GLOB BS_GL_SOURCES
  ${BUTTERSCOTCH_DIR}/src/gl_common/*.c
  ${BUTTERSCOTCH_DIR}/src/gl/*.c
  ${BUTTERSCOTCH_DIR}/src/image/*.c
)

add_executable(${PROJECT_NAME}
  source/playable_main.c
  source/vita_frame_pacer.c
  source/vita_gl_quad.c
  source/vita_trophies.c
  source/wolffs_room_intro.c
  ${BS_COMMON_SOURCES}
  ${BS_GL_SOURCES}
  ${BUTTERSCOTCH_DIR}/src/audio/openal/al_audio_system.c
  ${BUTTERSCOTCH_DIR}/src/audio/openal/wave.c
  ${BUTTERSCOTCH_DIR}/src/audio/fmod_wrapper.c
  ${BUTTERSCOTCH_DIR}/src/android/stb_impl.c
  ${BUTTERSCOTCH_DIR}/vendor/md5/md5.c
  ${BUTTERSCOTCH_DIR}/vendor/sha1/sha1.c
  ${BUTTERSCOTCH_DIR}/vendor/base64/base64.c
  ${BUTTERSCOTCH_DIR}/vendor/bzip2/bz_internal_error.c
  ${BUTTERSCOTCH_DIR}/vendor/bzip2/bzlib.c
  ${BUTTERSCOTCH_DIR}/vendor/bzip2/crctable.c
  ${BUTTERSCOTCH_DIR}/vendor/bzip2/decompress.c
  ${BUTTERSCOTCH_DIR}/vendor/bzip2/huffman.c
  ${BUTTERSCOTCH_DIR}/vendor/bzip2/randtable.c
)

set_target_properties(${PROJECT_NAME} PROPERTIES LINKER_LANGUAGE CXX)

target_include_directories(${PROJECT_NAME} PRIVATE
  source
  ${VITAGL_DIR}/source
  ${BUTTERSCOTCH_DIR}/src
  ${BUTTERSCOTCH_DIR}/vendor/stb/ds
  ${BUTTERSCOTCH_DIR}/vendor/stb/image
  ${BUTTERSCOTCH_DIR}/vendor/stb/image_write
  ${BUTTERSCOTCH_DIR}/src/image
  ${BUTTERSCOTCH_DIR}/src/gl_common
  ${BUTTERSCOTCH_DIR}/src/gl
  ${BUTTERSCOTCH_DIR}/src/gl_legacy
  ${BUTTERSCOTCH_DIR}/src/audio/openal
  ${BUTTERSCOTCH_DIR}/vendor/bzip2
  ${BUTTERSCOTCH_DIR}/vendor/md5
  ${BUTTERSCOTCH_DIR}/vendor/sha1
  ${BUTTERSCOTCH_DIR}/vendor/base64
  ${BUTTERSCOTCH_DIR}/vendor/stb/vorbis
  $ENV{VITASDK}/share/gcc-arm-vita-eabi/samples/common
)

target_compile_definitions(${PROJECT_NAME} PRIVATE
  ENABLE_WAD17 ENABLE_MODERN_GL ENABLE_GLES PLATFORM_VITA PIZZA_MODERN_GL PIZZA_19_PLUS USE_OPENAL
  VITA_MODERN_TX_CACHE_ROOT="ux0:data/pt19plus/texture-cache"
  VITA_SHADER_CACHE_ROOT="ux0:data/pt19plus/shader-cache"
  VITA_MODERN_PVR_ROOT="ux0:data/pt19plus/pvr"
  VITA_ROOM_MANIFEST_PATH="ux0:data/pt19plus/room-texture-manifest.rtm"
  BUTTERSCOTCH_COMMIT_HASH="${PORT_BUILD_LABEL}"
  BUTTERSCOTCH_COMMIT_DATE="${PORT_BUILD_DATE}"
)

target_link_libraries(${PROJECT_NAME}
  ${VITAGL_DIR}/libvitaGL.a
  vitashark
  SceShaccCgExt
  taihen_stub
  SceShaccCg_stub
  SceAppMgr_stub
  SceAppUtil_stub
  SceCommonDialog_stub
  SceNpTrophy_stub
  SceCtrl_stub
  SceDisplay_stub
  SceGxm_stub
  SceKernelDmacMgr_stub
  ScePower_stub
  SceRtc_stub
  SceSysmem_stub
  SceTouch_stub
  kubridge_stub
  mathneon
  openal
  pthread
  SceAudio_stub
  SceAudioIn_stub
  z
  m
)

set(PACKAGING_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../packaging" CACHE PATH "Extracted VPK resources")

file(GLOB VPK_ASSETS_LOADING CONFIGURE_DEPENDS "${PACKAGING_DIR}/assets/loading/*")
file(GLOB VPK_ASSETS_INTRO_WOLFF CONFIGURE_DEPENDS "${PACKAGING_DIR}/assets/intro_wolff/*")
file(GLOB VPK_ASSETS_MANUAL CONFIGURE_DEPENDS "${PACKAGING_DIR}/assets/manual/*.png")

set(VPK_ASSET_FILES "")
foreach(f ${VPK_ASSETS_LOADING})
  get_filename_component(fname "${f}" NAME)
  list(APPEND VPK_ASSET_FILES "${f}" "assets/loading/${fname}")
endforeach()
foreach(f ${VPK_ASSETS_INTRO_WOLFF})
  get_filename_component(fname "${f}" NAME)
  list(APPEND VPK_ASSET_FILES "${f}" "assets/intro_wolff/${fname}")
endforeach()
foreach(f ${VPK_ASSETS_MANUAL})
  get_filename_component(fname "${f}" NAME)
  list(APPEND VPK_ASSET_FILES "${f}" "assets/manual/${fname}")
  list(APPEND VPK_ASSET_FILES "${f}" "sce_sys/manual/${fname}")
endforeach()

# Stage Live Area files from "../assets/Live Area" into a space-free build path for vita-pack-vpk
set(LIVEAREA_STAGE "${CMAKE_BINARY_DIR}/livearea")
file(MAKE_DIRECTORY "${LIVEAREA_STAGE}")
foreach(la_file icon0.png pic0.png startup.png bg0.png template.xml)
  configure_file("${PACKAGING_DIR}/livearea/${la_file}" "${LIVEAREA_STAGE}/${la_file}" COPYONLY)
endforeach()

vita_create_self(eboot.bin ${PROJECT_NAME} UNSAFE)
vita_create_vpk(PizzaTower19Plus.vpk PT19PLUS1 eboot.bin
  VERSION ${PORT_VERSION}
  NAME "Pizza Tower '19 Plus"
  FILE
    ${LIVEAREA_STAGE}/icon0.png sce_sys/icon0.png
    ${LIVEAREA_STAGE}/pic0.png sce_sys/pic0.png
    ${LIVEAREA_STAGE}/startup.png sce_sys/livearea/contents/startup.png
    ${LIVEAREA_STAGE}/bg0.png sce_sys/livearea/contents/bg0.png
    ${LIVEAREA_STAGE}/template.xml sce_sys/livearea/contents/template.xml
    ${PACKAGING_DIR}/trophy/TROPHY.TRP sce_sys/trophy/PTSG00019_00/TROPHY.TRP
    ${PACKAGING_DIR}/assets/pt19plus_patch.pak assets/pt19plus_patch.pak
    ${VPK_ASSET_FILES}
)
