/*
 * Ladybird in Banana OS windows: a window has tabs, each tab is a page (a render process of its own).
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include "PagePopup.h"

#include <AK/ByteString.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Time.h>
#include <AK/Vector.h>
#include <LibCore/Forward.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebView/HeadlessWebView.h>

extern "C" {
#include <banana.h>
}

// (the kernel adds 8 to the keys held for AltGr - drivers/keyboard.c, keyboard_mods: the right Alt, or Ctrl+Alt)
#ifndef BANANA_MOD_ALTGR
#    define BANANA_MOD_ALTGR 8
#endif

namespace Banana {

class BrowserWindow;

// A page in a tab. Its frames go to its window when it is the tab shown; a tab that is not shown is hidden to the
// page (its timers and painting slow down, as in other browsers).
class Tab final : public WebView::HeadlessWebView {
public:
    static ErrorOr<NonnullOwnPtr<Tab>> create(BrowserWindow&, Core::AnonymousBuffer theme, Web::DevicePixelSize, Optional<WebView::CanonicalTraversable&> = {});
    virtual ~Tab() override;

    BrowserWindow& window() { return *m_window; }
    void move_to(BrowserWindow& window) { m_window = &window; }

    Web::DevicePixelSize page_size() const { return viewport_size(); }
    Core::AnonymousBuffer const& theme() const { return m_theme; }

    ByteString m_address;
    bool m_loading { false };

    // What the page asks (a message, a list, files...), drawn over it; the last asked is in front.
    PagePopup* popup() { return m_popups.is_empty() ? nullptr : m_popups.last().ptr(); }
    // (the one in front is over: it goes, then tells the page)
    void end_popup();
    void end_popups();
    // Files dropped on the window, at a point of the page.
    void drop_files(Gfx::IntPoint, Vector<ByteString> const& paths);

    // (a form's "Please fill out this field": at a point of the page, until the next key or click)
    ByteString m_hint;
    Gfx::IntPoint m_hint_position;

private:
    Tab(BrowserWindow&, Core::AnonymousBuffer theme, Web::DevicePixelSize);

    void take_requests();
    void open_popup(NonnullOwnPtr<PagePopup>);
    void open_message(MessagePopup::Kind, Utf16String const& message, Utf16String const& prompt_text, Function<void(MessagePopup::Answer)>);
    void end_message(bool accepted);

    // ^ViewImplementation
    virtual void did_accept_presented_backing_store(i32 bitmap_id, Gfx::IntRect damage_rect) override;
    // (the pages visited, for about:history)
    virtual void did_visit_page(URL::URL const&, Optional<String> const& title, WebView::HistoryVisitTransition) override;
    virtual void did_change_visited_page_title(URL::URL const&, String const& title) override;
    // (a page asks for a new tab or window: a link with target=_blank, window.open)
    virtual WebView::ViewImplementation* create_view_for_new_tab_or_window(WebView::IsPrivate) override;
    // (the clipboard: Banana OS's, which the other apps share - Ladybird's own kept only what it copied, not what
    // came from elsewhere)
    virtual Web::Clipboard::SystemClipboardItem clipboard_item() const override;
    virtual void insert_clipboard_item(Web::Clipboard::SystemClipboardItem) override;

    BrowserWindow* m_window { nullptr };
    Vector<NonnullOwnPtr<PagePopup>> m_popups;
    // (messages from the page shown now: from the third on, it can be told to stop)
    int m_messages { 0 };
    bool m_no_more_messages { false };
};

// A Banana OS window: the tabs above, a toolbar (back, forward, reload, the address, the menu), the page of the
// tab shown below. The window's mouse, wheel and keys go to that page.
class BrowserWindow {
public:
    AK_ALLOC_WITH_KMALLOC;

    // A private window's tabs have a session of their own, shared by the private windows: its cookies and what pages
    // store go when the last of them closes, and what is visited there is not in the history.
    static ErrorOr<BrowserWindow*> create(Core::AnonymousBuffer theme, int width, int height, WebView::IsPrivate = WebView::IsPrivate::No);
    ~BrowserWindow();

    static Vector<NonnullOwnPtr<BrowserWindow>>& all();
    // (the window last used: new pages from elsewhere go there)
    static BrowserWindow* last_active();
    static BrowserWindow* last_active(WebView::IsPrivate);
    WebView::IsPrivate is_private() const { return m_is_private; }

    Tab* active_tab() { return m_active < m_tabs.size() ? m_tabs[m_active].ptr() : nullptr; }
    ErrorOr<Tab*> new_tab(Optional<URL::URL> url, bool activate, Optional<WebView::CanonicalTraversable&> = {});
    // (a new tab from the user: the + , Ctrl+Shift+T, the menu - its address bar takes the keys)
    void open_tab_for_typing();
    void open_url(StringView);
    void activate_tab(size_t);
    // (in front of the others, and back if it was minimized)
    void raise();
    void close_tab(size_t);
    Optional<size_t> index_of(Tab const&) const;

    // from the tabs
    void tab_presented(Tab&, Gfx::IntRect damage);
    void tab_changed(Tab&);
    void tab_url_changed(Tab&, URL::URL const&);
    void tab_title_changed(Tab&);
    void tab_wants_close(Tab&);
    void tab_popup_changed(Tab&);
    void find_result(Tab&, size_t current_match_index, Optional<size_t> const& total_match_count);

    Web::DevicePixelSize page_size() const;
    Core::AnonymousBuffer const& theme() const { return m_theme; }

    static constexpr int tab_strip_height = 28;
    static constexpr int toolbar_height = 34;
    static constexpr int chrome_height = tab_strip_height + toolbar_height;
    // (a key that is a character beyond ASCII: its code point with this flag, from the UTF-8 the keyboard sends)
    static constexpr int text_key_flag = 0x40000000;

private:
    BrowserWindow(Core::AnonymousBuffer theme, WebView::IsPrivate);

    void open_window_for_typing(WebView::IsPrivate);

    void close_window();
    void pump_window_events();
    void handle_event(banana_event_t const&);
    void handle_page_key(int key);
    void handle_address_key(int key);
    void handle_toolbar_click(int x, int button);
    void handle_tab_strip_click(int x, int button);
    void page_resized();
    void update_title();

    void draw_chrome();
    void draw_tab_strip();
    void draw_toolbar();
    void draw_page(Optional<Gfx::IntRect> damage);
    // (what is over the page: what it asks, then the browser's menu)
    void draw_over_page();
    void clear_hint(Tab&);
    void popup_handled(Tab&, PagePopup::Is);
    Gfx::IntRect page_rect() const;
    void clear_page();
    Gfx::IntRect address_rect() const;

    // The address bar's editing: the keyboard there (handle_address_key), the mouse (a click puts the caret, a drag
    // or a double click selects), the part shown of a long address.
    void focus_address(bool select_all);
    void address_mouse_down(int x, int button);
    void address_mouse_drag(int x);
    size_t address_offset_at(int x);
    void address_replace(size_t from, size_t to, StringView text);
    void address_complete();
    void address_scroll_to_caret();

    // the tab strip: the tabs (each with its close button) and the + button
    int tab_width() const;
    Gfx::IntRect tab_rect(size_t) const;
    Gfx::IntRect tab_close_rect(size_t) const;
    Gfx::IntRect new_tab_button_rect() const;

    // The menu (the button at the toolbar's end): new tab and window, the browser's pages (history, bookmarks,
    // downloads, settings), find in page, zoom, the page's source.
    Gfx::IntRect menu_button_rect() const;
    Gfx::IntRect menu_rect() const;
    int menu_item_at(int x, int y) const;
    void draw_menu();
    void open_menu();
    void close_menu();
    void run_menu_item(int);
    void handle_menu_key(int key);

    // Find in page: the address bar asks for the text (Ctrl+F); Enter goes to the next match, Shift+Enter back.
    void start_find();
    void end_find();
    void handle_find_key(int key);
    void zoom_changed();

    Web::UIEvents::KeyModifier modifiers() const;

    Core::AnonymousBuffer m_theme;
    WebView::IsPrivate m_is_private { WebView::IsPrivate::No };
    bwin_t m_window {};
    RefPtr<Core::Timer> m_event_timer;

    Vector<NonnullOwnPtr<Tab>> m_tabs;
    size_t m_active { 0 };
    // (tabs closed, in the order closed: Ctrl+Shift+T opens the last again)
    Vector<URL::URL> m_closed_tabs;
    bool m_closing { false };
    // (the window has the desktop's keyboard: a new window comes up in front)
    bool m_window_focused { true };

    bool m_address_focused { false };
    // The address being edited: the caret and the other end of the selection (byte offsets in the tab's m_address,
    // at characters' starts; the same when nothing is selected), the first character shown (a long address scrolls
    // to keep the caret in sight), the mouse selecting, the clicks counted (a double click selects a word, a triple
    // the address), and the address before the last change (Ctrl+Z).
    size_t m_caret { 0 };
    size_t m_anchor { 0 };
    size_t m_address_first { 0 };
    bool m_address_dragging { false };
    bool m_address_drag_pending { false };
    int m_address_press_x { 0 };
    MonotonicTime m_address_click_time { MonotonicTime::now_coarse() };
    int m_address_click_x { -100 };
    int m_address_clicks { 0 };
    ByteString m_address_undo;

    bool m_menu_open { false };
    int m_menu_hover { -1 };

    bool m_find_active { false };
    ByteString m_find_text;
    ByteString m_find_status;

    Web::UIEvents::MouseButton m_held_mouse_buttons { Web::UIEvents::MouseButton::None };
    Web::UIEvents::MouseButton m_last_pressed_mouse_button { Web::UIEvents::MouseButton::None };
    Gfx::IntPoint m_last_press_position;
    Gfx::IntPoint m_pointer_position;
    MonotonicTime m_last_press_time { MonotonicTime::now_coarse() };
    int m_click_count { 0 };
    // (the key being handled was typed with AltGr: a character, not a shortcut)
    bool m_key_is_altgr_text { false };
    // (a UTF-8 character's bytes still to come, and what came of it so far)
    int m_utf8_need { 0 };
    u32 m_utf8_code_point { 0 };
};

}
