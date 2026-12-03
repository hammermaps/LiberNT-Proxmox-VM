# PROJECT:     LiberNT build system
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Record the identity and checksum of a Proxmox ISO
# COPYRIGHT:   Copyright 2026 Lucas <godkiller_nt@hammermaps.de>

find_program(_git NAMES git)
if(NOT _git)
    message(FATAL_ERROR "Git is required to record the Proxmox build revision")
endif()
execute_process(COMMAND "${_git}" rev-parse HEAD
    WORKING_DIRECTORY "${SOURCE_DIR}"
    OUTPUT_VARIABLE _commit
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _revision_result)
execute_process(COMMAND "${_git}" status --porcelain
    WORKING_DIRECTORY "${SOURCE_DIR}"
    OUTPUT_VARIABLE _changes
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _status_result)
if(NOT _revision_result STREQUAL "0" OR NOT _status_result STREQUAL "0")
    message(FATAL_ERROR "Could not record the Proxmox build revision and source status")
endif()
if(_changes STREQUAL "")
    set(_source_dirty "false")
else()
    set(_source_dirty "true")
endif()

get_filename_component(_name "${ISO}" NAME)
file(SHA256 "${ISO}" _sha256)
file(SIZE "${ISO}" _size)
file(WRITE "${ISO}.sha256" "${_sha256}  ${_name}\n")
file(WRITE "${ISO}.manifest"
    "artifact=${_name}\n"
    "sha256=${_sha256}\n"
    "size_bytes=${_size}\n"
    "commit=${_commit}\n"
    "source_dirty=${_source_dirty}\n"
    "arch=amd64\n"
    "profile=${PROFILE}\n"
    "build_type=${BUILD_TYPE}\n"
    "compiler=${COMPILER}\n")
