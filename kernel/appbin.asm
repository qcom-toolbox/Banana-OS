; SPDX-License-Identifier: GPL-3.0-or-later
; kernel/appbin.asm - the apps that come with Banana OS (Media Player,
; Music, Amethyst, Photos, Camera, Banana Code, App Store; Terminal and the ports - GNU bash, coreutils... - on x86_64): their packages for this kernel's CPU,
; zlib-compressed, built by the Makefile (apps/*/, ports/*/). kernel/builtin_apps.c installs them at boot.

global builtin_meta, builtin_meta_end
global app_terminal, app_terminal_end
global app_mediaplayer, app_mediaplayer_end, app_music, app_music_end, app_amethyst, app_amethyst_end, app_photos, app_photos_end, app_camera, app_camera_end, app_code, app_code_end, app_store, app_store_end, app_taskmgr, app_taskmgr_end, app_notepad, app_notepad_end, app_devmgr, app_devmgr_end, app_diskmgr, app_diskmgr_end, app_files, app_files_end, app_settings, app_settings_end, app_browser, app_browser_end, app_launcher, app_launcher_end, app_installer, app_installer_end, app_startmenu, app_startmenu_end, app_nettray, app_nettray_end, app_calpanel, app_calpanel_end, app_emojipick, app_emojipick_end

section .payload progbits alloc noexec nowrite align=16
align 16
%ifidn __OUTPUT_FORMAT__, elf64
app_mediaplayer: incbin "apps/mediaplayer/mediaplayer-x86_64.bpk.z"
app_mediaplayer_end:
align 16
app_music: incbin "apps/music/music-x86_64.bpk.z"
app_music_end:
align 16
app_amethyst: incbin "apps/amethyst/amethyst-x86_64.bpk.z"
app_amethyst_end:
align 16
app_photos: incbin "apps/photos/photos-x86_64.bpk.z"
app_photos_end:
align 16
app_camera: incbin "apps/camera/camera-x86_64.bpk.z"
app_camera_end:
align 16
app_code: incbin "apps/code/code-x86_64.bpk.z"
app_code_end:
align 16
app_store: incbin "apps/store/store-x86_64.bpk.z"
app_store_end:
align 16
app_taskmgr: incbin "apps/taskmgr/taskmgr-x86_64.bpk.z"
app_taskmgr_end:
align 16
app_notepad: incbin "apps/notepad/notepad-x86_64.bpk.z"
app_notepad_end:
align 16
app_devmgr: incbin "apps/devmgr/devmgr-x86_64.bpk.z"
app_devmgr_end:
align 16
app_diskmgr: incbin "apps/diskmgr/diskmgr-x86_64.bpk.z"
app_diskmgr_end:
app_files: incbin "apps/files/files-x86_64.bpk.z"
app_files_end:
app_settings: incbin "apps/settings/settings-x86_64.bpk.z"
app_settings_end:
app_browser: incbin "apps/browser/browser-x86_64.bpk.z"
app_browser_end:
app_launcher: incbin "apps/launcher/launcher-x86_64.bpk.z"
app_launcher_end:
app_installer: incbin "apps/installer/installer-x86_64.bpk.z"
app_installer_end:
app_startmenu: incbin "apps/startmenu/startmenu-x86_64.bpk.z"
app_startmenu_end:
app_nettray: incbin "apps/nettray/nettray-x86_64.bpk.z"
app_nettray_end:
app_calpanel: incbin "apps/calpanel/calpanel-x86_64.bpk.z"
app_calpanel_end:
app_emojipick: incbin "apps/emojipick/emojipick-x86_64.bpk.z"
app_emojipick_end:
align 16
%include "build/ports64.inc"               ; (the ports: the Makefile's PORTS64)
align 16
global app_libjsworker, app_libjsworker_end
app_libjsworker: incbin "build/libjsworker-x86_64.bpk.z"
app_libjsworker_end:
align 16
global app_webworker, app_webworker_end
app_webworker: incbin "apps/webworker/webworker-x86_64.bpk.z"
app_webworker_end:
align 16
global app_webmedia, app_webmedia_end
app_webmedia: incbin "apps/webmedia/webmedia-x86_64.bpk.z"
app_webmedia_end:
align 16
global app_webgl, app_webgl_end
app_webgl: incbin "apps/webgl/webgl-x86_64.bpk.z"
app_webgl_end:
align 16
global app_drvhost, app_drvhost_end
app_drvhost: incbin "apps/drvhost/drvhost-x86_64.bpk.z"
app_drvhost_end:
align 16
app_terminal: incbin "apps/terminal/terminal-x86_64.bpk.z"
app_terminal_end:
section .rodata                 ; (not .payload: that goes to the heap once released)
align 16
builtin_meta: incbin "build/builtin-meta-x86_64.bin"     ; (tools/mkbuiltinmeta.py)
builtin_meta_end:
section .payload
%else
app_mediaplayer: incbin "apps/mediaplayer/mediaplayer-i686.bpk.z"
app_mediaplayer_end:
align 16
app_music: incbin "apps/music/music-i686.bpk.z"
app_music_end:
align 16
app_amethyst: incbin "apps/amethyst/amethyst-i686.bpk.z"
app_amethyst_end:
align 16
app_photos: incbin "apps/photos/photos-i686.bpk.z"
app_photos_end:
align 16
app_camera: incbin "apps/camera/camera-i686.bpk.z"
app_camera_end:
align 16
app_code: incbin "apps/code/code-i686.bpk.z"
app_code_end:
align 16
app_store: incbin "apps/store/store-i686.bpk.z"
app_store_end:
align 16
app_taskmgr: incbin "apps/taskmgr/taskmgr-i686.bpk.z"
app_taskmgr_end:
align 16
app_notepad: incbin "apps/notepad/notepad-i686.bpk.z"
app_notepad_end:
align 16
app_devmgr: incbin "apps/devmgr/devmgr-i686.bpk.z"
app_devmgr_end:
align 16
app_diskmgr: incbin "apps/diskmgr/diskmgr-i686.bpk.z"
app_diskmgr_end:
app_files: incbin "apps/files/files-i686.bpk.z"
app_files_end:
app_settings: incbin "apps/settings/settings-i686.bpk.z"
app_settings_end:
app_browser: incbin "apps/browser/browser-i686.bpk.z"
app_browser_end:
app_launcher: incbin "apps/launcher/launcher-i686.bpk.z"
app_launcher_end:
app_installer: incbin "apps/installer/installer-i686.bpk.z"
app_installer_end:
app_startmenu: incbin "apps/startmenu/startmenu-i686.bpk.z"
app_startmenu_end:
app_nettray: incbin "apps/nettray/nettray-i686.bpk.z"
app_nettray_end:
app_calpanel: incbin "apps/calpanel/calpanel-i686.bpk.z"
app_calpanel_end:
app_emojipick: incbin "apps/emojipick/emojipick-i686.bpk.z"
app_emojipick_end:
global app_webworker, app_webworker_end
app_webworker:
app_webworker_end:
app_terminal:
app_terminal_end:
section .rodata                 ; (not .payload: that goes to the heap once released)
align 16
builtin_meta: incbin "build/builtin-meta-i686.bin"       ; (tools/mkbuiltinmeta.py)
builtin_meta_end:
section .payload
%endif
