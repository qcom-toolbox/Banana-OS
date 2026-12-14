/*
 * Ladybird in a Banana OS window.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Time.h>
#include <LibCore/Forward.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebCommon/UIEvents/MouseButton.h>
#include <LibWebView/HeadlessWebView.h>

extern "C" {
#include <banana.h>
}

namespace Banana {

// A Banana OS window with a toolbar (back, forward, reload, the address, the menu) above the page. The page is the frame the
// render process presents, copied into the window; the window's mouse, wheel and keys go to the page.
class BananaWebView final : public WebView::HeadlessWebView {
public:
    static ErrorOr<NonnullOwnPtr<BananaWebView>> create(Core::AnonymousBuffer theme, int width, int height);
    virtual ~BananaWebView() override;

    void open_url(StringView);

    static constexpr int toolbar_height = 34;

private:
    BananaWebView(Core::AnonymousBuffer theme, Web::DevicePixelSize viewport_size);

    // ^ViewImplementation
    virtual void did_accept_presented_backing_store(i32 bitmap_id, Gfx::IntRect damage_rect) override;
    // (the pages visited, for about:history)
    virtual void did_visit_page(URL::URL const&, Optional<String> const& title, WebView::HistoryVisitTransition) override;
    virtual void did_change_visited_page_title(URL::URL const&, String const& title) override;

    void pump_window_events();
    void handle_event(banana_event_t const&);
    void handle_page_key(int key);
    void handle_address_key(int key);
    void handle_toolbar_click(int x);
    void page_resized();
    void quit();

    void draw_toolbar();
    void draw_page(Optional<Gfx::IntRect> damage);
    Gfx::IntRect address_rect() const;

    // The menu (the button at the toolbar's end): the browser's pages (history, bookmarks, downloads, settings),
    // find in page, zoom, the page's source.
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

    bwin_t m_window {};
    RefPtr<Core::Timer> m_event_timer;

    ByteString m_address;
    bool m_address_focused { false };
    // (just focused: the whole address is selected, and what is typed replaces it)
    bool m_address_selected { false };
    bool m_loading { false };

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
};

}
