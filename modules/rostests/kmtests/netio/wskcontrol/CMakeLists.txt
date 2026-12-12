include_directories(../../include)

add_library(wskcontrol_drv MODULE ../../kmtest_drv/kmtest_standalone.c wskcontrol.c)
set_module_type(wskcontrol_drv kernelmodedriver)
target_link_libraries(wskcontrol_drv kmtest_printf uuid ${PSEH_LIB})
add_importlibs(wskcontrol_drv netio ntoskrnl hal)
target_compile_definitions(wskcontrol_drv PRIVATE KMT_STANDALONE_DRIVER)
add_rostests_file(TARGET wskcontrol_drv)
