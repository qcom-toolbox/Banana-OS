/*
 * Banana OS front end for Ladybird.
 *
 * The browser process: it starts the render, network and image processes and
 * drives them over IPC, and shows the pages in Banana OS windows with tabs
 * (BananaWebView.cpp), or runs one of Ladybird's own --headless modes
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
#include <LibURL/InternalURLs.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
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

    // Tabs and windows: the browser's windows (BananaWebView.cpp) hold them; a page or the browser's own pages ask
    // for new ones here.
    virtual Optional<WebView::ViewImplementation&> active_web_view() const override
    {
        if (auto* window = BrowserWindow::last_active(); window && window->active_tab())
            return *window->active_tab();
        return {};
    }

    virtual Optional<WebView::ViewImplementation&> open_blank_new_tab(Web::HTML::ActivateTab activate, WebView::ViewImplementation const* source_view = nullptr) const override
    {
        auto* window = BrowserWindow::last_active();
        for (auto& candidate : BrowserWindow::all()) {
            if (source_view && candidate->index_of(*static_cast<Tab const*>(source_view)).has_value())
                window = candidate.ptr();
        }
        if (!window)
            return {};
        auto tab = window->new_tab({}, activate == Web::HTML::ActivateTab::Yes);
        if (tab.is_error())
            return {};
        return *tab.value();
    }

    virtual void open_url_in_new_window(URL::URL const& url, WebView::IsPrivate) override
    {
        if (auto* tab = open_new_window())
            tab->load_from_browser_ui(url);
    }

    virtual void open_navigation_in_new_window(Web::HTML::PreparedNavigationDescriptor navigation, WebView::IsPrivate) override
    {
        if (auto* tab = open_new_window())
            tab->load(move(navigation));
    }

private:
    Tab* open_new_window()
    {
        auto* last = BrowserWindow::last_active();
        if (!last)
            return nullptr;
        auto window = BrowserWindow::create(last->theme(), 900, 650);
        if (window.is_error())
            return nullptr;
        auto tab = window.value()->new_tab({}, true);
        return tab.is_error() ? nullptr : tab.value();
    }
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
    auto* window = TRY(Banana::BrowserWindow::create(move(theme), options.window_width, options.window_height));
    // Each URL given is a tab, the last one shown. (On the first run Ladybird puts its welcome page before them: it
    // is shown only when none was given, rather than start a render process for a tab in the background.)
    Vector<URL::URL> urls;
    for (auto const& url : options.urls) {
        if (url != URL::about_welcome() || options.urls.size() == 1)
            urls.append(url);
    }
    if (urls.is_empty())
        urls.append(WebView::Application::settings().new_tab_page_url());
    for (size_t i = 0; i < urls.size(); ++i)
        TRY(window->new_tab(urls[i], i + 1 == urls.size()));
    return app->execute();
}
