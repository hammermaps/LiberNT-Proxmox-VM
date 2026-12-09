remove_definitions(
    -DNDIS650_MINIPORT
    -DNDIS689_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_WDM
    -D_KERNEL_MODE
    -DPOOL_ZERO_DOWN_LEVEL_SUPPORT
    -DPOOL_NX_OPTIN=1)

list(APPEND SOURCE
    adapter.c
    configuration.c
    driver.c
    logger.c
    main.c
    namespace.c
    registry.c
    resource.c
    rundll32.c)

spec2def(liberntwireguard.dll liberntwireguard.spec ADD_IMPORTLIB)

add_library(liberntwireguard SHARED ${SOURCE} ${CMAKE_CURRENT_BINARY_DIR}/liberntwireguard.def)
set_module_type(liberntwireguard win32dll UNICODE)
set_target_properties(liberntwireguard PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON OUTPUT_NAME wireguard)
target_include_directories(liberntwireguard PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_compile_definitions(liberntwireguard PRIVATE static_assert=_Static_assert WIREGUARD_VERSION_MAJ=1 WIREGUARD_VERSION_MIN=1 WIREGUARD_VERSION_REL=0 WIREGUARD_VERSION="1.1")
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(liberntwireguard PRIVATE -Wno-macro-redefined)
    target_compile_definitions(liberntwireguard PRIVATE DECLSPEC_ALLOCATOR=)
endif()
target_link_libraries(liberntwireguard uuid)
add_importlibs(liberntwireguard advapi32 cfgmgr32 iphlpapi ole32 setupapi shlwapi shell32 version msvcrt ntdll kernel32)
add_cd_file(TARGET liberntwireguard DESTINATION reactos/system32 NO_CAB FOR all)
