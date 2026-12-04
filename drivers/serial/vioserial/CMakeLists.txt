list(APPEND SOURCE
    Buffer.c
    Control.c
    Device.c
    Driver.c
    IsrDpc.c
    Port.c
    utils.c)

add_library(vioserial MODULE ${SOURCE})
target_link_libraries(vioserial virtiowdf virtio)
target_include_directories(vioserial PRIVATE
    ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/virtio
    ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/virtio/wdf
    ${REACTOS_SOURCE_DIR}/sdk/include/wdf/kmdf/1.33)
set_module_type(vioserial kmdfdriver KMDF_VERSION 1.33)
add_importlibs(vioserial ntoskrnl hal)
add_cd_file(TARGET vioserial DESTINATION reactos/system32/drivers NO_CAB FOR all)
add_driver_inf(vioserial vioserial.inf)
add_pch(vioserial precomp.h SOURCE)
