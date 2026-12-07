# PROJECT:     LiberNT build system
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Select the amd64 Proxmox guest targets
# COPYRIGHT:   Copyright 2026 Lucas <godkiller_nt@hammermaps.de>

include("${CMAKE_CURRENT_LIST_DIR}/generic.cmake")
list(APPEND LNTCONFIG_PROFILE_CONFIGS
    "ENABLE_RDPSERVER:BOOL=ON"
    "RDPSERVER_FROM_SOURCE:BOOL=ON")
set(LNTCONFIG_PROFILE_PACKAGES
    acpi
    pci
    usbxhci
    usbhub
    hidclass
    qemuvga
    storport
    storahci
    e1000e
    vioblk
    vioscsi
    netkvm)
