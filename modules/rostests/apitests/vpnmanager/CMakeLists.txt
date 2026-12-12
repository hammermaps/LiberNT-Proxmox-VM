list(APPEND SOURCE
    DnsSettings.cpp
    Policy.c
    WireGuardLibrary.c
    testlist.c)

add_executable(vpnmanager_apitest ${SOURCE})
target_link_libraries(vpnmanager_apitest wine)
target_include_directories(vpnmanager_apitest PRIVATE
    ${REACTOS_SOURCE_DIR}/base/services/vpnsvc
    ${REACTOS_SOURCE_DIR}/drivers/network/wireguardnt/provider)
set_module_type(vpnmanager_apitest win32cui)
add_importlibs(vpnmanager_apitest iphlpapi ws2_32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET vpnmanager_apitest)
