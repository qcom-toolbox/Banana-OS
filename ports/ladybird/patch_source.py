#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""patch_source.py - what the Ladybird tree needs to build for Banana OS
(configured with -DBANANA_OS=ON; the Linux build is unchanged). Each patch
applies once: a tree patched already is left as it is.

    ports/ladybird/patch_source.py [LADYBIRD_SOURCE]
"""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TREE = Path(sys.argv[1]) if len(sys.argv) > 1 else \
    ROOT / 'ports/libjs/src/ladybird-480fdb1da07946a6230a089aed32876638e657b0'

# (file, the text as upstream has it, what Banana OS needs)
PATCHES = [
    # Services only: the Qt window is not built; Banana's own front end
    # (ports/ladybird/ui, LADYBIRD_BANANA_UI) is, from outside the tree
    ('Meta/CMake/check_for_dependencies.cmake',
     'if (ENABLE_GUI_TARGETS AND NOT ANDROID)\n    set(LADYBIRD_QT_COMPONENTS Core Gui Widgets)',
     'if (ENABLE_GUI_TARGETS AND NOT ANDROID AND NOT LADYBIRD_SERVICES_ONLY)\n    set(LADYBIRD_QT_COMPONENTS Core Gui Widgets)'),
    ('CMakeLists.txt',
     'if (ENABLE_GUI_TARGETS)\n    add_subdirectory(Services)\n    add_subdirectory(UI)\n',
     'if (ENABLE_GUI_TARGETS)\n    add_subdirectory(Services)\n    if (LADYBIRD_SERVICES_ONLY)\n        if (LADYBIRD_BANANA_UI)\n            add_subdirectory("${LADYBIRD_BANANA_UI}" "${CMAKE_BINARY_DIR}/UI/Banana")\n        endif()\n        return()\n    endif()\n    add_subdirectory(UI)\n'),
    # No debugger attaches on Banana OS: the browser asks at start-up
    ('Libraries/LibCore/Process.cpp',
     '#else\n    // FIXME: Implement this for more platforms.\n    return Error::from_string_literal("Platform does not support checking for debugger");',
     '#elif defined(LADYBIRD_BANANA)\n    return false;\n#else\n    // FIXME: Implement this for more platforms.\n    return Error::from_string_literal("Platform does not support checking for debugger");'),
    # libedit: only the js REPL (Utilities) reads lines with it
    ('Meta/CMake/check_for_dependencies.cmake',
     'if (NOT WIN32 AND NOT ANDROID)\n    pkg_check_modules(LIBEDIT REQUIRED IMPORTED_TARGET libedit)',
     'if (NOT WIN32 AND NOT ANDROID AND NOT BANANA_OS)\n    pkg_check_modules(LIBEDIT REQUIRED IMPORTED_TARGET libedit)'),
    ('CMakeLists.txt',
     'if (NOT (ENABLE_FUZZERS OR ENABLE_COMPILER_EXPLORER_BUILD OR ANDROID OR IOS))\n    add_subdirectory(Utilities)',
     'if (NOT (ENABLE_FUZZERS OR ENABLE_COMPILER_EXPLORER_BUILD OR ANDROID OR IOS OR BANANA_OS))\n    add_subdirectory(Utilities)'),
    # FFmpeg: linked into the program (static), not loaded at run time
    ('Meta/CMake/check_for_dependencies.cmake',
     'if (LINUX AND NOT ANDROID)\n    foreach (library IN ITEMS AVCODEC LIBSWRESAMPLE)',
     'if (LINUX AND NOT ANDROID AND NOT BANANA_OS)\n    foreach (library IN ITEMS AVCODEC LIBSWRESAMPLE)'),
    # ... and so LibMediaCodecs calls it directly instead of loading it with dlopen
    ('Libraries/LibMediaCodecs/CMakeLists.txt',
     'elseif (LINUX)\n    # A system FFmpeg may be loaded beside the bundled one',
     'elseif (LINUX AND NOT BANANA_OS)\n    # A system FFmpeg may be loaded beside the bundled one'),
    # No GPU: Skia draws on the CPU; no WebGL (ANGLE), no gamepads (SDL3)
    ('Meta/CMake/check_for_dependencies.cmake',
     'find_package(SDL3 CONFIG REQUIRED)\n',
     'if (NOT BANANA_OS)\n    find_package(SDL3 CONFIG REQUIRED)\nendif()\n'),
    ('Meta/CMake/check_for_dependencies.cmake',
     'find_package(unofficial-angle CONFIG)\nif(unofficial-angle_FOUND)',
     'if (BANANA_OS)\n    add_compile_definitions(LADYBIRD_NO_GL LADYBIRD_BANANA)\nelse()\nfind_package(unofficial-angle CONFIG)\nendif()\nif (BANANA_OS)\nelseif(unofficial-angle_FOUND)'),
    ('Libraries/CMakeLists.txt',
     '    add_subdirectory(LibGamepad)',
     '    if (NOT BANANA_OS)\n        add_subdirectory(LibGamepad)\n    endif()'),
    # Sound: the AudioServer plays the tabs' sound through the system's sound
    # queue (ports/ladybird/audio/PlaybackStreamBanana.cpp, copied in)
    ('Meta/CMake/audio.cmake',
     'if (APPLE AND NOT IOS)\n    set(LADYBIRD_AUDIO_BACKEND "AUDIO_UNIT")',
     'if (BANANA_OS)\n    set(LADYBIRD_AUDIO_BACKEND "BANANA")\n    return()\nelseif (APPLE AND NOT IOS)\n    set(LADYBIRD_AUDIO_BACKEND "AUDIO_UNIT")'),
    ('Services/AudioServer/CMakeLists.txt',
     'elseif (DEFINED LADYBIRD_AUDIO_BACKEND)\n',
     'elseif (LADYBIRD_AUDIO_BACKEND STREQUAL "BANANA")\n    target_sources(audioserverservice PRIVATE PlaybackStreamBanana.cpp)\n    target_compile_definitions(audioserverservice PRIVATE AUDIOSERVER_PLAYBACK_BACKEND=1)\nelseif (DEFINED LADYBIRD_AUDIO_BACKEND)\n'),
    # (WebGL: OpenGLContext.h enables it only on Linux, which the Services
    # entry below turns off for Banana)
    ('Services/Compositor/OpenGLContext.cpp',
     '#define GL_GLEXT_PROTOTYPES 1\n#include <GLES2/gl2.h>',
     '#ifndef LADYBIRD_NO_GL\n#define GL_GLEXT_PROTOTYPES 1\n#include <GLES2/gl2.h>'),
    ('Services/Compositor/OpenGLContext.cpp',
     '#include <EGL/eglext_angle.h>\n}\n',
     '#include <EGL/eglext_angle.h>\n}\n#endif\n'),
    # Rust: the crates are built for x86_64-unknown-linux-musl and linked
    # into the C++ programs, against mlibc (its structs are laid out as
    # musl's, which the crates' libc expects)
    ('Meta/CMake/rust_crate.cmake',
     'set(RUSTC_TARGET_FLAGS -Dwarnings ${RUSTC_TARGET_CPU_FLAGS} ${RUSTC_TARGET_FRAME_POINTER_FLAGS})\n',
     'set(RUSTC_TARGET_FLAGS -Dwarnings ${RUSTC_TARGET_CPU_FLAGS} ${RUSTC_TARGET_FRAME_POINTER_FLAGS})\n'
     'if (BANANA_OS)\n'
     '    list(APPEND RUSTC_TARGET_FLAGS -Crelocation-model=pic -Ctarget-feature=+crt-static -Clink-self-contained=no)\n'
     'endif()\n'),
    # The sandbox: Banana OS has no seccomp or Landlock, but confine(): a
    # process gives up what its policy does not name (sandbox/SandboxBanana.cpp,
    # copied in, in place of the generic enter(), which does nothing)
    ('Libraries/LibSandbox/Sandbox.cpp',
     '#if !(defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA)) && !defined(AK_OS_MACOS) && !defined(AK_OS_WINDOWS)\nErrorOr<void> enter(Policy const&)',
     '#if !(defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA)) && !defined(AK_OS_MACOS) && !defined(AK_OS_WINDOWS) && !defined(LADYBIRD_BANANA)\nErrorOr<void> enter(Policy const&)'),
    ('Libraries/LibSandbox/CMakeLists.txt',
     'ladybird_lib(LibSandbox sandbox)\n',
     'if (BANANA_OS)\n    list(APPEND SOURCES SandboxBanana.cpp)\nendif()\nladybird_lib(LibSandbox sandbox)\n'),
    ('Libraries/LibSandbox/CMakeLists.txt',
     'if (LINUX)\n    list(APPEND SOURCES\n        FileBroker.cpp',
     'if (LINUX AND NOT BANANA_OS)\n    list(APPEND SOURCES\n        FileBroker.cpp'),
    # No PipeWire: the camera server starts without a camera for now
    ('Services/CameraServer/CMakeLists.txt',
     '    if (LINUX AND NOT ANDROID)\n        pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)',
     '    if (LINUX AND NOT ANDROID AND NOT BANANA_OS)\n        pkg_check_modules(PIPEWIRE REQUIRED IMPORTED_TARGET libpipewire-0.3)'),
    # g++ 14: the two branches of ?: of one type
    ('Libraries/LibWeb/HTML/LocalNavigable.cpp',
     'transport.has_value() ? transport->handle : nullptr',
     'transport.has_value() ? RefPtr<Web::Fetch::Engine::NetworkTransportHandle> { transport->handle } : nullptr'),
    ('Services/VideoDecoderServer/CMakeLists.txt',
     'PRIVATE SandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:SandboxLinux.cpp>)'),
    ('Services/MediaServer/CMakeLists.txt',
     'PRIVATE SandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:SandboxLinux.cpp>)'),
    ('Services/WebRTCClient/CMakeLists.txt',
     'PRIVATE SandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:SandboxLinux.cpp>)'),
    ('Services/CameraServer/CMakeLists.txt',
     'PRIVATE SandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:SandboxLinux.cpp>)'),
    ('Services/AudioServer/CMakeLists.txt',
     'PRIVATE SandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:SandboxLinux.cpp>)'),
    ('Services/ImageDecoder/CMakeLists.txt',
     'PRIVATE SandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:SandboxLinux.cpp>)'),
    ('Services/Compositor/CMakeLists.txt',
     'PRIVATE SandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:SandboxLinux.cpp>)'),
    ('Services/RequestServer/CMakeLists.txt',
     'PRIVATE CertificateBundleLinux.cpp SandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:CertificateBundleLinux.cpp SandboxLinux.cpp>)'),
    ('Services/WebContent/CMakeLists.txt',
     'PRIVATE ../RendererSandboxLinux.cpp)',
     'PRIVATE $<$<NOT:$<BOOL:${BANANA_OS}>>:../RendererSandboxLinux.cpp>)'),
    # Trusted certificates: Linux reads the system's bundle (/etc/ssl/...);
    # Banana OS keeps none, so ladybird-net takes the one staged with the
    # programs (stage.sh: share/certs/cacert.pem). Without it every https
    # site failed ("the server's certificate is self-signed").
    ('Services/RequestServer/main.cpp',
     '#include <AK/ByteString.h>\n',
     '#include <AK/ByteString.h>\n#include <AK/LexicalPath.h>\n'),
    ('Services/RequestServer/main.cpp',
     '#endif\n\n    SandboxContext sandbox_context {',
     '#endif\n#if defined(LADYBIRD_BANANA)\n'
     '    if (certificates.is_empty()) {\n'
     '        if (auto executable = Core::System::current_executable_path(); !executable.is_error()) {\n'
     '            auto bundle = LexicalPath(executable.value()).parent().parent().append("share/certs/cacert.pem"sv).string();\n'
     '            if (!Core::System::access(bundle, R_OK).is_error())\n'
     '                certificates.append(bundle);\n'
     '        }\n'
     '    }\n'
     '#endif\n\n    SandboxContext sandbox_context {'),
    # LibWebView's Linux-only sources (Bluetooth, FIDO HID, the audio and
    # camera daemons) - Banana builds the generic ones
    ('Libraries/LibWebView/CMakeLists.txt',
     'elseif (LINUX)\n    list(APPEND SOURCES AudioDaemonSocket.cpp',
     'elseif (LINUX AND NOT BANANA_OS)\n    list(APPEND SOURCES AudioDaemonSocket.cpp'),
    # A second ladybird and the browser that runs already: whose number is in
    # Ladybird.pid? (EVERYWHERE below takes Linux's /proc out, but Banana's
    # has what this asks: exe and stat.) After a crash or a reboot it can be
    # any program's by now. One whose program cannot be read - another
    # user's, one that ended - is no browser of ours, where upstream says it
    # may be one, waits for its end and gives up.
    ('Libraries/LibWebView/BrowserProcess.cpp',
     '#    elif (defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA))\n    if (auto file = Core::File::open(ByteString::formatted("/proc/{}/stat", pid)',
     '#    elif defined(LADYBIRD_BANANA)\n    if (auto file = Core::File::open(ByteString::formatted("/proc/{}/stat", pid)'),
    ('Libraries/LibWebView/BrowserProcess.cpp',
     '#        if (defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA))\n    auto executable_of =',
     '#        if defined(LADYBIRD_BANANA)\n    auto executable_of ='),
    ('Libraries/LibWebView/BrowserProcess.cpp',
     '        return *our_executable == *its_executable;\n#        endif\n    return true;\n',
     '        return *our_executable == *its_executable;\n    if (our_executable.has_value())\n        return false;\n#        endif\n    return true;\n'),
    ('Libraries/LibWebView/BrowserProcess.cpp',
     '#        if (defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA))\n        // NB: A crash can leave Ladybird.pid behind.',
     '#        if defined(LADYBIRD_BANANA)\n        // NB: A crash can leave Ladybird.pid behind.'),
    # A slow or busy computer takes longer than 5 seconds to open the window a
    # second start asks for: the page then came twice, in that window and in
    # another browser.
    ('Libraries/LibWebView/BrowserProcess.cpp',
     'static constexpr auto handover_timeout = AK::Duration::from_seconds(5);',
     'static constexpr auto handover_timeout = AK::Duration::from_seconds(20);'),
    # `ladybird page.html`: a file in this process's folder, not in the
    # running browser's
    ('Libraries/LibWebView/BrowserProcess.cpp',
     'hand_over(UIProcessClient& client, Vector<ByteString> const& raw_urls, NewWindow new_window, AK::Duration timeout)\n{\n',
     'hand_over(UIProcessClient& client, Vector<ByteString> const& given_urls, NewWindow new_window, AK::Duration timeout)\n{\n'
     '    Vector<ByteString> raw_urls;\n'
     '    for (auto const& url : given_urls) {\n'
     '        auto path = FileSystem::real_path(url);\n'
     '        raw_urls.append(url.is_empty() || path.is_error() ? url : path.release_value());\n'
     '    }\n'),
    # with no GL the compositor still names the EGL and GL types
    ('Services/Compositor/OpenGLContext.cpp',
     'struct OpenGLContext::ColorBuffer {',
     '#ifdef LADYBIRD_NO_GL\n'
     'using EGLSurface = void*;\nusing EGLImage = void*;\nusing EGLDisplay = void*;\n'
     'using EGLConfig = void*;\nusing EGLContext = void*;\nusing EGLint = int;\nusing GLuint = unsigned;\n'
     '#    define EGL_NO_SURFACE nullptr\n#    define EGL_NO_IMAGE nullptr\n#    define EGL_NO_DISPLAY nullptr\n'
     '#    define EGL_NO_CONFIG_KHR nullptr\n#    define EGL_NO_CONTEXT nullptr\n'
     '#endif\n\nstruct OpenGLContext::ColorBuffer {'),
    # vcpkg's brotli tool is built for Banana, so it cannot run in the build:
    # only the build machine's own brotli (on PATH), else the licenses stay
    # uncompressed
    ('Meta/CMake/licenses.cmake',
     'find_program(BROTLI_EXECUTABLE brotli HINTS ${brotli_hints})',
     'if (BANANA_OS)\n    find_program(BROTLI_EXECUTABLE brotli NO_CMAKE_PATH NO_CMAKE_ENVIRONMENT_PATH NO_CMAKE_SYSTEM_PATH)\nelse()\n    find_program(BROTLI_EXECUTABLE brotli HINTS ${brotli_hints})\nendif()'),
    # Banana's program loader applies RELA relocations, not packed (RELR) ones
    ('Meta/CMake/compile_options.cmake',
     '    if (LAGOM_LIBC_SUPPORTS_PACKED_RELATIVE_RELOCS)\n',
     '    if (LAGOM_LIBC_SUPPORTS_PACKED_RELATIVE_RELOCS AND NOT BANANA_OS)\n'),
]


# (folder, text, what it becomes everywhere in that folder's sources)
EVERYWHERE = [
    # LibSandbox's Linux code is seccomp, Landlock and their brokers
    ('Libraries/LibSandbox', 'defined(AK_OS_LINUX)', '(defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA))'),
    # starting a process: posix_spawn, not clone(CLONE_VM | CLONE_VFORK)
    # with raw system calls
    ('Libraries/LibCore/Process.cpp', 'defined(AK_OS_LINUX)', '(defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA))'),
    # the browser side and the helper processes: their Linux code is the
    # sandbox, pidfds, /proc, D-Bus portals, PipeWire and PulseAudio; Banana
    # takes the code other systems use
    ('Libraries/LibWebView', 'defined(AK_OS_LINUX)', '(defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA))'),
    ('Services', 'defined(AK_OS_LINUX)', '(defined(AK_OS_LINUX) && !defined(LADYBIRD_BANANA))'),
]


# (Banana's file, where it goes in the tree)
FILES = [
    ('audio/PlaybackStreamBanana.cpp', 'Services/AudioServer/PlaybackStreamBanana.cpp'),
    ('sandbox/SandboxBanana.cpp', 'Libraries/LibSandbox/SandboxBanana.cpp'),
]


def main():
    if not TREE.is_dir():
        sys.exit('no Ladybird tree at %s (ports/libjs/prepare_source.py makes it)' % TREE)
    done = applied = 0
    for folder, old, new in EVERYWHERE:
        where = TREE / folder
        for path in sorted(where.rglob('*')) if where.is_dir() else [where]:
            if path.suffix not in ('.cpp', '.h'):
                continue
            text = path.read_text()
            if old not in text.replace(new, ''):
                continue
            path.write_text(text.replace(new, '\0').replace(old, new).replace('\0', new))
            applied += 1
    for name, old, new in PATCHES:
        path = TREE / name
        text = path.read_text()
        if new in text:
            done += 1
            continue
        if text.count(old) != 1:
            sys.exit('%s: the patch no longer applies (%r)' % (name, old[:60]))
        path.write_text(text.replace(old, new))
        applied += 1
    # Banana's own files in the tree (ports/ladybird/<folder>/<file>: where it goes)
    for source, target in FILES:
        source = Path(__file__).resolve().parent / source
        target = TREE / target
        if not target.exists() or target.read_bytes() != source.read_bytes():
            target.write_bytes(source.read_bytes())
            applied += 1
        else:
            done += 1
    print('ladybird patches: %d applied, %d there already' % (applied, done))


main()
