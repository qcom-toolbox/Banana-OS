/*
 * What a page asks the person at the computer, drawn over the page in its tab: a message (alert, confirm, prompt), the
 * list of a <select>, the files for an <input type=file>, a colour.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibGfx/Color.h>
#include <LibGfx/Rect.h>
#include <LibWebCommon/HTML/FileFilter.h>
#include <LibWebCommon/HTML/SelectItem.h>

extern "C" {
#include <banana.h>
}

namespace Banana {

// A key for a popup: BANANA_KEY_*, Enter, Esc..., and the character it types (0: none).
struct PopupKey {
    int key { 0 };
    u32 code_point { 0 };
    bool ctrl { false };
    bool shift { false };
};

class PagePopup {
public:
    AK_ALLOC_WITH_KMALLOC;

    enum class Is {
        Open,
        Over,
    };

    virtual ~PagePopup() = default;

    // `page`: the part of the window the page has. Positions of the mouse are the window's too.
    virtual void draw(bwin_t&, Gfx::IntRect page) = 0;
    virtual Is mouse_down(Gfx::IntPoint, bool ctrl, bool shift) = 0;
    virtual void mouse_move(Gfx::IntPoint, bool) { }
    virtual void wheel(int) { }
    virtual Is key(PopupKey const&) = 0;
    // (alert, confirm, prompt: a page may ask again and again)
    virtual bool is_message() const { return false; }

    // Called once, when the popup is no longer the tab's: tells the page what was chosen, or that nothing was.
    virtual void answer() = 0;
};

// A line of text being typed.
class TextField {
public:
    TextField() = default;
    explicit TextField(ByteString text)
        : m_text(move(text))
        , m_caret(m_text.length())
        , m_all_selected(!m_text.is_empty())
    {
    }

    ByteString const& text() const { return m_text; }
    void set_text(ByteString text) { *this = TextField { move(text) }; }
    bool key(PopupKey const&);
    void draw(bwin_t&, Gfx::IntRect) const;

private:
    void replace_selection(StringView);

    ByteString m_text;
    size_t m_caret { 0 };
    bool m_all_selected { false };
};

// Rows of the same height in a box, more of them than fit: which are shown, the scroll bar, the one marked.
struct Rows {
    Gfx::IntRect box;
    int row_height { 24 };
    int count { 0 };
    int first { 0 };
    int marked { -1 };
    bool dragging_bar { false };

    int fitting() const { return max(1, box.height() / row_height); }
    void scroll_to(int row);
    void show(int row);
    int row_at(Gfx::IntPoint) const;
    Gfx::IntRect row_rect(int row) const;
    bool on_bar(Gfx::IntPoint) const;
    void drag_bar(int y);
    void draw_bar(bwin_t&) const;
};

class MessagePopup final : public PagePopup {
public:
    enum class Kind {
        Alert,
        Confirm,
        Prompt,
    };
    struct Answer {
        bool accepted { false };
        ByteString text;
        bool no_more { false };
    };

    MessagePopup(Kind, ByteString title, ByteString message, ByteString prompt_text, bool offer_no_more, Function<void(Answer)>);
    void set_labels(char const* accept, char const* refuse);
    void set_prompt_text(ByteString text) { m_field.set_text(move(text)); }
    void accept() { m_answer.accepted = true; }
    bool is_question_with(void const* tag) const { return m_tag && m_tag == tag; }
    void set_tag(void const* tag) { m_tag = tag; }

    virtual void draw(bwin_t&, Gfx::IntRect page) override;
    virtual Is mouse_down(Gfx::IntPoint, bool ctrl, bool shift) override;
    virtual void wheel(int notches) override;
    virtual Is key(PopupKey const&) override;
    virtual bool is_message() const override { return true; }
    virtual void answer() override;

private:
    Kind m_kind;
    ByteString m_title;
    ByteString m_message;
    TextField m_field;
    bool m_offer_no_more { false };
    Function<void(Answer)> m_on_answer;
    Answer m_answer;
    char const* m_accept_label { "OK" };
    char const* m_refuse_label { "Cancel" };
    void const* m_tag { nullptr };

    // (as last drawn)
    Vector<ByteString> m_lines;
    int m_lines_width { 0 };
    int m_first_line { 0 };
    int m_lines_shown { 1 };
    Gfx::IntRect m_accept_button;
    Gfx::IntRect m_refuse_button;
    Gfx::IntRect m_no_more_button;
};

class SelectPopup final : public PagePopup {
public:
    // `at`: where the list goes, in the page; `width`: at least.
    SelectPopup(Gfx::IntPoint at, int width, Vector<Web::HTML::SelectItem> const&, Function<void(Optional<u32>)>);

    virtual void draw(bwin_t&, Gfx::IntRect page) override;
    virtual Is mouse_down(Gfx::IntPoint, bool ctrl, bool shift) override;
    virtual void mouse_move(Gfx::IntPoint, bool held) override;
    virtual void wheel(int notches) override;
    virtual Is key(PopupKey const&) override;
    virtual void answer() override;

private:
    struct Row {
        enum class Kind {
            Option,
            Group,
            Line,
        } kind;
        ByteString label;
        u32 id { 0 };
        bool disabled { false };
        bool in_group { false };
        bool selected { false };
    };
    bool can_choose(int row) const { return row >= 0 && row < static_cast<int>(m_items.size()) && m_items[row].kind == Row::Kind::Option && !m_items[row].disabled; }
    void step(int by);

    Gfx::IntPoint m_at;
    int m_width { 0 };
    Vector<Row> m_items;
    Rows m_rows;
    bool m_placed { false };
    Optional<u32> m_choice;
    Function<void(Optional<u32>)> m_on_answer;
};

class FilePopup final : public PagePopup {
public:
    FilePopup(Web::HTML::FileFilter const&, bool several, Function<void(Vector<ByteString>)>);

    virtual void draw(bwin_t&, Gfx::IntRect page) override;
    virtual Is mouse_down(Gfx::IntPoint, bool ctrl, bool shift) override;
    virtual void mouse_move(Gfx::IntPoint, bool held) override;
    virtual void wheel(int notches) override;
    virtual Is key(PopupKey const&) override;
    virtual void answer() override;

private:
    struct Entry {
        ByteString name;
        bool is_folder { false };
        bool chosen { false };
        Optional<i64> size;
    };
    struct Place {
        char const* label;
        ByteString path;
    };

    void open_folder(ByteString path);
    void go_up();
    ByteString path_of(Entry const&) const;
    bool wanted(StringView name) const;
    // (a folder opens; files are the answer)
    Is open_marked();
    size_t chosen_count() const;
    void choose_only(int row);

    bool m_several { false };
    Vector<ByteString> m_extensions;
    bool m_all_files { false };
    Vector<Place> m_places;
    ByteString m_folder;
    ByteString m_problem;
    Vector<Entry> m_entries;
    Rows m_rows;
    int m_anchor { -1 };
    i64 m_last_click_ms { 0 };
    int m_last_click_row { -1 };
    ByteString m_typed;
    i64 m_typed_ms { 0 };
    bool m_accepted { false };
    Function<void(Vector<ByteString>)> m_on_answer;

    // (as last drawn)
    Vector<Gfx::IntRect> m_place_rects;
    Gfx::IntRect m_up_button;
    Gfx::IntRect m_filter_button;
    Gfx::IntRect m_open_button;
    Gfx::IntRect m_cancel_button;
};

class ColorPopup final : public PagePopup {
public:
    ColorPopup(Gfx::Color current, Function<void(Optional<Gfx::Color>)>);

    virtual void draw(bwin_t&, Gfx::IntRect page) override;
    virtual Is mouse_down(Gfx::IntPoint, bool ctrl, bool shift) override;
    virtual Is key(PopupKey const&) override;
    virtual void answer() override;

private:
    Optional<Gfx::Color> typed_color() const;

    TextField m_field;
    bool m_accepted { false };
    Function<void(Optional<Gfx::Color>)> m_on_answer;

    // (as last drawn)
    Gfx::IntRect m_swatches;
    Gfx::IntRect m_accept_button;
    Gfx::IntRect m_refuse_button;
};

}
