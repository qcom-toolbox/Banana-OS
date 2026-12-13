/*
 * Ladybird in a Banana OS window.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "BananaWebView.h"

#include <AK/StringBuilder.h>
#include <AK/Utf8View.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/SharedImageBuffer.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/Application.h>
#include <LibWebView/PageBackingStores.h>
#include <LibWebView/URL.h>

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
static constexpr unsigned address_color = 0xFFFFFFu;
static constexpr unsigned address_focus_color = 0x3A7BD5u;
static constexpr unsigned text_color = 0x1D232Cu;
static constexpr unsigned dim_text_color = 0x808890u;
static constexpr unsigned selection_color = 0xB8D4F8u;

static constexpr int button_width = 30;
static constexpr int button_margin = 4;

ErrorOr<NonnullOwnPtr<BananaWebView>> BananaWebView::create(Core::AnonymousBuffer theme, int width, int height)
{
    bwin_t window {};
    if (bwin_open(&window, "Ladybird", width, height) != 0)
        return Error::from_string_literal("Could not open a window: is the desktop running (startx)?");
    bwin_resizable(&window, 320, 200);
    bwin_wheel(&window);

    auto page_size = Web::DevicePixelSize { window.w, max(1, window.h - toolbar_height) };
    auto view = adopt_own(*new BananaWebView(move(theme), page_size));
    view->m_window = window;
    TRY(view->initialize_tab(Web::HTML::VisibilityState::Visible));
    view->set_presents_from_cpu_memory(true);

    view->m_event_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(event_poll_interval_ms), [view = view.ptr()] {
        view->pump_window_events();
    });
    view->m_event_timer->start();

    bwin_clear(&view->m_window, 0xFFFFFFu);
    view->draw_toolbar();
    bwin_update(&view->m_window);
    return view;
}

BananaWebView::BananaWebView(Core::AnonymousBuffer theme, Web::DevicePixelSize viewport_size)
    : HeadlessWebView(move(theme), viewport_size)
{
    on_title_change = [this](Utf16String const& title) {
        auto text = title.to_utf8();
        auto window_title = text.is_empty() ? ByteString { "Ladybird" } : ByteString::formatted("{} - Ladybird", text);
        bwin_title(&m_window, window_title.characters());
    };
    on_url_change = [this](URL::URL const& url) {
        if (!m_address_focused)
            m_address = url.serialize().to_byte_string();
        draw_toolbar();
        bwin_update(&m_window);
    };
    on_loading_state_change = [this](bool loading) {
        m_loading = loading;
        draw_toolbar();
        bwin_update(&m_window);
    };
}

BananaWebView::~BananaWebView()
{
    m_event_timer = nullptr;
    bwin_close(&m_window);
}

void BananaWebView::quit()
{
    m_event_timer = nullptr;
    bwin_close(&m_window);
    Core::EventLoop::current().quit(0);
}

void BananaWebView::open_url(StringView text)
{
    auto url = WebView::sanitize_url(text, WebView::Application::settings().search_engine_settings().engine);
    if (!url.has_value())
        return;
    m_address = url->serialize().to_byte_string();
    load_from_browser_ui(*url);
    draw_toolbar();
    bwin_update(&m_window);
}

// ── drawing ───────────────────────────────────────────────────────────

Gfx::IntRect BananaWebView::address_rect() const
{
    int x = 3 * (button_width + button_margin) + button_margin;
    return { x, 5, max(10, m_window.w - x - button_margin), toolbar_height - 10 };
}

void BananaWebView::draw_toolbar()
{
    if (m_window.id < 0)
        return;
    bwin_fill_rect(&m_window, 0, 0, m_window.w, toolbar_height - 1, toolbar_color);
    bwin_fill_rect(&m_window, 0, toolbar_height - 1, m_window.w, 1, toolbar_line_color);

    char const* labels[] = { "<", ">", m_loading ? "x" : "R" };
    for (int i = 0; i < 3; ++i)
        bwin_button(&m_window, button_margin + i * (button_width + button_margin), 5, button_width, toolbar_height - 10, labels[i], 0);

    auto rect = address_rect();
    bwin_fill_rect(&m_window, rect.x(), rect.y(), rect.width(), rect.height(), address_color);
    bwin_rect(&m_window, rect.x(), rect.y(), rect.width(), rect.height(), m_address_focused ? address_focus_color : toolbar_line_color);

    // The end of a long address, which is the part being typed.
    ByteString shown = m_address;
    int const text_size = 14;
    int const room = rect.width() - 12;
    while (!shown.is_empty() && banana_font_width(BANANA_FONT_SANS, text_size, shown.characters()) > room)
        shown = shown.substring(1);
    if (m_address_focused && m_address_selected && !shown.is_empty())
        bwin_fill_rect(&m_window, rect.x() + 5, rect.y() + 3, min(room + 2, banana_font_width(BANANA_FONT_SANS, text_size, shown.characters()) + 2), rect.height() - 6, selection_color);
    int text_x = bwin_font(&m_window, rect.x() + 6, rect.y() + (rect.height() - text_size) / 2 - 1, BANANA_FONT_SANS, text_size,
        shown.is_empty() && !m_address_focused ? "Type an address" : shown.characters(),
        shown.is_empty() && !m_address_focused ? dim_text_color : text_color);
    if (m_address_focused)
        bwin_fill_rect(&m_window, text_x + 1, rect.y() + 4, 1, rect.height() - 8, text_color);
}

void BananaWebView::draw_page(Optional<Gfx::IntRect> damage)
{
    if (m_window.id < 0 || !m_window.px)
        return;
    auto frame = backing_stores().displayed_frame();
    if (!frame.has_value() || !frame->shared_image_buffer)
        return;
    auto bitmap = frame->shared_image_buffer->bitmap_if_present();
    if (!bitmap)
        return;

    auto page_rect = Gfx::IntRect { 0, 0, min(bitmap->width(), m_window.w), min(bitmap->height(), m_window.h - toolbar_height) };
    auto rect = damage.has_value() ? damage->intersected(page_rect) : page_rect;
    if (rect.is_empty())
        return;

    // Frames are BGRA or BGRx (0xAARRGGBB as a 32-bit number here, which is the window's 0x00RRGGBB with alpha),
    // or RGBA / RGBx, whose red and blue change places.
    auto red_is_low_byte = bitmap->format() == Gfx::BitmapFormat::RGBA8888 || bitmap->format() == Gfx::BitmapFormat::RGBx8888;
    for (int y = rect.top(); y < rect.bottom(); ++y) {
        auto const* source = bitmap->scanline(y);
        auto* destination = m_window.px + (y + toolbar_height) * m_window.w;
        for (int x = rect.left(); x < rect.right(); ++x) {
            u32 pixel = source[x];
            if (red_is_low_byte)
                pixel = ((pixel & 0xFF) << 16) | (pixel & 0xFF00) | ((pixel >> 16) & 0xFF);
            destination[x] = pixel & 0xFFFFFF;
        }
    }
}

void BananaWebView::did_accept_presented_backing_store(i32, Gfx::IntRect damage_rect)
{
    draw_page(damage_rect);
    bwin_update(&m_window);
}

// ── input ─────────────────────────────────────────────────────────────

KeyModifier BananaWebView::modifiers() const
{
    int held = banana_key_mods();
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

void BananaWebView::pump_window_events()
{
    banana_event_t event;
    // (a burst of mouse motion is read in one go: only its last position goes to the page)
    Optional<banana_event_t> pending_motion;
    while (m_window.id >= 0 && bwin_event(&m_window, &event)) {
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
    if (pending_motion.has_value())
        handle_event(*pending_motion);
}

void BananaWebView::handle_event(banana_event_t const& event)
{
    auto in_page = Gfx::IntPoint { event.x, event.y - toolbar_height };
    auto page = viewport_size().to_type<int>();
    auto clamped = Gfx::IntPoint { clamp(in_page.x(), 0, max(0, page.width() - 1)), clamp(in_page.y(), 0, max(0, page.height() - 1)) };

    switch (event.type) {
    case BANANA_EV_CLOSE:
        quit();
        return;

    case BANANA_EV_RESIZE:
        page_resized();
        return;

    case BANANA_EV_MOUSE_DOWN: {
        if (event.y < toolbar_height) {
            handle_toolbar_click(event.x);
            return;
        }
        if (m_address_focused) {
            m_address_focused = false;
            m_address = displayed_url().serialize().to_byte_string();
            draw_toolbar();
            bwin_update(&m_window);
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
        enqueue_input_event(move(page_event));
        return;
    }

    case BANANA_EV_MOUSE_UP: {
        auto button = mouse_button(event.button);
        if (!has_flag(m_held_mouse_buttons, button))
            return;
        m_held_mouse_buttons &= ~button;
        auto page_event = mouse_event(Web::MouseEvent::Type::MouseUp, clamped, button, m_held_mouse_buttons, modifiers());
        page_event.click_count = m_click_count;
        enqueue_input_event(move(page_event));
        return;
    }

    case BANANA_EV_MOUSE_MOVE:
        // A drag that leaves the page keeps going at its edge.
        if (in_page.y() < 0 && m_held_mouse_buttons == MouseButton::None)
            return;
        m_pointer_position = clamped;
        enqueue_input_event(mouse_event(Web::MouseEvent::Type::MouseMove, clamped, MouseButton::None, m_held_mouse_buttons, modifiers()));
        return;

    case BANANA_EV_WHEEL: {
        if (in_page.y() < 0)
            return;
        auto page_event = mouse_event(Web::MouseEvent::Type::MouseWheel, clamped, MouseButton::None, m_held_mouse_buttons, modifiers());
        page_event.wheel_delta_y = event.y * wheel_pixels_per_notch;
        page_event.wheel_tick_120ths_y = Web::wheel_tick_120ths_from_pixel_delta(page_event.wheel_delta_y, Web::WheelDeltaPrecision::Discrete);
        page_event.wheel_delta_precision = Web::WheelDeltaPrecision::Discrete;
        // (ev.y holds the notches, not a position: the wheel turns where the pointer last was)
        page_event.position = m_pointer_position.to_type<Web::DevicePixels>();
        page_event.screen_position = page_event.position;
        enqueue_input_event(move(page_event));
        return;
    }

    case BANANA_EV_KEY:
        if (m_address_focused)
            handle_address_key(event.key);
        else
            handle_page_key(event.key);
        return;

    default:
        return;
    }
}

void BananaWebView::handle_toolbar_click(int x)
{
    int button = x / (button_width + button_margin);
    if (x < address_rect().x() && button < 3) {
        if (button == 0)
            traverse_the_history_by_delta(-1);
        else if (button == 1)
            traverse_the_history_by_delta(1);
        else if (m_loading)
            stop_loading();
        else
            reload();
        return;
    }
    if (x >= address_rect().x()) {
        m_address_focused = true;
        m_address_selected = true;
        draw_toolbar();
        bwin_update(&m_window);
    }
}

void BananaWebView::handle_address_key(int key)
{
    bool replace = exchange(m_address_selected, false);
    switch (key) {
    case '\n':
    case '\r':
        m_address_focused = false;
        open_url(m_address);
        return;
    case 27:
        m_address_focused = false;
        m_address = displayed_url().serialize().to_byte_string();
        break;
    case 8: {
        if (replace) {
            m_address = {};
            break;
        }
        // (one whole UTF-8 character)
        auto length = m_address.length();
        while (length > 0) {
            --length;
            if ((static_cast<u8>(m_address[length]) & 0xC0) != 0x80)
                break;
        }
        m_address = m_address.substring(0, length);
        break;
    }
    default:
        if (key >= ' ' && key != 0x7F && key < 0x100) {
            if ((modifiers() & KeyModifier::Mod_Ctrl) != 0)
                break;
            StringBuilder builder;
            if (!replace)
                builder.append(m_address);
            builder.append_code_point(static_cast<u32>(key));
            m_address = builder.to_byte_string();
        }
        break;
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
    if (key >= ' ' && key < 0x100 && key != 0x7F) {
        code_point = static_cast<u32>(key);
        return Web::UIEvents::code_point_to_key_code(code_point);
    }
    return KeyCode::Key_Invalid;
}

void BananaWebView::handle_page_key(int key)
{
    auto held = modifiers();
    bool ctrl = (held & KeyModifier::Mod_Ctrl) != 0;
    bool alt = (held & KeyModifier::Mod_Alt) != 0;

    // (Ctrl + a letter may come as the letter with Ctrl held, or as its control character: Ctrl + L as 12)
    if (key >= 1 && key <= 26 && key != 8 && key != 9 && key != 10 && key != 13) {
        key = 'a' + key - 1;
        ctrl = true;
        held |= KeyModifier::Mod_Ctrl;
    }

    // The browser's own keys
    if (ctrl && (key == 'l' || key == 'L')) {
        m_address_focused = true;
        m_address_selected = true;
        draw_toolbar();
        bwin_update(&m_window);
        return;
    }
    if (ctrl && (key == 'r' || key == 'R')) {
        reload();
        return;
    }
    if (alt && key == BANANA_KEY_LEFT) {
        traverse_the_history_by_delta(-1);
        return;
    }
    if (alt && key == BANANA_KEY_RIGHT) {
        traverse_the_history_by_delta(1);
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
    enqueue_input_event(key_event(Web::KeyEvent::Type::KeyDown));
    enqueue_input_event(key_event(Web::KeyEvent::Type::KeyUp));
}

void BananaWebView::page_resized()
{
    bwin_clear(&m_window, 0xFFFFFFu);
    draw_toolbar();
    auto page_size = Web::DevicePixelSize { m_window.w, max(1, m_window.h - toolbar_height) };
    if (page_size != viewport_size())
        reset_viewport_size(page_size);
    draw_page({});
    bwin_update(&m_window);
}

}
