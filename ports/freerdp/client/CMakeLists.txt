# FreeRDP's client for Banana OS (ports/freerdp): rdp
add_executable(bfreerdp bf_freerdp.c)
target_link_libraries(bfreerdp PRIVATE freerdp-client freerdp winpr)
