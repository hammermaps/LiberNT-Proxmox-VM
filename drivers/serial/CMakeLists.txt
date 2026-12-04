
add_subdirectory(serenum)
add_subdirectory(serial)
if(LNTCONFIG_PROFILE MATCHES "^proxmox-amd64(-debug)?$")
    add_subdirectory(vioserial)
endif()
