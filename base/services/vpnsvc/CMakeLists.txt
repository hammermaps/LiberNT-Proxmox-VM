add_executable(vpnsvc vpnsvc.c vpnsvc.rc)
set_module_type(vpnsvc win32cui UNICODE)
add_importlibs(vpnsvc advapi32 ole32 crypt32 wtsapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET vpnsvc DESTINATION reactos/system32 FOR all)
