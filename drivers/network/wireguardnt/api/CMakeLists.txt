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

set(WIREGUARD_DRIVER_PACKAGE_DIR ${CMAKE_CURRENT_BINARY_DIR}/../wireguard-driver-package)
get_filename_component(WIREGUARD_DRIVER_PACKAGE_DIR ${WIREGUARD_DRIVER_PACKAGE_DIR} ABSOLUTE)
set(WIREGUARD_DRIVER_INF ${WIREGUARD_DRIVER_PACKAGE_DIR}/wireguard.inf)
set(WIREGUARD_DRIVER_SYS ${WIREGUARD_DRIVER_PACKAGE_DIR}/wireguard.sys)
set(WIREGUARD_DRIVER_CAT ${WIREGUARD_DRIVER_PACKAGE_DIR}/wireguard.cat)
set(WIREGUARD_CATALOG_FILE "" CACHE FILEPATH "WDK-generated catalog matching the WireGuard INF and SYS files")
set(WIREGUARD_INF2CAT_EXECUTABLE "" CACHE FILEPATH "Path to the Windows WDK Inf2Cat executable")

add_custom_command(
    OUTPUT ${WIREGUARD_DRIVER_INF} ${WIREGUARD_DRIVER_SYS}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${WIREGUARD_DRIVER_PACKAGE_DIR}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_BINARY_DIR}/../wireguard.inf ${WIREGUARD_DRIVER_INF}
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:liberntwg> ${WIREGUARD_DRIVER_SYS}
    DEPENDS liberntwg liberntwg_inf_files
    VERBATIM)

if(WIREGUARD_CATALOG_FILE)
    if(NOT EXISTS ${WIREGUARD_CATALOG_FILE})
        message(FATAL_ERROR "WIREGUARD_CATALOG_FILE does not exist: ${WIREGUARD_CATALOG_FILE}")
    endif()
    add_custom_command(
        OUTPUT ${WIREGUARD_DRIVER_CAT}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${WIREGUARD_CATALOG_FILE} ${WIREGUARD_DRIVER_CAT}
        DEPENDS ${WIREGUARD_CATALOG_FILE} ${WIREGUARD_DRIVER_INF} ${WIREGUARD_DRIVER_SYS}
        VERBATIM)
else()
    if(NOT WIREGUARD_INF2CAT_EXECUTABLE)
        find_program(WIREGUARD_INF2CAT_EXECUTABLE NAMES Inf2Cat.exe Inf2Cat)
    endif()
    if(NOT WIREGUARD_INF2CAT_EXECUTABLE)
        message(FATAL_ERROR "ENABLE_WIREGUARD requires WDK Inf2Cat or WIREGUARD_CATALOG_FILE")
    endif()
    if(ARCH STREQUAL "amd64")
        set(WIREGUARD_INF2CAT_OS "10_X64,10_GE_X64")
    elseif(ARCH STREQUAL "i386")
        set(WIREGUARD_INF2CAT_OS "10_X86")
    else()
        set(WIREGUARD_INF2CAT_OS "10_GE_ARM64")
    endif()
    add_custom_command(
        OUTPUT ${WIREGUARD_DRIVER_CAT}
        COMMAND ${WIREGUARD_INF2CAT_EXECUTABLE} /driver:${WIREGUARD_DRIVER_PACKAGE_DIR} /os:${WIREGUARD_INF2CAT_OS} /uselocaltime
        DEPENDS ${WIREGUARD_DRIVER_INF} ${WIREGUARD_DRIVER_SYS}
        VERBATIM)
endif()

add_custom_target(wireguard_driver_package DEPENDS ${WIREGUARD_DRIVER_INF} ${WIREGUARD_DRIVER_SYS} ${WIREGUARD_DRIVER_CAT})
set(WIREGUARD_RESOURCE_SCRIPT ${CMAKE_CURRENT_BINARY_DIR}/wireguard-resources.rc)
file(WRITE ${WIREGUARD_RESOURCE_SCRIPT}
    "#include <windows.h>\nwireguard.cat RCDATA \"${WIREGUARD_DRIVER_CAT}\"\nwireguard.inf RCDATA \"${WIREGUARD_DRIVER_INF}\"\nwireguard.sys RCDATA \"${WIREGUARD_DRIVER_SYS}\"\n")
target_sources(liberntwireguard PRIVATE ${WIREGUARD_RESOURCE_SCRIPT})
set_source_files_properties(${WIREGUARD_RESOURCE_SCRIPT} PROPERTIES OBJECT_DEPENDS "${WIREGUARD_DRIVER_CAT};${WIREGUARD_DRIVER_INF};${WIREGUARD_DRIVER_SYS}")
add_dependencies(liberntwireguard wireguard_driver_package)

add_cd_file(TARGET liberntwireguard DESTINATION reactos/system32 NO_CAB FOR all)
