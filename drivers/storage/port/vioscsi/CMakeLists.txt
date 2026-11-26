include_directories(${REACTOS_SOURCE_DIR}/sdk/lib/drivers/virtio)

list(APPEND SOURCE
    helper.c
    utils.c
    vioscsi.c
    virtio_pci.c)

add_library(vioscsi MODULE ${SOURCE})
target_link_libraries(vioscsi virtio)
set_module_type(vioscsi kernelmodedriver)
add_importlibs(vioscsi storport ntoskrnl)
add_cd_file(TARGET vioscsi DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(vioscsi vioscsi.inf)

if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(vioscsi PRIVATE -Wno-switch)
endif()
