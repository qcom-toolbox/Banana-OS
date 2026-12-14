/*
 * Banana OS front end for Ladybird.
 *
 * The browser process: it starts the render, network and image processes and
 * drives them over IPC, and shows the page in a Banana OS window
 * (BananaWebView), or runs one of Ladybird's own --headless modes
 * (screenshot, text, layout-tree) without one.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include "BananaWebView.h"
#include "WebUIPages.h"

#include <AK/LexicalPath.h>
#include <LibCore/System.h>
#include <LibGfx/SystemTheme.h>
#include <LibMain/Main.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibWebView/Application.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Banana {

class Application final : public WebView::Application {
    WEB_VIEW_APPLICATION(Application)

public:
    explicit Application(Optional<ByteString> ladybird_binary_path)
        : WebView::Application(move(ladybird_binary_path))
    {
    }

    // A second ladybird hands its URLs to the first over a named local socket, which Banana OS does not have yet
    // (only socket pairs): each runs on its own.
    virtual bool should_coordinate_browser_process() const override { return false; }
};

// The environment the browser and its helpers (which inherit it) need on Banana OS.
static void prepare_environment()
{
    // Fonts: Banana's are built into the kernel, so the ones in share/Lagom/fonts, through the fontconfig
    // configuration next to them ($prefix/bin/ladybird -> $prefix/share/Lagom/fontconfig/fonts.conf).
    if (!getenv("FONTCONFIG_FILE")) {
        if (auto executable = Core::System::current_executable_path(); !executable.is_error()) {
            auto prefix = LexicalPath(executable.value()).parent().parent();
            auto config = prefix.append("share/Lagom/fontconfig/fonts.conf"sv).string();
            if (access(config.characters(), R_OK) == 0)
                setenv("FONTCONFIG_FILE", config.characters(), 1);
        }
    }

    // Sockets, locks and caches go in $XDG_RUNTIME_DIR, else /run/user/<uid>, which Banana OS does not have.
    if (!getenv("XDG_RUNTIME_DIR")) {
        auto runtime = ByteString::formatted("/tmp/ladybird-{}", getuid());
        mkdir(runtime.characters(), 0700);
        setenv("XDG_RUNTIME_DIR", runtime.characters(), 1);
    }
    if (!getenv("XDG_CACHE_HOME")) {
        auto cache = ByteString::formatted("{}/cache", getenv("XDG_RUNTIME_DIR"));
        mkdir(cache.characters(), 0700);
        setenv("XDG_CACHE_HOME", cache.characters(), 1);
    }
}

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    // Ladybird is built for x86-64-v2 (its JavaScript lexer uses SSE4.1 and SSSE3 unconditionally): every x86-64
    // CPU since 2009 or so, but not QEMU's default "qemu64". Say so rather than die of SIGILL in a helper.
    __builtin_cpu_init();
    if (!__builtin_cpu_supports("sse4.2") || !__builtin_cpu_supports("ssse3") || !__builtin_cpu_supports("popcnt")) {
        warnln("ladybird: this processor lacks SSE4.2, SSSE3 or POPCNT, which Ladybird needs (x86-64-v2)");
        return 1;
    }

    Banana::prepare_environment();
    auto app = TRY(Banana::Application::create(arguments, OptionalNone {}));
    // (about:history and about:version: the browser process answers them)
    Banana::install_web_ui_pages(MUST(String::join(' ', arguments.strings)));

    auto const& options = Banana::Application::browser_options();
    if (options.headless_mode.has_value())
        return app->execute();

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY(Gfx::load_system_theme(theme_path.string()));
    auto view = TRY(Banana::BananaWebView::create(move(theme), options.window_width, options.window_height));
    // (one tab: on the first run Ladybird puts its welcome page before the URLs given, as a tab of its own; the
    // last URL is the one asked for, and the welcome page only when none was)
    if (options.urls.is_empty())
        view->load_from_browser_ui(WebView::Application::settings().new_tab_page_url());
    else
        view->load_from_browser_ui(options.urls.last());
    return app->execute();
}
