add_library(wireguardprovider MODULE wireguard_provider.cpp wireguard_provider.def)
remove_definitions(
    -DNDIS650_MINIPORT
    -DNDIS689_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_WDM
    -D_KERNEL_MODE
    -DPOOL_ZERO_DOWN_LEVEL_SUPPORT
    -DPOOL_NX_OPTIN=1)
set_module_type(wireguardprovider win32dll UNICODE)
set_target_properties(wireguardprovider PROPERTIES OUTPUT_NAME "vpnprovider-wireguard")
target_include_directories(wireguardprovider PRIVATE ${REACTOS_SOURCE_DIR}/drivers/network/wireguardnt/api)
target_link_libraries(wireguardprovider uuid cppstl cpprt)
add_importlibs(wireguardprovider advapi32 dnsapi ws2_32 iphlpapi msvcrt kernel32 ntdll)
add_cd_file(TARGET wireguardprovider DESTINATION reactos/system32/vpnproviders FOR all)
