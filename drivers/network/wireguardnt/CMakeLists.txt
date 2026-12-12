add_definitions(
    -DNDIS650_MINIPORT
    -DNDIS689_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_WDM
    -D_KERNEL_MODE
    -DPOOL_ZERO_DOWN_LEVEL_SUPPORT
    -DPOOL_NX_OPTIN=1)

add_library(liberntwg MODULE
    allowedips.c
    cookie.c
    crypto.c
    device.c
    ioctl.c
    logging.c
    main.c
    memory.c
    noise.c
    nsi.c
    peer.c
    peerlookup.c
    queueing.c
    ratelimiter.c
    rcu.c
    receive.c
    send.c
    socket.c
    timers.c
    wireguard.rc)

if(ARCH STREQUAL "amd64")
    find_program(WIREGUARD_LLVM_ML NAMES llvm-ml HINTS /opt/rosbe/llvm-mingw/bin REQUIRED)
    find_program(WIREGUARD_PYTHON3 NAMES python3 REQUIRED)
    set(WIREGUARD_AMD64_CRYPTO_ASM ${CMAKE_CURRENT_BINARY_DIR}/crypto-amd64-llvm.asm)
    set(WIREGUARD_AMD64_CRYPTO_OBJECT ${CMAKE_CURRENT_BINARY_DIR}/crypto-amd64.obj)
    add_custom_command(
        OUTPUT ${WIREGUARD_AMD64_CRYPTO_ASM} ${WIREGUARD_AMD64_CRYPTO_OBJECT}
        COMMAND ${WIREGUARD_PYTHON3} ${CMAKE_CURRENT_SOURCE_DIR}/prepare_llvm_masm.py
            ${CMAKE_CURRENT_SOURCE_DIR}/crypto-amd64.asm ${WIREGUARD_AMD64_CRYPTO_ASM}
        COMMAND ${WIREGUARD_LLVM_ML} --m64 /c /Fo${WIREGUARD_AMD64_CRYPTO_OBJECT} ${WIREGUARD_AMD64_CRYPTO_ASM}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/crypto-amd64.asm ${CMAKE_CURRENT_SOURCE_DIR}/prepare_llvm_masm.py
        VERBATIM)
    target_sources(liberntwg PRIVATE ${WIREGUARD_AMD64_CRYPTO_OBJECT})
endif()

set_module_type(liberntwg kernelmodedriver)
set_target_properties(liberntwg PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
set_target_properties(liberntwg PROPERTIES OUTPUT_NAME wireguard)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(liberntwg PRIVATE -Wno-unknown-pragmas)
    set_source_files_properties(crypto.c PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Debug>:-O1>")
endif()
target_compile_definitions(liberntwg PRIVATE
    NDIS_MINIPORT_MINIMUM_MAJOR_VERSION=6
    NDIS_MINIPORT_MINIMUM_MINOR_VERSION=50
    static_assert=_Static_assert
    WIREGUARD_VERSION_MAJ=1
    WIREGUARD_VERSION_MIN=1
    WIREGUARD_VERSION_REL=0
    WIREGUARD_VERSION=\"1.1\")
target_link_libraries(liberntwg uuid wdmguid ${PSEH_LIB})
add_importlibs(liberntwg ndis netio ksecdd ntoskrnl hal)
add_cd_file(TARGET liberntwg DESTINATION reactos/system32/drivers NO_CAB FOR all)

if(ARCH STREQUAL "amd64")
    set(WIREGUARD_INF_ARCH amd64)
elseif(ARCH STREQUAL "i386")
    set(WIREGUARD_INF_ARCH x86)
elseif(ARCH STREQUAL "arm64")
    set(WIREGUARD_INF_ARCH arm64)
else()
    message(FATAL_ERROR "Unsupported WireGuard INF architecture: ${ARCH}")
endif()

set(WIREGUARD_INF_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/wireguard-inf-source/wireguard.inf)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/wireguard.inf)
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/wireguard.inf WIREGUARD_INF_CONTENTS)
string(REPLACE "NT$ARCH$" "NT${WIREGUARD_INF_ARCH}" WIREGUARD_INF_CONTENTS "${WIREGUARD_INF_CONTENTS}")
if(WIREGUARD_INF_CONTENTS MATCHES "\\$ARCH\\$")
    message(FATAL_ERROR "WireGuard INF architecture decoration was not resolved")
endif()
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/wireguard-inf-source)
file(WRITE ${WIREGUARD_INF_SOURCE} "${WIREGUARD_INF_CONTENTS}")
set(WIREGUARD_INF_CONVERTED ${CMAKE_CURRENT_BINARY_DIR}/wireguard.inf)
utf16le_convert(${WIREGUARD_INF_SOURCE} ${WIREGUARD_INF_CONVERTED})
add_custom_target(liberntwg_inf_files DEPENDS ${WIREGUARD_INF_CONVERTED})

add_subdirectory(api)
add_subdirectory(provider)
