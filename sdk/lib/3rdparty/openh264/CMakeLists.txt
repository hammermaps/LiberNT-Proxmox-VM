set(OPENH264_SOURCE_DIR "${REACTOS_SOURCE_DIR}/submodules/openh264")
if(NOT EXISTS "${OPENH264_SOURCE_DIR}/codec/api/wels/codec_api.h")
    message(FATAL_ERROR "OpenH264: the openh264 feed is not checked out. Run scripts/feeds update openh264.")
endif()

file(GLOB_RECURSE OPENH264_COMMON_SOURCES CONFIGURE_DEPENDS
    "${OPENH264_SOURCE_DIR}/codec/common/src/*.c"
    "${OPENH264_SOURCE_DIR}/codec/common/src/*.cpp")
file(GLOB_RECURSE OPENH264_DECODER_SOURCES CONFIGURE_DEPENDS
    "${OPENH264_SOURCE_DIR}/codec/decoder/core/src/*.c"
    "${OPENH264_SOURCE_DIR}/codec/decoder/core/src/*.cpp"
    "${OPENH264_SOURCE_DIR}/codec/decoder/plus/src/*.c"
    "${OPENH264_SOURCE_DIR}/codec/decoder/plus/src/*.cpp")
file(GLOB_RECURSE OPENH264_ENCODER_SOURCES CONFIGURE_DEPENDS
    "${OPENH264_SOURCE_DIR}/codec/encoder/core/src/*.c"
    "${OPENH264_SOURCE_DIR}/codec/encoder/core/src/*.cpp"
    "${OPENH264_SOURCE_DIR}/codec/encoder/plus/src/*.c"
    "${OPENH264_SOURCE_DIR}/codec/encoder/plus/src/*.cpp")
file(GLOB_RECURSE OPENH264_PROCESSING_SOURCES CONFIGURE_DEPENDS
    "${OPENH264_SOURCE_DIR}/codec/processing/src/*.c"
    "${OPENH264_SOURCE_DIR}/codec/processing/src/*.cpp")
foreach(_source_list OPENH264_COMMON_SOURCES OPENH264_DECODER_SOURCES OPENH264_ENCODER_SOURCES OPENH264_PROCESSING_SOURCES)
    list(FILTER ${_source_list} EXCLUDE REGEX "/(arm|arm64|x86|loongarch|mips)/")
endforeach()

set(_openh264_generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(MAKE_DIRECTORY "${_openh264_generated}")
configure_file("${OPENH264_SOURCE_DIR}/codec/common/inc/version.h" "${_openh264_generated}/version.h" COPYONLY)
file(WRITE "${_openh264_generated}/version_gen.h" "#ifndef VERSION_GEN_H\n#define VERSION_GEN_H\n#define VERSION_NUMBER \"2.6.0\"\n#endif\n")

add_library(openh264_common OBJECT ${OPENH264_COMMON_SOURCES})
target_include_directories(openh264_common BEFORE PRIVATE
    "${_openh264_generated}" "${OPENH264_SOURCE_DIR}/codec/api/wels"
    "${OPENH264_SOURCE_DIR}/codec/common/inc")

add_library(openh264_decoder OBJECT ${OPENH264_DECODER_SOURCES})
target_include_directories(openh264_decoder BEFORE PRIVATE
    "${_openh264_generated}" "${OPENH264_SOURCE_DIR}/codec/api/wels"
    "${OPENH264_SOURCE_DIR}/codec/common/inc"
    "${OPENH264_SOURCE_DIR}/codec/decoder/core/inc"
    "${OPENH264_SOURCE_DIR}/codec/decoder/plus/inc")

add_library(openh264_encoder OBJECT ${OPENH264_ENCODER_SOURCES})
target_include_directories(openh264_encoder BEFORE PRIVATE
    "${_openh264_generated}" "${OPENH264_SOURCE_DIR}/codec/api/wels"
    "${OPENH264_SOURCE_DIR}/codec/common/inc"
    "${OPENH264_SOURCE_DIR}/codec/encoder/core/inc"
    "${OPENH264_SOURCE_DIR}/codec/encoder/plus/inc"
    "${OPENH264_SOURCE_DIR}/codec/processing/interface")

add_library(openh264_processing OBJECT ${OPENH264_PROCESSING_SOURCES})
target_include_directories(openh264_processing BEFORE PRIVATE
    "${_openh264_generated}" "${OPENH264_SOURCE_DIR}/codec/api/wels"
    "${OPENH264_SOURCE_DIR}/codec/common/inc"
    "${OPENH264_SOURCE_DIR}/codec/processing/interface"
    "${OPENH264_SOURCE_DIR}/codec/processing/src/common"
    "${OPENH264_SOURCE_DIR}/codec/processing/src/adaptivequantization"
    "${OPENH264_SOURCE_DIR}/codec/processing/src/downsample"
    "${OPENH264_SOURCE_DIR}/codec/processing/src/scrolldetection"
    "${OPENH264_SOURCE_DIR}/codec/processing/src/vaacalc")

foreach(_target openh264_common openh264_decoder openh264_encoder openh264_processing)
    target_compile_definitions(${_target} PRIVATE _WIN32 WIN32 GENERATED_VERSION_HEADER _M_CEE_PURE)
endforeach()

add_library(openh264 SHARED
    $<TARGET_OBJECTS:openh264_common>
    $<TARGET_OBJECTS:openh264_decoder>
    $<TARGET_OBJECTS:openh264_encoder>
    $<TARGET_OBJECTS:openh264_processing>
    "${CMAKE_CURRENT_LIST_DIR}/libernt_compat.c"
    "${OPENH264_SOURCE_DIR}/openh264.def")
target_compile_definitions(openh264 PRIVATE _WIN32 WIN32 _M_CEE_PURE)
set_target_properties(openh264 PROPERTIES PREFIX "" OUTPUT_NAME "openh264")
target_link_libraries(openh264 cpprt)
set_module_type(openh264 win32dll)
add_importlibs(openh264 kernel32 msvcrt ntdll)
add_dependencies(openh264 psdk)
add_cd_file(FILE "${OPENH264_SOURCE_DIR}/LICENSE" DESTINATION reactos/system32/rdpserver/licenses NAME_ON_CD OpenH264-LICENSE FOR all)
