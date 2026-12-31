# Banana OS front end for Ladybird (ports/ladybird/ui), added by the BANANA_OS
# build in place of the Qt window.
add_executable(ladybird main.cpp BananaWebView.cpp PagePopup.cpp WebUIPages.cpp)
target_link_libraries(ladybird PRIVATE AK LibCore LibDatabase LibGfx LibIPC LibMain LibURL LibWeb LibWebView)
add_dependencies(ladybird ${ladybird_helper_processes})

# Theme, fonts, icons and internal pages go to share/Lagom next to bin/, where
# the browser looks for them ($prefix/share/Lagom).
include("${LADYBIRD_SOURCE_DIR}/UI/cmake/ResourceFiles.cmake")
copy_resources_to_build("${CMAKE_BINARY_DIR}/share/Lagom" ladybird)
add_dependencies(ladybird ladybird_build_resource_files)

# Fonts: Banana's own (the repository's fonts/), and fontconfig's
# configuration for them (main.cpp points FONTCONFIG_FILE at it).
set(BANANA_FONTS
    "${LADYBIRD_BANANA_UI}/../../../fonts/DejaVuSans.ttf"
    "${LADYBIRD_BANANA_UI}/../../../fonts/DejaVuSans-Bold.ttf"
    "${LADYBIRD_BANANA_UI}/../../../fonts/DejaVuSansMono.ttf"
    "${LADYBIRD_BANANA_UI}/../../../fonts/DejaVuSansMono-Bold.ttf"
)
add_custom_target(ladybird_banana_build_resource_files)
copy_resource_set(fonts RESOURCES ${BANANA_FONTS} DESTINATION "${CMAKE_BINARY_DIR}/share/Lagom" TARGET ladybird_banana)
copy_resource_set(fontconfig RESOURCES "${CMAKE_CURRENT_SOURCE_DIR}/fonts.conf" DESTINATION "${CMAKE_BINARY_DIR}/share/Lagom" TARGET ladybird_banana)
add_dependencies(ladybird ladybird_banana_build_resource_files)
