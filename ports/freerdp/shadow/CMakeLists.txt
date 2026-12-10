# FreeRDP shadow server: Banana OS's screen (ports/freerdp)
add_library(freerdp-shadow-subsystem-impl STATIC banana_shadow.c banana_shadow.h)
target_link_libraries(freerdp-shadow-subsystem-impl PRIVATE freerdp-shadow freerdp winpr)
