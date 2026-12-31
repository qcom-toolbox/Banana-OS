/*
 * Ladybird in Banana OS windows: a window has tabs, each tab is a page (a render process of its own).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "BananaWebView.h"
#include "WebUIPages.h"

#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <AK/Utf8View.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibWebCommon/Clipboard/SystemClipboard.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/Application.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/PageBackingStores.h>
#include <LibWebView/URL.h>
#include <LibWebView/Utilities.h>

namespace Banana {

using Web::UIEvents::KeyCode;
using Web::UIEvents::KeyModifier;
using Web::UIEvents::MouseButton;

// The window's events are read this often: Banana OS has no descriptor to wait on for them.
static constexpr int event_poll_interval_ms = 15;
static constexpr double wheel_pixels_per_notch = 48;
static constexpr auto double_click_interval = AK::Duration::from_milliseconds(500);
static constexpr int double_click_distance = 4;

static constexpr unsigned toolbar_color = 0xE8E8ECu;
static constexpr unsigned toolbar_line_color = 0xB8B8C0u;
static constexpr unsigned tab_strip_color = 0xD2D3DAu;
static constexpr unsigned inactive_tab_color = 0xDCDDE3u;
// (a private window: a dark strip)
static constexpr unsigned private_strip_color = 0x4A3B6Bu;
static constexpr unsigned private_tab_color = 0x5F4F85u;
static constexpr unsigned private_text_color = 0xE6E0F2u;
static constexpr char const* private_label = "Private";
static constexpr unsigned address_color = 0xFFFFFFu;
static constexpr unsigned address_focus_color = 0x3A7BD5u;
static constexpr unsigned text_color = 0x1D232Cu;
static constexpr unsigned dim_text_color = 0x808890u;
static constexpr unsigned selection_color = 0xB8D4F8u;
static constexpr unsigned hint_color = 0xFFF8D8u;

static constexpr int button_width = 30;
static constexpr int button_margin = 4;

static constexpr int max_tab_width = 210;
static constexpr int min_tab_width = 48;
static constexpr int tab_text_size = 13;

static constexpr unsigned menu_color = 0xFFFFFFu;
static constexpr int menu_width = 250;
static constexpr int menu_item_height = 26;
static constexpr int menu_text_size = 14;

enum class MenuAction {
    NewTab,
    NewWindow,
    NewPrivateWindow,
    ReopenTab,
    History,
    Bookmarks,
    Downloads,
    Find,
    ZoomIn,
    ZoomOut,
    ZoomReset,
    Source,
    Settings,
    About,
};

struct MenuItem {
    char const* label;
    char const* keys;
    MenuAction action;
    bool line_after;
};

static constexpr MenuItem menu_items[] = {
    { "New tab", "Ctrl+Shift+T", MenuAction::NewTab, false },
    { "New window", "Ctrl+N", MenuAction::NewWindow, false },
    { "New private window", "Ctrl+Shift+N", MenuAction::NewPrivateWindow, false },
    { "Reopen closed tab", "", MenuAction::ReopenTab, true },
    { "History", "Ctrl+H", MenuAction::History, false },
    { "Bookmarks", "", MenuAction::Bookmarks, false },
    { "Downloads", "Ctrl+J", MenuAction::Downloads, true },
    { "Find in page", "Ctrl+F", MenuAction::Find, false },
    { "Zoom in", "Ctrl +", MenuAction::ZoomIn, false },
    { "Zoom out", "Ctrl -", MenuAction::ZoomOut, false },
    { "Actual size", "Ctrl+0", MenuAction::ZoomReset, false },
    { "Page source", "Ctrl+U", MenuAction::Source, true },
    { "Settings", "", MenuAction::Settings, false },
    { "About Ladybird", "", MenuAction::About, false },
};
static constexpr int menu_item_count = sizeof(menu_items) / sizeof(menu_items[0]);

// ── tabs ──────────────────────────────────────────────────────────────

ErrorOr<NonnullOwnPtr<Tab>> Tab::create(BrowserWindow& window, Core::AnonymousBuffer theme, Web::DevicePixelSize size, Optional<WebView::CanonicalTraversable&> traversable)
{
    auto tab = adopt_own(*new Tab(window, move(theme), size));
    TRY(tab->initialize_tab(Web::HTML::VisibilityState::Visible, traversable));
    tab->set_presents_from_cpu_memory(true);
    return tab;
}

Tab::Tab(BrowserWindow& window, Core::AnonymousBuffer theme, Web::DevicePixelSize size)
    : HeadlessWebView(move(theme), size, window.is_private())
    , m_window(&window)
{
    on_title_change = [this](Utf16String const&) {
        m_window->tab_title_changed(*this);
    };
    on_url_change = [this](URL::URL const& url) {
        m_window->tab_url_changed(*this, url);
    };
    on_loading_state_change = [this](bool loading) {
        m_loading = loading;
        m_window->tab_changed(*this);
    };
    on_find_in_page = [this](size_t current_match_index, Optional<size_t> const& total_match_count) {
        m_window->find_result(*this, current_match_index, total_match_count);
    };
    // (a page opens another: window.open, a link with target=_blank; it is a tab of this window)
    on_new_web_view = [this](Web::HTML::ActivateTab activate, auto, WebView::CanonicalTraversable& traversable) -> String {
        auto tab = m_window->new_tab({}, activate == Web::HTML::ActivateTab::Yes, traversable);
        if (tab.is_error()) {
            warnln("ladybird: could not open a tab: {}", tab.error());
            return {};
        }
        return tab.value()->handle();
    };
    on_activate_tab = [this] {
        if (auto index = m_window->index_of(*this); index.has_value())
            m_window->activate_tab(*index);
    };
    // (window.close(): the tab closes, after this call returns)
    on_close = [this] {
        Core::deferred_invoke([this] { m_window->tab_wants_close(*this); });
    };
    take_requests();
}

Tab::~Tab() = default;

// ── what a page asks ──────────────────────────────────────────────────

static constexpr size_t most_popups = 8;
static constexpr int messages_before_the_way_out = 2;

static ByteString text_of(Utf16String const& text)
{
    return text.to_utf8().to_byte_string();
}

void Tab::take_requests()
{
    // (each answers the page once: it waits until then)
    on_request_alert = [this](Utf16String const& message) {
        open_message(MessagePopup::Kind::Alert, message, {}, [this](auto) { alert_closed(); });
    };
    on_request_confirm = [this](Utf16String const& message) {
        open_message(MessagePopup::Kind::Confirm, message, {}, [this](auto answer) { confirm_closed(answer.accepted); });
    };
    on_request_prompt = [this](Utf16String const& message, Utf16String const& prompt_text) {
        open_message(MessagePopup::Kind::Prompt, message, prompt_text, [this](auto answer) {
            prompt_closed(answer.accepted ? Utf16String::from_utf8_with_replacement_character(answer.text) : Optional<Utf16String> {});
        });
    };
    // (a program that drives the browser answers in the person's place)
    on_request_set_prompt_text = [this](Utf16String const& text) {
        if (auto* front = popup(); front && front->is_message())
            static_cast<MessagePopup&>(*front).set_prompt_text(text_of(text));
    };
    on_request_accept_dialog = [this] { end_message(true); };
    on_request_dismiss_dialog = [this] { end_message(false); };

    on_request_before_unload = [this](String const&, Function<void(bool)> on_complete) {
        auto question = make<MessagePopup>(MessagePopup::Kind::Confirm, "Leave this page?", "What you typed or changed on it may not be saved.", ByteString {}, false,
            [on_complete = move(on_complete)](auto answer) { on_complete(answer.accepted); });
        question->set_labels("Leave", "Stay");
        open_popup(move(question));
    };
    on_request_paste_confirmation = [this](Function<void(bool)> on_complete) {
        auto question = make<MessagePopup>(MessagePopup::Kind::Confirm, "The clipboard", "This page wants to read what you copied last.", ByteString {}, false,
            [on_complete = move(on_complete)](auto answer) { on_complete(answer.accepted); });
        question->set_labels("Allow", "Don't allow");
        question->set_tag(&on_request_paste_confirmation);
        open_popup(move(question));
    };
    on_cancel_paste_confirmation = [this] {
        for (size_t i = 0; i < m_popups.size(); ++i) {
            if (!m_popups[i]->is_message() || !static_cast<MessagePopup&>(*m_popups[i]).is_question_with(&on_request_paste_confirmation))
                continue;
            // (it is answered already)
            auto question = m_popups.take(i);
            m_window->tab_popup_changed(*this);
            return;
        }
    };

    on_request_select_dropdown = [this](Gfx::IntPoint position, i32 minimum_width, Vector<Web::HTML::SelectItem> items) {
        open_popup(make<SelectPopup>(position, minimum_width, items, [this](Optional<u32> choice) { select_dropdown_closed(choice); }));
    };
    on_request_file_picker = [this](Web::HTML::FileFilter const& filter, Web::HTML::AllowMultipleFiles several) {
        open_popup(make<FilePopup>(filter, several == Web::HTML::AllowMultipleFiles::Yes, [this](Vector<ByteString> paths) {
            Vector<Web::HTML::SelectedFile> files;
            for (auto const& path : paths) {
                if (auto file = WebView::create_selected_file(path); file.is_error())
                    warnln("ladybird: could not open {}: {}", path, file.error());
                else
                    files.append(file.release_value());
            }
            file_picker_closed(move(files));
        }));
    };
    on_request_color_picker = [this](Gfx::Color current) {
        open_popup(make<ColorPopup>(current, [this](Optional<Gfx::Color> color) {
            color_picker_update(color, Web::HTML::ColorPickerUpdateState::Closed);
        }));
    };
    on_show_validation_message = [this](Gfx::IntPoint position, Utf16String const& message) {
        m_hint = text_of(message);
        m_hint_position = position;
        m_window->tab_popup_changed(*this);
    };

    // (what the last page asked goes with it)
    on_top_level_navigation_commit = [this] {
        end_popups();
        m_messages = 0;
        m_no_more_messages = false;
        m_hint = {};
    };

    // A page that wants the whole screen has the whole page area; one that wants another size or place for its window
    // is told what it has: a tab is not its own window.
    on_fullscreen_window = [this] { set_is_fullscreen(Web::ViewportIsFullscreen::Yes); };
    on_exit_fullscreen_window = [this] { set_is_fullscreen(Web::ViewportIsFullscreen::No); };
    on_maximize_window = [this] { set_window_size(page_size().to_type<int>()); };
    on_resize_window = [this](Gfx::IntSize) { set_window_size(page_size().to_type<int>()); };
    on_reposition_window = [this](Gfx::IntPoint) { set_window_position({ 0, 0 }); };
    on_minimize_window = [] { };
    on_restore_window = [] { };
}

void Tab::open_popup(NonnullOwnPtr<PagePopup> popup)
{
    if (m_popups.size() >= most_popups) {
        popup->answer();
        return;
    }
    m_hint = {};
    m_popups.append(move(popup));
    m_window->tab_popup_changed(*this);
}

void Tab::end_popup()
{
    if (m_popups.is_empty())
        return;
    auto popup = m_popups.take_last();
    popup->answer();
    m_window->tab_popup_changed(*this);
}

void Tab::end_popups()
{
    while (!m_popups.is_empty())
        end_popup();
}

void Tab::end_message(bool accepted)
{
    auto* front = popup();
    if (!front || !front->is_message())
        return;
    if (accepted)
        static_cast<MessagePopup&>(*front).accept();
    end_popup();
}

void Tab::open_message(MessagePopup::Kind kind, Utf16String const& message, Utf16String const& prompt_text, Function<void(MessagePopup::Answer)> on_answer)
{
    if (m_no_more_messages) {
        on_answer({});
        return;
    }
    // (whose words these are: the page's address, never the browser's own)
    auto const& address = url();
    auto host = address.host().has_value() ? address.serialized_host().to_byte_string() : ByteString {};
    auto title = host.is_empty() ? ByteString { "This page says" } : ByteString::formatted("{} says", host);
    open_popup(make<MessagePopup>(kind, move(title), text_of(message), text_of(prompt_text), m_messages++ >= messages_before_the_way_out,
        [this, on_answer = move(on_answer)](MessagePopup::Answer answer) {
            if (answer.no_more)
                m_no_more_messages = true;
            on_answer(move(answer));
        }));
}

void Tab::drop_files(Gfx::IntPoint position, Vector<ByteString> const& paths)
{
    auto send = [&](Web::DragEvent::Type type) {
        Web::DragEvent event {};
        event.type = type;
        event.position = position.to_type<Web::DevicePixels>();
        event.screen_position = event.position;
        event.button = MouseButton::Primary;
        if (type == Web::DragEvent::Type::DragStart) {
            for (auto const& path : paths) {
                if (auto file = WebView::create_selected_file(path); !file.is_error())
                    event.files.append(file.release_value());
            }
        }
        enqueue_input_event(move(event));
    };
    // (Banana OS tells of the drop only: the page sees the files come in, over the place, and let go)
    send(Web::DragEvent::Type::DragStart);
    send(Web::DragEvent::Type::DragMove);
    send(Web::DragEvent::Type::Drop);
}

// ── a tab's frames, history and clipboard ─────────────────────────────

void Tab::did_accept_presented_backing_store(i32, Gfx::IntRect damage_rect)
{
    m_window->tab_presented(*this, damage_rect);
}

void Tab::did_visit_page(URL::URL const& url, Optional<String> const& title, WebView::HistoryVisitTransition transition)
{
    if (is_private() == WebView::IsPrivate::No)
        history_store().record_visit(url, title, UnixDateTime::now(), transition);
}

void Tab::did_change_visited_page_title(URL::URL const& url, String const& title)
{
    if (is_private() == WebView::IsPrivate::No)
        history_store().update_title(url, title);
}

// What Ladybird copied itself (its HTML too) while Banana's clipboard still holds its text; else the text another
// app copied since.
Web::Clipboard::SystemClipboardItem Tab::clipboard_item() const
{
    auto const* system = banana_paste();
    StringView text = system ? StringView { system, strlen(system) } : StringView {};
    auto own = WebView::ViewImplementation::clipboard_item();
    for (auto const& representation : own.system_clipboard_representations) {
        auto const* data = representation.data.get_pointer<ByteString>();
        if (representation.name == "text/plain"sv && data && data->view() == text)
            return own;
    }
    Web::Clipboard::SystemClipboardItem item;
    if (!text.is_empty())
        item.system_clipboard_representations.append({ "text/plain"_string, ByteString { text } });
    return item;
}

void Tab::insert_clipboard_item(Web::Clipboard::SystemClipboardItem item)
{
    for (auto const& representation : item.system_clipboard_representations) {
        auto const* data = representation.data.get_pointer<ByteString>();
        if (representation.name == "text/plain"sv && data) {
            banana_copy(data->characters());
            break;
        }
    }
    WebView::ViewImplementation::insert_clipboard_item(move(item));
}

WebView::ViewImplementation* Tab::create_view_for_new_tab_or_window(WebView::IsPrivate is_private)
{
    // (a link may ask for a private window from one that is not)
    auto* window = m_window;
    if (is_private != window->is_private()) {
        auto other = BrowserWindow::create(m_window->theme(), 900, 650, is_private);
        if (other.is_error())
            return nullptr;
        window = other.value();
    }
    auto tab = window->new_tab({}, true);
    if (tab.is_error()) {
        warnln("ladybird: could not open a tab: {}", tab.error());
        return nullptr;
    }
    return tab.value();
}

// ── windows ───────────────────────────────────────────────────────────

Vector<NonnullOwnPtr<BrowserWindow>>& BrowserWindow::all()
{
    static Vector<NonnullOwnPtr<BrowserWindow>> windows;
    return windows;
}

static BrowserWindow* s_last_active;

BrowserWindow* BrowserWindow::last_active()
{
    for (auto& window : all()) {
        if (window.ptr() == s_last_active)
            return s_last_active;
    }
    return all().is_empty() ? nullptr : all().last().ptr();
}

BrowserWindow* BrowserWindow::last_active(WebView::IsPrivate is_private)
{
    if (auto* window = last_active(); window && window->m_is_private == is_private)
        return window;
    for (size_t i = all().size(); i-- > 0;) {
        if (all()[i]->m_is_private == is_private)
            return all()[i].ptr();
    }
    return nullptr;
}

ErrorOr<BrowserWindow*> BrowserWindow::create(Core::AnonymousBuffer theme, int width, int height, WebView::IsPrivate is_private)
{
    auto window = adopt_own(*new BrowserWindow(move(theme), is_private));
    if (bwin_open(&window->m_window, "Ladybird", width, height) != 0)
        return Error::from_string_literal("Could not open a window: is the desktop running (startx)?");
    bwin_resizable(&window->m_window, 360, 220);
    bwin_wheel(&window->m_window);

    auto* pointer = window.ptr();
    window->m_event_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(event_poll_interval_ms), [pointer] {
        pointer->pump_window_events();
    });
    window->m_event_timer->start();

    bwin_clear(&window->m_window, 0xFFFFFFu);
    window->draw_chrome();
    bwin_update(&window->m_window);
    all().append(move(window));
    s_last_active = pointer;
    return pointer;
}

BrowserWindow::BrowserWindow(Core::AnonymousBuffer theme, WebView::IsPrivate is_private)
    : m_theme(move(theme))
    , m_is_private(is_private)
{
}

void BrowserWindow::open_window_for_typing(WebView::IsPrivate is_private)
{
    if (auto window = BrowserWindow::create(m_theme, m_window.w, m_window.h, is_private); !window.is_error())
        window.value()->open_tab_for_typing();
}

BrowserWindow::~BrowserWindow()
{
    m_event_timer = nullptr;
    m_tabs.clear();
    if (m_window.id >= 0)
        bwin_close(&m_window);
}

Web::DevicePixelSize BrowserWindow::page_size() const
{
    return { max(1, m_window.w), max(1, m_window.h - chrome_height) };
}

void BrowserWindow::open_tab_for_typing()
{
    auto tab = new_tab(WebView::Application::settings().new_tab_page_url(), true);
    if (tab.is_error())
        return;
    focus_address(true);
}

ErrorOr<Tab*> BrowserWindow::new_tab(Optional<URL::URL> url, bool activate, Optional<WebView::CanonicalTraversable&> traversable)
{
    auto tab = TRY(Tab::create(*this, m_theme, page_size(), traversable));
    auto* pointer = tab.ptr();
    // (next to the tab shown, as other browsers put the tabs a page opens)
    size_t index = m_tabs.is_empty() ? 0 : min(m_active + 1, m_tabs.size());
    m_tabs.insert(index, move(tab));
    if (!m_tabs.is_empty() && index <= m_active && m_tabs.size() > 1)
        ++m_active;
    if (url.has_value()) {
        pointer->m_address = url->serialize().to_byte_string();
        pointer->load_from_browser_ui(*url);
    }
    if (activate || m_tabs.size() == 1)
        activate_tab(index);
    else {
        pointer->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
        draw_tab_strip();
        bwin_update(&m_window);
    }
    return pointer;
}

Optional<size_t> BrowserWindow::index_of(Tab const& tab) const
{
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i].ptr() == &tab)
            return i;
    }
    return {};
}

void BrowserWindow::activate_tab(size_t index)
{
    if (index >= m_tabs.size())
        return;
    if (m_find_active)
        end_find();
    close_menu();
    if (auto* old = active_tab(); old && m_active != index) {
        old->set_has_system_focus(false);
        old->set_system_visibility_state(Web::HTML::VisibilityState::Hidden);
    }
    m_active = index;
    s_last_active = this;
    auto& tab = *m_tabs[index];
    tab.set_system_visibility_state(Web::HTML::VisibilityState::Visible);
    // (the page's keyboard focus: without it a text field takes no typing)
    tab.set_has_system_focus(m_window_focused);
    if (tab.page_size() != page_size())
        tab.reset_viewport_size(page_size());
    m_address_focused = tab.m_address.is_empty();
    m_caret = m_anchor = m_address_first = 0;
    m_address_dragging = m_address_drag_pending = false;
    clear_page();
    draw_chrome();
    draw_page({});
    draw_over_page();
    update_title();
    bwin_update(&m_window);
}

void BrowserWindow::raise()
{
    if (m_window.id < 0)
        return;
    // (what the Task Manager's "Switch to" does; the desktop's number of an app's window: 3 << 8 and the window's)
    auto command = ByteString::formatted("taskctl activate {}", 3 << 8 | m_window.id);
    if (__banana->kcmd)
        __banana->kcmd(command.characters());
}

void BrowserWindow::close_tab(size_t index)
{
    if (index >= m_tabs.size())
        return;
    if (m_tabs.size() == 1) {
        close_window();
        return;
    }
    if (m_find_active)
        end_find();
    auto url = m_tabs[index]->url();
    if (url != URL::about_blank())
        m_closed_tabs.append(url);
    // (the tab goes after this event: a page's own callbacks may be running)
    auto tab = m_tabs.take(index);
    Core::deferred_invoke([tab = move(tab)] { (void)tab; });
    if (m_active > index || m_active >= m_tabs.size())
        m_active = m_active > 0 ? m_active - 1 : 0;
    activate_tab(m_active);
}

void BrowserWindow::close_window()
{
    if (m_closing)
        return;
    m_closing = true;
    m_event_timer = nullptr;
    bwin_close(&m_window);
    m_window.id = -1;
    // (this window goes after this event; the browser ends with its last window)
    auto* pointer = this;
    Core::deferred_invoke([pointer] {
        bool was_private = pointer->m_is_private == WebView::IsPrivate::Yes;
        all().remove_first_matching([pointer](auto& window) { return window.ptr() == pointer; });
        if (was_private && !last_active(WebView::IsPrivate::Yes))
            WebView::Application::the().reset_private_browsing_session();
        if (all().is_empty())
            Core::EventLoop::current().quit(0);
    });
}

void BrowserWindow::open_url(StringView text)
{
    auto* tab = active_tab();
    if (!tab)
        return;
    auto url = WebView::sanitize_url(text, WebView::Application::settings().search_engine_settings().engine);
    if (!url.has_value())
        return;
    tab->m_address = url->serialize().to_byte_string();
    tab->load_from_browser_ui(*url);
    draw_toolbar();
    bwin_update(&m_window);
}

void BrowserWindow::tab_presented(Tab& tab, Gfx::IntRect damage)
{
    if (&tab != active_tab() || m_closing)
        return;
    draw_page(damage);
    draw_over_page();
    bwin_update(&m_window);
}

Gfx::IntRect BrowserWindow::page_rect() const
{
    return { 0, chrome_height, m_window.w, max(0, m_window.h - chrome_height) };
}

void BrowserWindow::draw_over_page()
{
    auto* tab = active_tab();
    if (tab && m_window.id >= 0) {
        if (auto* popup = tab->popup()) {
            popup->draw(m_window, page_rect());
        } else if (!tab->m_hint.is_empty()) {
            auto page = page_rect();
            int width = min(banana_font_width(BANANA_FONT_SANS, tab_text_size, tab->m_hint.characters()) + 16, page.width());
            int x = clamp(tab->m_hint_position.x(), 0, page.width() - width);
            int y = page.y() + clamp(tab->m_hint_position.y() + 4, 0, max(0, page.height() - 24));
            bwin_fill_rect(&m_window, x, y, width, 24, hint_color);
            bwin_rect(&m_window, x, y, width, 24, toolbar_line_color);
            bwin_font(&m_window, x + 8, y + 5, BANANA_FONT_SANS, tab_text_size, tab->m_hint.characters(), text_color);
        }
    }
    draw_menu();
}

void BrowserWindow::tab_popup_changed(Tab& tab)
{
    if (&tab != active_tab() || m_closing || m_window.id < 0)
        return;
    draw_page({});
    draw_over_page();
    bwin_update(&m_window);
}

void BrowserWindow::clear_hint(Tab& tab)
{
    if (tab.m_hint.is_empty())
        return;
    tab.m_hint = {};
    tab_popup_changed(tab);
}

// (after a key or a click in what the page asks: it is over, or drawn again)
void BrowserWindow::popup_handled(Tab& tab, PagePopup::Is state)
{
    if (state == PagePopup::Is::Over)
        tab.end_popup();
    else
        tab_popup_changed(tab);
}

void BrowserWindow::tab_changed(Tab& tab)
{
    if (m_closing)
        return;
    draw_tab_strip();
    if (&tab == active_tab())
        draw_toolbar();
    draw_menu();
    bwin_update(&m_window);
}

void BrowserWindow::tab_url_changed(Tab& tab, URL::URL const& url)
{
    if (!(&tab == active_tab() && m_address_focused))
        tab.m_address = url.serialize().to_byte_string();
    tab_changed(tab);
}

void BrowserWindow::tab_title_changed(Tab& tab)
{
    if (m_closing)
        return;
    if (&tab == active_tab())
        update_title();
    draw_tab_strip();
    draw_menu();
    bwin_update(&m_window);
}

void BrowserWindow::tab_wants_close(Tab& tab)
{
    if (auto index = index_of(tab); index.has_value())
        close_tab(*index);
}

void BrowserWindow::find_result(Tab& tab, size_t current_match_index, Optional<size_t> const& total_match_count)
{
    if (!m_find_active || &tab != active_tab())
        return;
    if (!total_match_count.has_value())
        m_find_status = {};
    else if (*total_match_count == 0)
        m_find_status = ByteString { "No matches" };
    else
        m_find_status = ByteString::formatted("{} of {}", current_match_index + 1, *total_match_count);
    draw_toolbar();
    bwin_update(&m_window);
}

static ByteString tab_label(Tab& tab)
{
    auto title = tab.title().to_utf8();
    if (!title.is_empty())
        return title.to_byte_string();
    if (!tab.m_address.is_empty())
        return tab.m_address;
    return "New tab";
}

void BrowserWindow::update_title()
{
    auto* tab = active_tab();
    auto text = tab ? tab->title().to_utf8() : String {};
    auto window_title = text.is_empty() ? ByteString { "Ladybird" } : ByteString::formatted("{} - Ladybird", text);
    if (m_is_private == WebView::IsPrivate::Yes)
        window_title = ByteString::formatted("{} (private)", window_title);
    bwin_title(&m_window, window_title.characters());
}

// ── drawing ───────────────────────────────────────────────────────────

static int private_label_width()
{
    static int width = banana_font_width(BANANA_FONT_SANS, tab_text_size, private_label) + 16;
    return width;
}

int BrowserWindow::tab_width() const
{
    int room = m_window.w - button_margin * 2 - button_width - 6;
    if (m_is_private == WebView::IsPrivate::Yes)
        room -= private_label_width();
    int count = max(1, static_cast<int>(m_tabs.size()));
    return clamp(room / count, min_tab_width, max_tab_width);
}

Gfx::IntRect BrowserWindow::tab_rect(size_t index) const
{
    int width = tab_width();
    return { button_margin + static_cast<int>(index) * width, 4, width - 2, tab_strip_height - 4 };
}

Gfx::IntRect BrowserWindow::tab_close_rect(size_t index) const
{
    auto rect = tab_rect(index);
    return { rect.right() - 20, rect.y() + (rect.height() - 16) / 2, 16, 16 };
}

Gfx::IntRect BrowserWindow::new_tab_button_rect() const
{
    int x = button_margin + static_cast<int>(m_tabs.size()) * tab_width() + 2;
    int right = m_window.w - (m_is_private == WebView::IsPrivate::Yes ? private_label_width() : 0);
    x = min(x, max(0, right - button_width - button_margin));
    return { x, 4, button_width - 4, tab_strip_height - 7 };
}

Gfx::IntRect BrowserWindow::address_rect() const
{
    int x = 3 * (button_width + button_margin) + button_margin;
    // (room for the menu button, and for the zoom when it is not 100%)
    auto* tab = const_cast<BrowserWindow*>(this)->active_tab();
    int right = menu_button_rect().x() - button_margin - (tab && tab->zoom_level() != 1.0 ? 52 : 0);
    return { x, tab_strip_height + 5, max(10, right - x), toolbar_height - 10 };
}

Gfx::IntRect BrowserWindow::menu_button_rect() const
{
    return { max(0, m_window.w - button_margin - button_width), tab_strip_height + 5, button_width, toolbar_height - 10 };
}

Gfx::IntRect BrowserWindow::menu_rect() const
{
    int lines = 0;
    for (auto const& item : menu_items)
        lines += item.line_after ? 1 : 0;
    int width = min(menu_width, m_window.w);
    int height = menu_item_count * menu_item_height + lines * 9 + 8;
    return { m_window.w - width - 2, chrome_height, width, min(height, max(0, m_window.h - chrome_height)) };
}

int BrowserWindow::menu_item_at(int x, int y) const
{
    auto rect = menu_rect();
    if (!rect.contains(Gfx::IntPoint { x, y }))
        return -1;
    int top = rect.y() + 4;
    for (int i = 0; i < menu_item_count; ++i) {
        if (y >= top && y < top + menu_item_height)
            return i;
        top += menu_item_height + (menu_items[i].line_after ? 9 : 0);
    }
    return -1;
}

void BrowserWindow::draw_menu()
{
    if (!m_menu_open || m_window.id < 0)
        return;
    auto rect = menu_rect();
    bwin_fill_rect(&m_window, rect.x(), rect.y(), rect.width(), rect.height(), menu_color);
    bwin_rect(&m_window, rect.x(), rect.y(), rect.width(), rect.height(), toolbar_line_color);
    int top = rect.y() + 4;
    for (int i = 0; i < menu_item_count; ++i) {
        auto const& item = menu_items[i];
        if (top + menu_item_height > rect.bottom())
            break;
        bool disabled = item.action == MenuAction::ReopenTab && m_closed_tabs.is_empty();
        if (i == m_menu_hover && !disabled)
            bwin_fill_rect(&m_window, rect.x() + 2, top, rect.width() - 4, menu_item_height, selection_color);
        int text_y = top + (menu_item_height - menu_text_size) / 2 - 1;
        bwin_font(&m_window, rect.x() + 14, text_y, BANANA_FONT_SANS, menu_text_size, item.label, disabled ? dim_text_color : text_color);
        if (item.keys[0]) {
            int keys_width = banana_font_width(BANANA_FONT_SANS, menu_text_size, item.keys);
            bwin_font(&m_window, rect.right() - 14 - keys_width, text_y, BANANA_FONT_SANS, menu_text_size, item.keys, dim_text_color);
        }
        top += menu_item_height;
        if (item.line_after) {
            bwin_fill_rect(&m_window, rect.x() + 8, top + 4, rect.width() - 16, 1, toolbar_line_color);
            top += 9;
        }
    }
}

void BrowserWindow::open_menu()
{
    m_menu_open = true;
    m_menu_hover = -1;
    draw_toolbar();
    draw_menu();
    bwin_update(&m_window);
}

void BrowserWindow::close_menu()
{
    if (!m_menu_open)
        return;
    m_menu_open = false;
    m_menu_hover = -1;
    auto rect = menu_rect();
    bwin_fill_rect(&m_window, rect.x(), rect.y(), rect.width(), rect.height(), 0xFFFFFFu);
    draw_toolbar();
    draw_page({});
    draw_over_page();
    bwin_update(&m_window);
}

void BrowserWindow::zoom_changed()
{
    // (the address bar makes room for the zoom, or takes it back)
    draw_toolbar();
    bwin_update(&m_window);
}

void BrowserWindow::run_menu_item(int index)
{
    close_menu();
    auto* tab = active_tab();
    if (index < 0 || index >= menu_item_count || !tab)
        return;
    switch (menu_items[index].action) {
    case MenuAction::NewTab:
        open_tab_for_typing();
        return;
    case MenuAction::NewWindow:
        open_window_for_typing(WebView::IsPrivate::No);
        return;
    case MenuAction::NewPrivateWindow:
        open_window_for_typing(WebView::IsPrivate::Yes);
        return;
    case MenuAction::ReopenTab:
        if (!m_closed_tabs.is_empty())
            (void)new_tab(m_closed_tabs.take_last(), true);
        return;
    case MenuAction::History:
        open_url("about:history"sv);
        return;
    case MenuAction::Bookmarks:
        open_url("about:bookmarks"sv);
        return;
    case MenuAction::Downloads:
        open_url("about:downloads"sv);
        return;
    case MenuAction::Find:
        start_find();
        return;
    case MenuAction::ZoomIn:
        tab->zoom_in();
        zoom_changed();
        return;
    case MenuAction::ZoomOut:
        tab->zoom_out();
        zoom_changed();
        return;
    case MenuAction::ZoomReset:
        tab->reset_zoom();
        zoom_changed();
        return;
    case MenuAction::Source:
        tab->get_source();
        return;
    case MenuAction::Settings:
        open_url("about:settings"sv);
        return;
    case MenuAction::About:
        open_url("about:version"sv);
        return;
    }
}

void BrowserWindow::handle_menu_key(int key)
{
    switch (key) {
    case 27:
        close_menu();
        return;
    case BANANA_KEY_UP:
        m_menu_hover = m_menu_hover <= 0 ? menu_item_count - 1 : m_menu_hover - 1;
        break;
    case BANANA_KEY_DOWN:
        m_menu_hover = m_menu_hover < 0 || m_menu_hover >= menu_item_count - 1 ? 0 : m_menu_hover + 1;
        break;
    case '\n':
    case '\r':
        run_menu_item(m_menu_hover);
        return;
    default:
        return;
    }
    draw_menu();
    bwin_update(&m_window);
}

void BrowserWindow::start_find()
{
    close_menu();
    m_address_focused = false;
    m_find_active = true;
    m_find_status = {};
    draw_toolbar();
    bwin_update(&m_window);
    if (!m_find_text.is_empty() && active_tab())
        active_tab()->find_in_page(Utf16String::from_utf8_with_replacement_character(m_find_text));
}

void BrowserWindow::end_find()
{
    m_find_active = false;
    m_find_status = {};
    if (auto* tab = active_tab())
        tab->find_in_page_end();
    draw_toolbar();
    bwin_update(&m_window);
}

// A character key: its code point (ASCII as the key itself, the rest from the UTF-8 the keyboard sends as one byte a
// key event, put together in BANANA_EV_KEY), or 0 for the other keys (Enter, the arrows, Ctrl + a letter...).
static u32 text_code_point(int key)
{
    if (key & BrowserWindow::text_key_flag)
        return static_cast<u32>(key & ~BrowserWindow::text_key_flag);
    if (key >= ' ' && key < 0x7F)
        return static_cast<u32>(key);
    return 0;
}

void BrowserWindow::handle_find_key(int key)
{
    auto* tab = active_tab();
    if (!tab)
        return;
    bool shift = (modifiers() & KeyModifier::Mod_Shift) != 0;
    switch (key) {
    case '\n':
    case '\r':
        if (shift)
            tab->find_in_page_previous_match();
        else
            tab->find_in_page_next_match();
        return;
    case 27:
        end_find();
        return;
    case 8: {
        auto length = m_find_text.length();
        while (length > 0) {
            --length;
            if ((static_cast<u8>(m_find_text[length]) & 0xC0) != 0x80)
                break;
        }
        m_find_text = m_find_text.substring(0, length);
        break;
    }
    default:
        auto code_point = text_code_point(key);
        if (code_point == 0 || (modifiers() & KeyModifier::Mod_Ctrl) != 0)
            return;
        StringBuilder builder;
        builder.append(m_find_text);
        builder.append_code_point(code_point);
        m_find_text = builder.to_byte_string();
        break;
    }
    m_find_status = {};
    if (m_find_text.is_empty())
        tab->find_in_page_end();
    else
        tab->find_in_page(Utf16String::from_utf8_with_replacement_character(m_find_text));
    draw_toolbar();
    bwin_update(&m_window);
}

// ── the address bar's text ─────────────────────────────────────────────

static constexpr int address_text_size = 14;

// (a UTF-8 character's bytes: the start of the one before, or after, a character start)
static size_t previous_character(ByteString const& text, size_t at)
{
    while (at > 0) {
        --at;
        if ((static_cast<u8>(text[at]) & 0xC0) != 0x80)
            break;
    }
    return at;
}

static size_t next_character(ByteString const& text, size_t at)
{
    if (at >= text.length())
        return text.length();
    ++at;
    while (at < text.length() && (static_cast<u8>(text[at]) & 0xC0) == 0x80)
        ++at;
    return at;
}

// (a word: letters, digits, and the characters beyond ASCII; an address's / . : ? & = # - between)
static bool is_word_byte(char c)
{
    auto b = static_cast<u8>(c);
    return (b >= '0' && b <= '9') || (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || b == '_' || b >= 0x80;
}

static size_t previous_word(ByteString const& text, size_t at)
{
    while (at > 0 && !is_word_byte(text[at - 1]))
        --at;
    while (at > 0 && is_word_byte(text[at - 1]))
        --at;
    return at;
}

static size_t next_word(ByteString const& text, size_t at)
{
    while (at < text.length() && !is_word_byte(text[at]))
        ++at;
    while (at < text.length() && is_word_byte(text[at]))
        ++at;
    return at;
}

static int text_width(ByteString const& text, size_t from, size_t to)
{
    if (to <= from)
        return 0;
    auto part = text.substring(from, to - from);
    return banana_font_width(BANANA_FONT_SANS, address_text_size, part.characters());
}

// (the end of the part from `first` that fits in `room` pixels)
static size_t fitting_end(ByteString const& text, size_t first, int room)
{
    size_t end = first;
    while (end < text.length()) {
        auto next = next_character(text, end);
        if (text_width(text, first, next) > room)
            break;
        end = next;
    }
    return end;
}

static int draw_part(bwin_t& window, ByteString const& text, size_t from, size_t to, int x, int y, unsigned color)
{
    if (to <= from)
        return x;
    auto part = text.substring(from, to - from);
    return bwin_font(&window, x, y, BANANA_FONT_SANS, address_text_size, part.characters(), color);
}

void BrowserWindow::draw_chrome()
{
    draw_tab_strip();
    draw_toolbar();
}

void BrowserWindow::draw_tab_strip()
{
    if (m_window.id < 0)
        return;
    bool dark = m_is_private == WebView::IsPrivate::Yes;
    bwin_fill_rect(&m_window, 0, 0, m_window.w, tab_strip_height, dark ? private_strip_color : tab_strip_color);
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        auto rect = tab_rect(i);
        if (rect.x() >= m_window.w)
            break;
        bool active = i == m_active;
        // (the tab shown joins the toolbar below it)
        bwin_fill_rect(&m_window, rect.x(), rect.y(), rect.width(), rect.height() + (active ? 1 : 0), active ? toolbar_color : dark ? private_tab_color : inactive_tab_color);
        if (!active)
            bwin_fill_rect(&m_window, rect.right(), rect.y() + 5, 1, rect.height() - 10, toolbar_line_color);
        auto& tab = *m_tabs[i];
        auto close = tab_close_rect(i);
        int text_x = rect.x() + 8;
        int room = close.x() - 4 - text_x;
        if (tab.m_loading) {
            // (a page loading: a dot before its title)
            bwin_fill_rect(&m_window, text_x, rect.y() + rect.height() / 2 - 3, 6, 6, address_focus_color);
            text_x += 10;
            room -= 10;
        }
        ByteString label = tab_label(tab);
        if (room > 8 && banana_font_width(BANANA_FONT_SANS, tab_text_size, label.characters()) > room) {
            while (!label.is_empty() && banana_font_width(BANANA_FONT_SANS, tab_text_size, ByteString::formatted("{}...", label).characters()) > room) {
                // (whole UTF-8 characters)
                auto length = label.length() - 1;
                while (length > 0 && (static_cast<u8>(label[length]) & 0xC0) == 0x80)
                    --length;
                label = label.substring(0, length);
            }
            label = ByteString::formatted("{}...", label);
        }
        if (room > 8)
            bwin_font(&m_window, text_x, rect.y() + (rect.height() - tab_text_size) / 2 - 1, BANANA_FONT_SANS, tab_text_size, label.characters(), active ? text_color : dark ? private_text_color : dim_text_color);
        if (rect.width() >= 40)
            bwin_font(&m_window, close.x() + 4, close.y() + 1, BANANA_FONT_SANS, tab_text_size, "x", dark && !active ? private_text_color : dim_text_color);
    }
    auto plus = new_tab_button_rect();
    bwin_font(&m_window, plus.x() + 8, plus.y() + 2, BANANA_FONT_SANS, 16, "+", dark ? private_text_color : text_color);
    if (dark)
        bwin_font(&m_window, m_window.w - private_label_width() + 8, (tab_strip_height - tab_text_size) / 2 - 1, BANANA_FONT_SANS, tab_text_size, private_label, private_text_color);
}

void BrowserWindow::draw_toolbar()
{
    if (m_window.id < 0)
        return;
    int top = tab_strip_height;
    bwin_fill_rect(&m_window, 0, top, m_window.w, toolbar_height - 1, toolbar_color);
    bwin_fill_rect(&m_window, 0, top + toolbar_height - 1, m_window.w, 1, toolbar_line_color);

    auto* tab = active_tab();
    bool loading = tab && tab->m_loading;
    char const* labels[] = { "<", ">", loading ? "x" : "R" };
    for (int i = 0; i < 3; ++i)
        bwin_button(&m_window, button_margin + i * (button_width + button_margin), top + 5, button_width, toolbar_height - 10, labels[i], 0);

    auto menu = menu_button_rect();
    bwin_button(&m_window, menu.x(), menu.y(), menu.width(), menu.height(), "=", m_menu_open ? 1 : 0);
    if (tab && tab->zoom_level() != 1.0) {
        auto zoom = ByteString::formatted("{}%", static_cast<int>(tab->zoom_level() * 100 + 0.5));
        int zoom_width = banana_font_width(BANANA_FONT_SANS, 13, zoom.characters());
        bwin_font(&m_window, menu.x() - button_margin - 4 - zoom_width, menu.y() + (menu.height() - 13) / 2 - 1, BANANA_FONT_SANS, 13, zoom.characters(), dim_text_color);
    }

    auto rect = address_rect();
    bwin_fill_rect(&m_window, rect.x(), rect.y(), rect.width(), rect.height(), address_color);
    bwin_rect(&m_window, rect.x(), rect.y(), rect.width(), rect.height(), m_address_focused || m_find_active ? address_focus_color : toolbar_line_color);

    if (m_find_active) {
        int const size = 14;
        int y = rect.y() + (rect.height() - size) / 2 - 1;
        int x = bwin_font(&m_window, rect.x() + 6, y, BANANA_FONT_SANS, size, "Find:", dim_text_color);
        int status_width = m_find_status.is_empty() ? 0 : banana_font_width(BANANA_FONT_SANS, size, m_find_status.characters());
        ByteString shown = m_find_text;
        int room = rect.right() - x - 18 - status_width;
        while (!shown.is_empty() && banana_font_width(BANANA_FONT_SANS, size, shown.characters()) > room)
            shown = shown.substring(1);
        int end = bwin_font(&m_window, x + 6, y, BANANA_FONT_SANS, size, shown.characters(), text_color);
        bwin_fill_rect(&m_window, end + 1, rect.y() + 4, 1, rect.height() - 8, text_color);
        if (status_width)
            bwin_font(&m_window, rect.right() - 6 - status_width, y, BANANA_FONT_SANS, size, m_find_status.characters(), dim_text_color);
        return;
    }

    int const text_y = rect.y() + (rect.height() - address_text_size) / 2 - 1;
    int const text_x = rect.x() + 6;
    int const room = rect.width() - 12;
    ByteString const& text = tab ? tab->m_address : ByteString::empty();

    if (!m_address_focused) {
        if (text.is_empty()) {
            bwin_font(&m_window, text_x, text_y, BANANA_FONT_SANS, address_text_size, "Search or type an address", dim_text_color);
            return;
        }
        // The start of the address, its host in the text's colour and the rest dimmed (where the page is from, as
        // other browsers show it).
        size_t end = fitting_end(text, 0, room);
        size_t host_from = 0, host_to = end;
        if (auto scheme = text.find("://"sv); scheme.has_value() && *scheme < end) {
            host_from = *scheme + 3;
            host_to = host_from;
            while (host_to < end && text[host_to] != '/' && text[host_to] != '?' && text[host_to] != '#')
                ++host_to;
        }
        int x = text_x;
        x = draw_part(m_window, text, 0, host_from, x, text_y, dim_text_color);
        x = draw_part(m_window, text, host_from, host_to, x, text_y, text_color);
        draw_part(m_window, text, host_to, end, x, text_y, dim_text_color);
        return;
    }

    address_scroll_to_caret();
    size_t first = m_address_first;
    size_t end = fitting_end(text, first, room);
    size_t from = min(m_caret, m_anchor), to = max(m_caret, m_anchor);
    if (from < to && from < end && to > first) {
        int left = text_x + text_width(text, first, max(from, first));
        int right = text_x + text_width(text, first, min(to, end));
        bwin_fill_rect(&m_window, left, rect.y() + 3, max(1, right - left + 1), rect.height() - 6, selection_color);
    }
    draw_part(m_window, text, first, end, text_x, text_y, text_color);
    if (from == to && m_caret >= first && m_caret <= end)
        bwin_fill_rect(&m_window, text_x + text_width(text, first, m_caret), rect.y() + 4, 1, rect.height() - 8, text_color);
}

void BrowserWindow::clear_page()
{
    if (m_window.id < 0)
        return;
    bwin_fill_rect(&m_window, 0, chrome_height, m_window.w, max(0, m_window.h - chrome_height), 0xFFFFFFu);
}

void BrowserWindow::draw_page(Optional<Gfx::IntRect> damage)
{
    auto* tab = active_tab();
    if (m_window.id < 0 || !m_window.px || !tab)
        return;
    auto frame = tab->backing_stores().displayed_frame();
    if (!frame.has_value() || !frame->shared_image_buffer)
        return;
    auto bitmap = frame->shared_image_buffer->bitmap_if_present();
    if (!bitmap)
        return;

    auto page_rect = Gfx::IntRect { 0, 0, min(bitmap->width(), m_window.w), min(bitmap->height(), m_window.h - chrome_height) };
    auto rect = damage.has_value() ? damage->intersected(page_rect) : page_rect;
    if (rect.is_empty())
        return;

    // Frames are BGRA or BGRx (0xAARRGGBB as a 32-bit number here, which is the window's 0x00RRGGBB with alpha),
    // or RGBA / RGBx, whose red and blue change places.
    auto red_is_low_byte = bitmap->format() == Gfx::BitmapFormat::RGBA8888 || bitmap->format() == Gfx::BitmapFormat::RGBx8888;
    for (int y = rect.top(); y < rect.bottom(); ++y) {
        auto const* source = bitmap->scanline(y) + rect.left();
        auto* destination = m_window.px + (y + chrome_height) * m_window.w + rect.left();
        int count = rect.width();
        if (red_is_low_byte) {
            for (int x = 0; x < count; ++x) {
                u32 pixel = source[x];
                destination[x] = ((pixel & 0xFF) << 16) | (pixel & 0xFF00) | ((pixel >> 16) & 0xFF);
            }
        } else {
            for (int x = 0; x < count; ++x)
                destination[x] = source[x] & 0xFFFFFFu;
        }
    }
}

// ── input ─────────────────────────────────────────────────────────────

KeyModifier BrowserWindow::modifiers() const
{
    int held = banana_key_mods();
    // (a character typed with AltGr - @ on a French or German keyboard - is text: the Ctrl and Alt that AltGr
    // holds are not the user's)
    if (m_key_is_altgr_text)
        held &= ~(BANANA_MOD_CTRL | BANANA_MOD_ALT);
    auto modifiers = KeyModifier::Mod_None;
    if (held & BANANA_MOD_SHIFT)
        modifiers |= KeyModifier::Mod_Shift;
    if (held & BANANA_MOD_CTRL)
        modifiers |= KeyModifier::Mod_Ctrl;
    if (held & BANANA_MOD_ALT)
        modifiers |= KeyModifier::Mod_Alt;
    return modifiers;
}

static MouseButton mouse_button(int banana_button)
{
    switch (banana_button) {
    case 1:
        return MouseButton::Primary;
    case 2:
        return MouseButton::Secondary;
    case 3:
        return MouseButton::Middle;
    default:
        return MouseButton::None;
    }
}

static Web::MouseEvent mouse_event(Web::MouseEvent::Type type, Gfx::IntPoint position, MouseButton button, MouseButton buttons, KeyModifier modifiers)
{
    Web::MouseEvent event {};
    event.type = type;
    event.position = position.to_type<Web::DevicePixels>();
    event.screen_position = event.position;
    event.button = button;
    event.buttons = buttons;
    event.modifiers = modifiers;
    return event;
}

void BrowserWindow::pump_window_events()
{
    banana_event_t event;
    // (a burst of mouse motion is read in one go: only its last position goes to the page)
    Optional<banana_event_t> pending_motion;
    while (!m_closing && m_window.id >= 0 && bwin_event(&m_window, &event)) {
        if (event.type == BANANA_EV_MOUSE_MOVE) {
            pending_motion = event;
            continue;
        }
        if (pending_motion.has_value()) {
            handle_event(*pending_motion);
            pending_motion.clear();
        }
        handle_event(event);
    }
    if (pending_motion.has_value() && !m_closing)
        handle_event(*pending_motion);
}

void BrowserWindow::handle_event(banana_event_t const& event)
{
    auto* tab = active_tab();
    if (!tab || m_closing)
        return;
    auto in_page = Gfx::IntPoint { event.x, event.y - chrome_height };
    auto page = tab->page_size().to_type<int>();
    auto clamped = Gfx::IntPoint { clamp(in_page.x(), 0, max(0, page.width() - 1)), clamp(in_page.y(), 0, max(0, page.height() - 1)) };

    switch (event.type) {
    case BANANA_EV_CLOSE:
        close_window();
        return;

    case BANANA_EV_RESIZE:
        page_resized();
        return;

    case BANANA_EV_FOCUS:
        m_window_focused = event.x != 0;
        if (m_window_focused)
            s_last_active = this;
        tab->set_has_system_focus(m_window_focused);
        return;

    case BANANA_EV_MOUSE_DOWN: {
        s_last_active = this;
        if (m_menu_open) {
            // (a click on the menu runs its item; anywhere else it only closes the menu)
            auto item = menu_item_at(event.x, event.y);
            if (item >= 0)
                run_menu_item(item);
            else
                close_menu();
            return;
        }
        if (event.y < tab_strip_height) {
            handle_tab_strip_click(event.x, event.button);
            return;
        }
        if (event.y < chrome_height) {
            handle_toolbar_click(event.x, event.button);
            return;
        }
        if (m_address_focused) {
            m_address_focused = false;
            tab->m_address = tab->displayed_url().serialize().to_byte_string();
            draw_toolbar();
            bwin_update(&m_window);
        }
        clear_hint(*tab);
        if (auto* popup = tab->popup()) {
            auto held = modifiers();
            popup_handled(*tab, popup->mouse_down({ event.x, event.y }, has_flag(held, KeyModifier::Mod_Ctrl), has_flag(held, KeyModifier::Mod_Shift)));
            return;
        }
        auto button = mouse_button(event.button);
        auto now = MonotonicTime::now();
        auto distance = max(abs(in_page.x() - m_last_press_position.x()), abs(in_page.y() - m_last_press_position.y()));
        if (button == m_last_pressed_mouse_button && now - m_last_press_time < double_click_interval && distance <= double_click_distance)
            ++m_click_count;
        else
            m_click_count = 1;
        m_last_pressed_mouse_button = button;
        m_last_press_position = in_page;
        m_last_press_time = now;

        m_held_mouse_buttons |= button;
        auto page_event = mouse_event(Web::MouseEvent::Type::MouseDown, clamped, button, m_held_mouse_buttons, modifiers());
        page_event.click_count = m_click_count;
        tab->enqueue_input_event(move(page_event));
        return;
    }

    case BANANA_EV_MOUSE_UP: {
        // (the end of a selection with the mouse in the address)
        m_address_dragging = m_address_drag_pending = false;
        auto button = mouse_button(event.button);
        if (!has_flag(m_held_mouse_buttons, button))
            return;
        m_held_mouse_buttons &= ~button;
        auto page_event = mouse_event(Web::MouseEvent::Type::MouseUp, clamped, button, m_held_mouse_buttons, modifiers());
        page_event.click_count = m_click_count;
        tab->enqueue_input_event(move(page_event));
        return;
    }

    case BANANA_EV_MOUSE_MOVE:
        if (m_menu_open) {
            auto item = menu_item_at(event.x, event.y);
            if (item != m_menu_hover) {
                m_menu_hover = item;
                draw_menu();
                bwin_update(&m_window);
            }
            return;
        }
        if (m_address_dragging || m_address_drag_pending) {
            if (event.buttons & 1) {
                address_mouse_drag(event.x);
                return;
            }
            m_address_dragging = m_address_drag_pending = false;
        }
        if (auto* popup = tab->popup(); popup && m_held_mouse_buttons == MouseButton::None) {
            popup->mouse_move({ event.x, event.y }, (event.buttons & 1) != 0);
            tab_popup_changed(*tab);
            return;
        }
        // A drag that leaves the page keeps going at its edge.
        if (in_page.y() < 0 && m_held_mouse_buttons == MouseButton::None)
            return;
        m_pointer_position = clamped;
        tab->enqueue_input_event(mouse_event(Web::MouseEvent::Type::MouseMove, clamped, MouseButton::None, m_held_mouse_buttons, modifiers()));
        return;

    case BANANA_EV_WHEEL: {
        clear_hint(*tab);
        if (auto* popup = tab->popup()) {
            popup->wheel(event.y);
            tab_popup_changed(*tab);
            return;
        }
        if (in_page.y() < 0)
            return;
        auto page_event = mouse_event(Web::MouseEvent::Type::MouseWheel, clamped, MouseButton::None, m_held_mouse_buttons, modifiers());
        page_event.wheel_delta_y = event.y * wheel_pixels_per_notch;
        page_event.wheel_tick_120ths_y = Web::wheel_tick_120ths_from_pixel_delta(page_event.wheel_delta_y, Web::WheelDeltaPrecision::Discrete);
        page_event.wheel_delta_precision = Web::WheelDeltaPrecision::Discrete;
        // (ev.y holds the notches, not a position: the wheel turns where the pointer last was)
        page_event.position = m_pointer_position.to_type<Web::DevicePixels>();
        page_event.screen_position = page_event.position;
        tab->enqueue_input_event(move(page_event));
        return;
    }

    case BANANA_EV_KEY: {
        s_last_active = this;
        int key = event.key;
        // A character beyond ASCII (é, €, ß...) comes as its UTF-8 bytes, one key event each: they are put together
        // here into one key, its code point with text_key_flag.
        if (key >= 0x80 && key <= 0xFF) {
            if ((key & 0xC0) == 0x80 && m_utf8_need > 0) {
                m_utf8_code_point = (m_utf8_code_point << 6) | static_cast<u32>(key & 0x3F);
                if (--m_utf8_need > 0)
                    return;
                if (m_utf8_code_point < 0x80 || m_utf8_code_point > 0x10FFFF)
                    return;
                key = text_key_flag | static_cast<int>(m_utf8_code_point);
            } else {
                m_utf8_need = (key & 0xE0) == 0xC0 ? 1 : (key & 0xF0) == 0xE0 ? 2 : (key & 0xF8) == 0xF0 ? 3 : 0;
                m_utf8_code_point = static_cast<u32>(key & (0x3F >> m_utf8_need));
                return;
            }
        } else {
            m_utf8_need = 0;
        }
        m_key_is_altgr_text = (banana_key_mods() & BANANA_MOD_ALTGR) != 0 && text_code_point(key) != 0;
        ScopeGuard reset_altgr = [this] { m_key_is_altgr_text = false; };
        clear_hint(*tab);
        if (m_menu_open)
            handle_menu_key(key);
        else if (m_find_active && !m_address_focused)
            handle_find_key(key);
        else if (m_address_focused)
            handle_address_key(key);
        else
            handle_page_key(key);
        return;
    }

    case BANANA_EV_DROP: {
        Vector<ByteString> paths;
        char path[1024];
        for (int i = 0; i < event.key; ++i) {
            if (bwin_dropped(&m_window, i, path, sizeof(path)) == 0)
                paths.append(ByteString { path, strlen(path) });
        }
        if (!paths.is_empty() && in_page.y() >= 0 && !tab->popup())
            tab->drop_files(clamped, paths);
        return;
    }

    default:
        return;
    }
}

void BrowserWindow::handle_tab_strip_click(int x, int button)
{
    for (size_t i = 0; i < m_tabs.size(); ++i) {
        auto rect = tab_rect(i);
        if (x < rect.x() || x >= rect.right())
            continue;
        // (the middle button, or the x: the tab closes)
        if (button == 3 || (rect.width() >= 40 && x >= tab_close_rect(i).x() - 2)) {
            close_tab(i);
            return;
        }
        activate_tab(i);
        return;
    }
    auto plus = new_tab_button_rect();
    if (x >= plus.x() && x < plus.right() + 4)
        open_tab_for_typing();
}

void BrowserWindow::handle_toolbar_click(int x, int button_pressed)
{
    auto* tab = active_tab();
    int button = x / (button_width + button_margin);
    if (x < address_rect().x() && button < 3) {
        if (button == 0)
            tab->traverse_the_history_by_delta(-1);
        else if (button == 1)
            tab->traverse_the_history_by_delta(1);
        else if (tab->m_loading)
            tab->stop_loading();
        else
            tab->reload();
        return;
    }
    if (menu_button_rect().contains(Gfx::IntPoint { x, menu_button_rect().y() + 1 })) {
        open_menu();
        return;
    }
    if (x >= address_rect().x() && x < address_rect().right())
        address_mouse_down(x, button_pressed);
}

// The browser's keys that work wherever the keyboard is (the page, the address, find): tabs and windows.
static bool is_control_letter(int key, int letter)
{
    return key == letter || key == letter - 'a' + 'A' || key == letter - 'a' + 1;
}

void BrowserWindow::focus_address(bool select_all)
{
    auto* tab = active_tab();
    if (!tab)
        return;
    if (m_find_active)
        end_find();
    m_address_focused = true;
    m_caret = tab->m_address.length();
    m_anchor = select_all ? 0 : m_caret;
    m_address_first = 0;
    m_address_undo = tab->m_address;
    draw_toolbar();
    bwin_update(&m_window);
}

// (the character start nearest to x, in the window)
size_t BrowserWindow::address_offset_at(int x)
{
    auto* tab = active_tab();
    if (!tab)
        return 0;
    auto const& text = tab->m_address;
    int origin = address_rect().x() + 6;
    size_t at = min(m_address_first, text.length());
    if (x <= origin)
        return at;
    int left = 0;
    while (at < text.length()) {
        auto next = next_character(text, at);
        int right = text_width(text, m_address_first, next);
        if (x < origin + (left + right) / 2)
            return at;
        left = right;
        at = next;
    }
    return text.length();
}

void BrowserWindow::address_mouse_down(int x, int button)
{
    auto* tab = active_tab();
    if (!tab)
        return;
    // (the first click selects the whole address, as other browsers do: typing replaces it; a drag selects from
    // where it began)
    if (!m_address_focused || m_find_active) {
        focus_address(true);
        m_address_drag_pending = button == 1;
        m_address_press_x = x;
        m_address_clicks = 0;
        return;
    }
    if (button != 1)
        return;
    auto now = MonotonicTime::now();
    if (now - m_address_click_time < double_click_interval && abs(x - m_address_click_x) <= double_click_distance)
        m_address_clicks = m_address_clicks >= 3 ? 1 : m_address_clicks + 1;
    else
        m_address_clicks = 1;
    m_address_click_time = now;
    m_address_click_x = x;

    auto const& text = tab->m_address;
    auto at = address_offset_at(x);
    if (m_address_clicks == 2) {
        // (a word, or the run of other characters there)
        size_t from = at, to = at;
        bool word = at < text.length() ? is_word_byte(text[at]) : (at > 0 && is_word_byte(text[at - 1]));
        while (from > 0 && is_word_byte(text[from - 1]) == word)
            --from;
        while (to < text.length() && is_word_byte(text[to]) == word)
            ++to;
        m_anchor = from;
        m_caret = to;
    } else if (m_address_clicks == 3) {
        m_anchor = 0;
        m_caret = text.length();
    } else {
        m_caret = at;
        if ((modifiers() & KeyModifier::Mod_Shift) == 0)
            m_anchor = at;
        m_address_dragging = true;
    }
    draw_toolbar();
    bwin_update(&m_window);
}

void BrowserWindow::address_mouse_drag(int x)
{
    auto* tab = active_tab();
    if (!tab || !m_address_focused)
        return;
    if (m_address_drag_pending) {
        if (abs(x - m_address_press_x) < 4)
            return;
        m_address_drag_pending = false;
        m_address_dragging = true;
        m_anchor = address_offset_at(m_address_press_x);
    }
    // (past the bar's left edge the address scrolls back; past its right, on)
    if (x < address_rect().x() + 6 && m_address_first > 0)
        m_address_first = previous_character(tab->m_address, m_address_first);
    auto at = address_offset_at(x);
    if (at == m_caret)
        return;
    m_caret = at;
    draw_toolbar();
    bwin_update(&m_window);
}

void BrowserWindow::address_scroll_to_caret()
{
    auto* tab = active_tab();
    if (!tab)
        return;
    auto const& text = tab->m_address;
    m_caret = min(m_caret, text.length());
    m_anchor = min(m_anchor, text.length());
    m_address_first = min(m_address_first, m_caret);
    int room = address_rect().width() - 12;
    while (m_address_first < m_caret && text_width(text, m_address_first, m_caret) > room)
        m_address_first = next_character(text, m_address_first);
    // (no empty room at the end while there is more before)
    while (m_address_first > 0 && text_width(text, previous_character(text, m_address_first), text.length()) <= room)
        m_address_first = previous_character(text, m_address_first);
}

void BrowserWindow::address_replace(size_t from, size_t to, StringView inserted)
{
    auto* tab = active_tab();
    auto& text = tab->m_address;
    from = min(from, text.length());
    to = clamp(to, from, text.length());
    m_address_undo = text;
    StringBuilder builder;
    builder.append(text.view().substring_view(0, from));
    builder.append(inserted);
    builder.append(text.view().substring_view(to));
    text = builder.to_byte_string();
    m_caret = m_anchor = from + inserted.length();
}

// What is typed at the end of the address is completed from the pages visited: the rest of the first site (or,
// once a / is typed, address) that begins with it, with or without its https:// and www., comes selected after
// the caret, so that typing on replaces it, Backspace takes it away and Enter goes there.
void BrowserWindow::address_complete()
{
    auto* tab = active_tab();
    auto& text = tab->m_address;
    if (text.is_empty() || m_caret != text.length() || m_anchor != m_caret || text.contains(' '))
        return;
    auto typed = text.view();
    auto entries = history_store().autocomplete_entries(typed, 8);
    for (auto const& entry : entries) {
        auto url = entry.url.bytes_as_string_view();
        for (auto prefix : { ""sv, "https://"sv, "http://"sv, "https://www."sv, "http://www."sv, "www."sv }) {
            if (!url.starts_with(prefix))
                continue;
            auto rest = url.substring_view(prefix.length());
            // (the site's name until a / is typed, then the whole address, as Firefox does)
            if (!typed.contains('/')) {
                if (auto slash = rest.find('/'); slash.has_value())
                    rest = rest.substring_view(0, *slash);
            }
            if (rest.length() <= typed.length() || !rest.starts_with(typed, CaseSensitivity::CaseInsensitive))
                continue;
            auto completion = rest.substring_view(typed.length());
            StringBuilder builder;
            builder.append(typed);
            builder.append(completion);
            text = builder.to_byte_string();
            m_anchor = typed.length();
            m_caret = text.length();
            return;
        }
    }
}

void BrowserWindow::handle_address_key(int key)
{
    auto* tab = active_tab();
    auto& text = tab->m_address;
    m_caret = min(m_caret, text.length());
    m_anchor = min(m_anchor, text.length());
    auto held = modifiers();
    bool ctrl = (held & KeyModifier::Mod_Ctrl) != 0;
    bool shift = (held & KeyModifier::Mod_Shift) != 0;
    bool alt = (held & KeyModifier::Mod_Alt) != 0;
    size_t from = min(m_caret, m_anchor), to = max(m_caret, m_anchor);
    bool selected = from != to;
    // (the caret moves; with Shift the selection goes along)
    auto move_to = [&](size_t at) {
        m_caret = at;
        if (!shift)
            m_anchor = at;
    };

    switch (key) {
    case '\n':
    case '\r':
        m_address_focused = false;
        open_url(text);
        return;
    case 27:
        // (the first Escape puts the page's address back; the next leaves the bar)
        if (auto shown = tab->displayed_url().serialize().to_byte_string(); text != shown && !shown.is_empty()) {
            text = shown;
            m_anchor = 0;
            m_caret = text.length();
        } else {
            m_address_focused = false;
        }
        break;
    case 8:
    case 127:
        // (Backspace: the selection, else the character before; with Ctrl - or as 127, Ctrl+Backspace - the word)
        if (selected)
            address_replace(from, to, {});
        else if (m_caret > 0)
            address_replace(ctrl || key == 127 ? previous_word(text, m_caret) : previous_character(text, m_caret), m_caret, {});
        break;
    case BANANA_KEY_DELETE:
        if (selected)
            address_replace(from, to, {});
        else if (m_caret < text.length())
            address_replace(m_caret, ctrl ? next_word(text, m_caret) : next_character(text, m_caret), {});
        break;
    case BANANA_KEY_LEFT:
        if (alt) {
            handle_page_key(key);
            return;
        }
        if (selected && !shift)
            m_caret = m_anchor = from;
        else
            move_to(ctrl ? previous_word(text, m_caret) : previous_character(text, m_caret));
        break;
    case BANANA_KEY_RIGHT:
        if (alt) {
            handle_page_key(key);
            return;
        }
        if (selected && !shift)
            m_caret = m_anchor = to;
        else
            move_to(ctrl ? next_word(text, m_caret) : next_character(text, m_caret));
        break;
    case BANANA_KEY_HOME:
    case BANANA_KEY_UP:
        move_to(0);
        break;
    case BANANA_KEY_END:
    case BANANA_KEY_DOWN:
        move_to(text.length());
        break;
    default: {
        // (Ctrl + a letter may come as the letter with Ctrl held, or as its control character: Ctrl+A as 1)
        int letter = 0;
        if (key >= 1 && key <= 26 && key != 9)
            letter = 'a' + key - 1;
        else if (ctrl && !alt && key >= 'a' && key <= 'z')
            letter = key;
        else if (ctrl && !alt && key >= 'A' && key <= 'Z')
            letter = key - 'A' + 'a';
        if (letter != 0) {
            switch (letter) {
            case 'a':
                m_anchor = 0;
                m_caret = text.length();
                break;
            case 'c':
            case 'x':
                if (!selected)
                    return;
                banana_copy(text.substring(from, to - from).characters());
                if (letter == 'x')
                    address_replace(from, to, {});
                break;
            case 'v': {
                // (the clipboard's text on one line: its line breaks and tabs as spaces, and trimmed)
                StringBuilder pasted;
                for (auto const* p = banana_paste(); p && *p; ++p)
                    pasted.append(*p == '\n' || *p == '\r' || *p == '\t' ? ' ' : *p);
                auto line = pasted.to_byte_string().trim_whitespace();
                if (line.is_empty())
                    return;
                address_replace(from, to, line);
                break;
            }
            case 'z': {
                auto before = exchange(text, m_address_undo);
                m_address_undo = move(before);
                m_anchor = m_caret = text.length();
                break;
            }
            default:
                // (the browser's other keys, as on the page)
                handle_page_key(key);
                return;
            }
            break;
        }
        if (ctrl) {
            handle_page_key(key);
            return;
        }
        auto code_point = text_code_point(key);
        if (code_point == 0)
            return;
        StringBuilder builder;
        builder.append_code_point(code_point);
        bool at_end = to == text.length();
        address_replace(from, to, builder.string_view());
        if (at_end)
            address_complete();
        break;
    }
    }
    draw_toolbar();
    bwin_update(&m_window);
}

static KeyCode key_code_for(int key, u32& code_point)
{
    code_point = 0;
    switch (key) {
    case '\n':
    case '\r':
        code_point = '\n';
        return KeyCode::Key_Return;
    case 8:
        return KeyCode::Key_Backspace;
    case 9:
        code_point = '\t';
        return KeyCode::Key_Tab;
    case 27:
        return KeyCode::Key_Escape;
    case BANANA_KEY_UP:
        return KeyCode::Key_Up;
    case BANANA_KEY_DOWN:
        return KeyCode::Key_Down;
    case BANANA_KEY_LEFT:
        return KeyCode::Key_Left;
    case BANANA_KEY_RIGHT:
        return KeyCode::Key_Right;
    case BANANA_KEY_HOME:
        return KeyCode::Key_Home;
    case BANANA_KEY_END:
        return KeyCode::Key_End;
    case BANANA_KEY_PGUP:
        return KeyCode::Key_PageUp;
    case BANANA_KEY_PGDN:
        return KeyCode::Key_PageDown;
    case BANANA_KEY_DELETE:
        return KeyCode::Key_Delete;
    default:
        break;
    }
    if (auto text = text_code_point(key); text != 0) {
        code_point = text;
        return Web::UIEvents::code_point_to_key_code(code_point);
    }
    return KeyCode::Key_Invalid;
}

void BrowserWindow::handle_page_key(int key)
{
    auto* tab = active_tab();
    auto held = modifiers();
    bool ctrl = (held & KeyModifier::Mod_Ctrl) != 0;
    bool shift = (held & KeyModifier::Mod_Shift) != 0;
    bool alt = (held & KeyModifier::Mod_Alt) != 0;

    // (Ctrl + a letter may come as the letter with Ctrl held, or as its control character: Ctrl + L as 12)
    if (key >= 1 && key <= 26 && key != 8 && key != 9 && key != 10 && key != 13) {
        key = 'a' + key - 1;
        ctrl = true;
        held |= KeyModifier::Mod_Ctrl;
    }

    // The browser's own keys: tabs and windows (Ctrl+T is the desktop's Start menu: a new tab is Ctrl+Shift+T, as
    // in Banana's Terminal)
    if (ctrl && shift && is_control_letter(key, 't')) {
        open_tab_for_typing();
        return;
    }
    if (ctrl && is_control_letter(key, 'w')) {
        close_tab(m_active);
        return;
    }
    if (ctrl && is_control_letter(key, 'n')) {
        open_window_for_typing(shift ? WebView::IsPrivate::Yes : WebView::IsPrivate::No);
        return;
    }
    if (ctrl && (key == 9 || key == BANANA_KEY_PGDN || key == BANANA_KEY_PGUP) && m_tabs.size() > 1) {
        bool back = key == BANANA_KEY_PGUP || (key == 9 && shift);
        activate_tab(back ? (m_active + m_tabs.size() - 1) % m_tabs.size() : (m_active + 1) % m_tabs.size());
        return;
    }
    if (ctrl && key >= '1' && key <= '9') {
        auto index = key == '9' ? m_tabs.size() - 1 : static_cast<size_t>(key - '1');
        if (index < m_tabs.size())
            activate_tab(index);
        return;
    }
    if (ctrl && is_control_letter(key, 'l')) {
        focus_address(true);
        return;
    }
    if (ctrl && is_control_letter(key, 'r')) {
        tab->reload();
        return;
    }
    if (ctrl && is_control_letter(key, 'f')) {
        start_find();
        return;
    }
    if (ctrl && is_control_letter(key, 'h')) {
        open_url("about:history"sv);
        return;
    }
    if (ctrl && is_control_letter(key, 'j')) {
        open_url("about:downloads"sv);
        return;
    }
    if (ctrl && is_control_letter(key, 'u')) {
        tab->get_source();
        return;
    }
    if (ctrl && (key == '=' || key == '+')) {
        tab->zoom_in();
        zoom_changed();
        return;
    }
    if (ctrl && key == '-') {
        tab->zoom_out();
        zoom_changed();
        return;
    }
    if (ctrl && key == '0') {
        tab->reset_zoom();
        zoom_changed();
        return;
    }
    if (alt && key == BANANA_KEY_LEFT) {
        tab->traverse_the_history_by_delta(-1);
        return;
    }
    if (alt && key == BANANA_KEY_RIGHT) {
        tab->traverse_the_history_by_delta(1);
        return;
    }
    if (m_address_focused)
        return;

    // (what the page asks has the keyboard; the browser's own keys, above, go on)
    if (auto* popup = tab->popup()) {
        popup_handled(*tab, popup->key({ key, ctrl ? 0 : text_code_point(key), ctrl, shift }));
        return;
    }
    if (key == 27 && tab->is_fullscreen() == Web::ViewportIsFullscreen::Yes) {
        tab->exit_fullscreen();
        return;
    }

    u32 code_point = 0;
    auto key_code = key_code_for(key, code_point);
    if (key_code == KeyCode::Key_Invalid && code_point == 0)
        return;

    auto types_text = code_point != 0 && !ctrl && !alt;
    auto key_event = [&](Web::KeyEvent::Type type) {
        Web::KeyEvent event {};
        event.type = type;
        event.key = key_code;
        event.modifiers = held;
        event.code_point = code_point;
        event.repeat = false;
        event.should_insert_text = type == Web::KeyEvent::Type::KeyDown && types_text;
        return event;
    };
    // (Banana OS reports presses only: each is a press and a release)
    tab->enqueue_input_event(key_event(Web::KeyEvent::Type::KeyDown));
    tab->enqueue_input_event(key_event(Web::KeyEvent::Type::KeyUp));
}

void BrowserWindow::page_resized()
{
    bwin_clear(&m_window, 0xFFFFFFu);
    draw_chrome();
    if (auto* tab = active_tab(); tab && tab->page_size() != page_size())
        tab->reset_viewport_size(page_size());
    draw_page({});
    draw_over_page();
    bwin_update(&m_window);
}

}
