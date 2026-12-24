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
#include <AK/ScopeGuard.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibGfx/SystemTheme.h>
#include <LibMain/Main.h>
#include <LibWebCommon/WebView/Utilities.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/URL.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/Application.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Banana {

// (set for a ladybird that takes no notice of one that runs already)
static constexpr char const* on_its_own = "LADYBIRD_ON_ITS_OWN";

class Application final : public WebView::Application {
    WEB_VIEW_APPLICATION(Application)

public:
    explicit Application(Optional<ByteString> ladybird_binary_path)
        : WebView::Application(move(ladybird_binary_path))
    {
    }

    // A second ladybird hands its URLs to the first over a named local socket (LibWebView's BrowserProcess: its
    // Ladybird.pid, Ladybird.socket and startup.lock in the profile's runtime folder), unless that did not work:
    // start_on_its_own() below.
    virtual bool should_coordinate_browser_process() const override { return !getenv(on_its_own); }

    // (a download goes to ~/Downloads: made if it is not there - else every download failed, "no download folder")
    virtual ErrorOr<LexicalPath> default_path_for_downloaded_file(ByteString const& file) const override
    {
        auto folder = Core::StandardPaths::downloads_directory();
        if (::mkdir(folder.characters(), 0755) != 0 && errno != EEXIST)
            dbgln("ladybird: {} not made: {}", folder, strerror(errno));
        return WebView::Application::default_path_for_downloaded_file(file);
    }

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
        // (with no page that asks for it: never among the private ones)
        auto* window = source_view ? BrowserWindow::last_active() : BrowserWindow::last_active(WebView::IsPrivate::No);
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

    virtual void open_url_in_new_window(URL::URL const& url, WebView::IsPrivate is_private) override
    {
        if (auto* tab = open_new_window(is_private))
            tab->load_from_browser_ui(url);
    }

    virtual void open_navigation_in_new_window(Web::HTML::PreparedNavigationDescriptor navigation, WebView::IsPrivate is_private) override
    {
        if (auto* tab = open_new_window(is_private))
            tab->load(move(navigation));
    }

private:
    Tab* open_new_window(WebView::IsPrivate is_private)
    {
        auto* last = BrowserWindow::last_active();
        if (!last)
            return nullptr;
        auto window = BrowserWindow::create(last->theme(), 900, 650, is_private);
        if (window.is_error())
            return nullptr;
        auto tab = window.value()->new_tab({}, true);
        return tab.is_error() ? nullptr : tab.value();
    }
};

// What the running browser does with the URLs of a second ladybird.
static void take_urls_of_later_starts(Application& app, Core::AnonymousBuffer theme)
{
    auto open = [](BrowserWindow& window, Vector<URL::URL> const& urls) {
        // (a new tab goes next to the tab shown: the first is shown, the others then the last one first)
        for (size_t i = 0; i < urls.size(); ++i) {
            if (auto tab = window.new_tab(urls[i == 0 ? 0 : urls.size() - i], i == 0); tab.is_error())
                warnln("ladybird: no tab for {}: {}", urls[i], tab.error());
        }
        window.raise();
    };
    auto open_window = [open, theme](Vector<URL::URL> const& urls, WebView::IsPrivate is_private) {
        if (auto window = BrowserWindow::create(theme, 900, 650, is_private); !window.is_error())
            open(*window.value(), urls);
    };
    app.browser_process().on_new_tab = [open, open_window](auto const& urls) {
        if (auto* window = BrowserWindow::last_active(WebView::IsPrivate::No))
            open(*window, urls);
        else
            open_window(urls, WebView::IsPrivate::No);
    };
    app.browser_process().on_new_window = move(open_window);
}

// The browser that runs already did not take the URLs (it hangs), or it could not be found out whether there is one:
// nothing of that may keep the user from a browser. An installed Banana OS keeps /tmp, so what a crash or a reboot
// left there once ended every ladybird at once, until the folder was deleted. This one starts again as a browser of
// its own then, beside the other.
static void start_on_its_own(Main::Arguments const& arguments)
{
    if (getenv(on_its_own))
        return;
    setenv(on_its_own, "1", 1);
    if (auto executable = Core::System::current_executable_path(); !executable.is_error())
        execv(executable.value().characters(), arguments.argv);
    warnln("ladybird: could not start again: {}", strerror(errno));
}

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
        // An installed Banana OS (until December 2026) wrote this folder to its disk owned by root: after a reboot it was
        // a folder that we could not open, and Ladybird ended at once with "mkdir: Permission denied". One that is
        // not ours, then, gives way to one in the home folder.
        struct stat st {};
        if (stat(runtime.characters(), &st) != 0 || st.st_uid != getuid() || access(runtime.characters(), R_OK | W_OK | X_OK) != 0) {
            auto const* home = getenv("HOME");
            auto cache = ByteString::formatted("{}/.cache", home && *home ? home : "/tmp");
            mkdir(cache.characters(), 0700);
            runtime = ByteString::formatted("{}/ladybird-run", cache);
            mkdir(runtime.characters(), 0700);
        }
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
    auto app_or_error = Banana::Application::create(arguments, OptionalNone {});
    if (app_or_error.is_error()) {
        warnln("ladybird: {}", app_or_error.error());
        Banana::start_on_its_own(arguments);
        return app_or_error.release_error();
    }
    auto app = app_or_error.release_value();
    if (app->browser_is_unresponsive()) {
        warnln("ladybird: the browser that runs already does not answer: another one starts");
        Banana::start_on_its_own(arguments);
        return WebView::BrowserProcess::unresponsive_browser_exit_status;
    }
    if (app->should_exit_after_profile_coordination()) {
        outln("Opening in the browser that runs already");
        return 0;
    }
    // (about:history and about:version: the browser process answers them)
    Banana::install_web_ui_pages(MUST(String::join(' ', arguments.strings)));

    auto const& options = Banana::Application::browser_options();
    if (options.headless_mode.has_value())
        return app->execute();

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY(Gfx::load_system_theme(theme_path.string()));
    // (a signal - Ctrl+C, a kill - ends the event loop with the windows open: they go before the application, which
    // their tabs ask as they go)
    ScopeGuard close_windows = [] { auto windows = move(Banana::BrowserWindow::all()); };
    Banana::take_urls_of_later_starts(*app, theme);
    auto is_private = options.new_window == WebView::NewWindow::Private ? WebView::IsPrivate::Yes : WebView::IsPrivate::No;
    auto* window = TRY(Banana::BrowserWindow::create(move(theme), options.window_width, options.window_height, is_private));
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
