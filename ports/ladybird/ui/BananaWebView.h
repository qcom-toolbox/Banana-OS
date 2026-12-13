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

// A Banana OS window with a toolbar (back, forward, reload, the address) above the page. The page is the frame the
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

    Web::UIEvents::KeyModifier modifiers() const;

    bwin_t m_window {};
    RefPtr<Core::Timer> m_event_timer;

    ByteString m_address;
    bool m_address_focused { false };
    // (just focused: the whole address is selected, and what is typed replaces it)
    bool m_address_selected { false };
    bool m_loading { false };

    Web::UIEvents::MouseButton m_held_mouse_buttons { Web::UIEvents::MouseButton::None };
    Web::UIEvents::MouseButton m_last_pressed_mouse_button { Web::UIEvents::MouseButton::None };
    Gfx::IntPoint m_last_press_position;
    Gfx::IntPoint m_pointer_position;
    MonotonicTime m_last_press_time { MonotonicTime::now_coarse() };
    int m_click_count { 0 };
};

}
