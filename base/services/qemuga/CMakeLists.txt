add_executable(qemuga qemuga.c)
set_module_type(qemuga win32cui UNICODE)
add_importlibs(qemuga ws2_32 iphlpapi advapi32 user32 msvcrt kernel32 ntdll)
add_cd_file(TARGET qemuga DESTINATION reactos/system32 FOR all)
