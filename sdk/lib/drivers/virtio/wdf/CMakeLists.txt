add_library(virtiowdf STATIC
    Callbacks.c
    Dma.c
    MemPortIO.c
    PCI.c
    VirtIOWdf.c)

target_link_libraries(virtiowdf virtio)
target_include_directories(virtiowdf PRIVATE
    ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/virtio
    ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/virtio/wdf
    ${REACTOS_SOURCE_DIR}/sdk/include/wdf/kmdf/1.33)
