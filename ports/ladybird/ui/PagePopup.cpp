/*
 * What a page asks the person at the computer, drawn over the page in its tab.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "PagePopup.h"

#include <AK/CharacterTypes.h>
#include <AK/LexicalPath.h>
#include <AK/QuickSort.h>
#include <AK/StringBuilder.h>
#include <AK/Time.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

namespace Banana {

static constexpr unsigned panel_color = 0xFFFFFFu;
static constexpr unsigned side_color = 0xF1F1F4u;
static constexpr unsigned line_color = 0xB8B8C0u;
static constexpr unsigned shadow_color = 0x9A9AA4u;
static constexpr unsigned text_color = 0x1D232Cu;
static constexpr unsigned dim_text_color = 0x808890u;
static constexpr unsigned accent_color = 0x3A7BD5u;
static constexpr unsigned button_color = 0xE8E8ECu;
static constexpr unsigned marked_color = 0xB8D4F8u;
static constexpr unsigned folder_color = 0xE0A030u;

static constexpr int text_size = 14;
static constexpr int small_text_size = 13;
static constexpr int button_height = 26;

// ── drawing ───────────────────────────────────────────────────────────

static int width_of(ByteString const& text, int size = text_size, int font = BANANA_FONT_SANS)
{
    return banana_font_width(font, size, text.characters());
}

static void write(bwin_t& window, int x, int y, ByteString const& text, unsigned color, int size = text_size, int font = BANANA_FONT_SANS)
{
    bwin_font(&window, x, y, font, size, text.characters(), color);
}

static size_t character_before(ByteString const& text, size_t at)
{
    if (at == 0)
        return 0;
    --at;
    while (at > 0 && (static_cast<u8>(text[at]) & 0xC0) == 0x80)
        --at;
    return at;
}

static size_t character_after(ByteString const& text, size_t at)
{
    if (at >= text.length())
        return text.length();
    ++at;
    while (at < text.length() && (static_cast<u8>(text[at]) & 0xC0) == 0x80)
        ++at;
    return at;
}

// (cut with "..." at the end when it is wider than `room`)
static ByteString fitted(ByteString text, int room, int size = text_size)
{
    if (width_of(text, size) <= room)
        return text;
    while (!text.is_empty()) {
        text = text.substring(0, character_before(text, text.length()));
        auto cut = ByteString::formatted("{}...", text);
        if (width_of(cut, size) <= room)
            return cut;
    }
    return text;
}

// (a path keeps its end: that is the folder one is in)
static ByteString fitted_path(ByteString path, int room)
{
    if (width_of(path) <= room)
        return path;
    while (!path.is_empty()) {
        path = path.substring(character_after(path, 0));
        auto cut = ByteString::formatted("...{}", path);
        if (width_of(cut) <= room)
            return cut;
    }
    return path;
}

static void draw_panel(bwin_t& window, Gfx::IntRect rect)
{
    bwin_fill_rect(&window, rect.x() + 3, rect.y() + 3, rect.width(), rect.height(), shadow_color);
    bwin_fill_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), panel_color);
    bwin_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), line_color);
}

static int button_width(ByteString const& label)
{
    return max(76, width_of(label) + 28);
}

static void draw_button(bwin_t& window, Gfx::IntRect rect, ByteString const& label, bool main, bool enabled = true)
{
    auto background = main && enabled ? accent_color : button_color;
    bwin_fill_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), background);
    bwin_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), main && enabled ? accent_color : line_color);
    write(window, rect.x() + (rect.width() - width_of(label)) / 2, rect.y() + (rect.height() - text_size) / 2 - 1, label,
        !enabled ? dim_text_color : main ? 0xFFFFFFu : text_color);
}

// (lines no wider than `room`: at the text's own line ends, else between words, else inside a word too long)
static Vector<ByteString> wrapped(ByteString const& text, int room)
{
    Vector<ByteString> lines;
    for (auto paragraph_view : text.view().split_view('\n', SplitBehavior::KeepEmpty)) {
        ByteString line;
        for (auto word_view : paragraph_view.split_view(' ', SplitBehavior::KeepEmpty)) {
            ByteString word { word_view };
            auto longer = line.is_empty() ? word : ByteString::formatted("{} {}", line, word);
            if (width_of(longer) <= room) {
                line = longer;
                continue;
            }
            if (!line.is_empty())
                lines.append(line);
            while (width_of(word) > room) {
                size_t end = 0;
                int width = 0;
                while (end < word.length()) {
                    auto next = character_after(word, end);
                    width += width_of(word.substring(end, next - end));
                    if (width > room && end > 0)
                        break;
                    end = next;
                }
                if (end >= word.length())
                    break;
                lines.append(word.substring(0, end));
                word = word.substring(end);
            }
            line = word;
        }
        lines.append(line);
    }
    return lines;
}

// ── a line of text being typed ────────────────────────────────────────

void TextField::replace_selection(StringView inserted)
{
    if (m_all_selected) {
        m_text = {};
        m_caret = 0;
        m_all_selected = false;
    }
    StringBuilder builder;
    builder.append(m_text.substring_view(0, m_caret));
    builder.append(inserted);
    builder.append(m_text.substring_view(m_caret));
    m_text = builder.to_byte_string();
    m_caret += inserted.length();
}

bool TextField::key(PopupKey const& key)
{
    auto is_letter = [&](char letter) { return key.ctrl && to_ascii_lowercase(static_cast<u32>(key.key)) == static_cast<u32>(letter); };
    if (is_letter('a')) {
        m_all_selected = !m_text.is_empty();
        m_caret = m_text.length();
        return true;
    }
    if (is_letter('c') || is_letter('x')) {
        if (!m_text.is_empty())
            banana_copy(m_text.characters());
        if (is_letter('x')) {
            m_all_selected = true;
            replace_selection({});
        }
        return true;
    }
    if (is_letter('v')) {
        if (auto const* text = banana_paste()) {
            StringView pasted { text, strlen(text) };
            // (one line)
            if (auto end = pasted.find_any_of("\r\n"sv); end.has_value())
                pasted = pasted.substring_view(0, *end);
            replace_selection(pasted);
        }
        return true;
    }
    switch (key.key) {
    case BANANA_KEY_LEFT:
        m_caret = m_all_selected ? 0 : character_before(m_text, m_caret);
        m_all_selected = false;
        return true;
    case BANANA_KEY_RIGHT:
        m_caret = m_all_selected ? m_text.length() : character_after(m_text, m_caret);
        m_all_selected = false;
        return true;
    case BANANA_KEY_HOME:
        m_caret = 0;
        m_all_selected = false;
        return true;
    case BANANA_KEY_END:
        m_caret = m_text.length();
        m_all_selected = false;
        return true;
    case 8:
        if (!m_all_selected && m_caret > 0) {
            auto from = character_before(m_text, m_caret);
            m_text = ByteString::formatted("{}{}", m_text.substring_view(0, from), m_text.substring_view(m_caret));
            m_caret = from;
        } else if (m_all_selected) {
            replace_selection({});
        }
        return true;
    case BANANA_KEY_DELETE:
        if (!m_all_selected)
            m_text = ByteString::formatted("{}{}", m_text.substring_view(0, m_caret), m_text.substring_view(character_after(m_text, m_caret)));
        else
            replace_selection({});
        return true;
    default:
        break;
    }
    if (key.code_point == 0 || key.ctrl)
        return false;
    StringBuilder character;
    character.append_code_point(key.code_point);
    replace_selection(character.string_view());
    return true;
}

void TextField::draw(bwin_t& window, Gfx::IntRect rect) const
{
    bwin_fill_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), 0xFFFFFFu);
    bwin_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), accent_color);
    int room = rect.width() - 16;
    // (a long text: the part that ends at the caret)
    size_t first = 0;
    while (first < m_caret && width_of(m_text.substring(first, m_caret - first)) > room)
        first = character_after(m_text, first);
    size_t end = m_text.length();
    while (end > m_caret && width_of(m_text.substring(first, end - first)) > room)
        end = character_before(m_text, end);
    auto shown = m_text.substring(first, end - first);
    int text_y = rect.y() + (rect.height() - text_size) / 2 - 1;
    if (m_all_selected)
        bwin_fill_rect(&window, rect.x() + 8, rect.y() + 4, width_of(shown), rect.height() - 8, marked_color);
    write(window, rect.x() + 8, text_y, shown, text_color);
    if (!m_all_selected)
        bwin_fill_rect(&window, rect.x() + 8 + width_of(m_text.substring(first, m_caret - first)), rect.y() + 4, 1, rect.height() - 8, text_color);
}

// ── rows with a scroll bar ────────────────────────────────────────────

static constexpr int bar_width = 12;

void Rows::scroll_to(int row)
{
    first = clamp(row, 0, max(0, count - fitting()));
}

void Rows::show(int row)
{
    if (row < 0)
        return;
    if (row < first)
        scroll_to(row);
    else if (row >= first + fitting())
        scroll_to(row - fitting() + 1);
}

Gfx::IntRect Rows::row_rect(int row) const
{
    int width = box.width() - (count > fitting() ? bar_width : 0);
    return { box.x(), box.y() + (row - first) * row_height, width, row_height };
}

int Rows::row_at(Gfx::IntPoint point) const
{
    if (!box.contains(point) || on_bar(point))
        return -1;
    int row = first + (point.y() - box.y()) / row_height;
    return row < count && row < first + fitting() ? row : -1;
}

bool Rows::on_bar(Gfx::IntPoint point) const
{
    return count > fitting() && box.contains(point) && point.x() >= box.right() - bar_width;
}

void Rows::drag_bar(int y)
{
    int thumb = max(18, box.height() * fitting() / max(1, count));
    int way = max(1, box.height() - thumb);
    scroll_to((y - box.y() - thumb / 2) * max(0, count - fitting()) / way);
}

void Rows::draw_bar(bwin_t& window) const
{
    if (count <= fitting())
        return;
    int thumb = max(18, box.height() * fitting() / count);
    int way = max(0, box.height() - thumb);
    int y = box.y() + way * first / max(1, count - fitting());
    bwin_fill_rect(&window, box.right() - bar_width, box.y(), bar_width, box.height(), side_color);
    bwin_fill_rect(&window, box.right() - bar_width + 3, y, bar_width - 5, thumb, dragging_bar ? accent_color : line_color);
}

// ── a message ─────────────────────────────────────────────────────────

static constexpr size_t longest_message = 4000;

MessagePopup::MessagePopup(Kind kind, ByteString title, ByteString message, ByteString prompt_text, bool offer_no_more, Function<void(Answer)> on_answer)
    : m_kind(kind)
    , m_title(move(title))
    , m_message(move(message))
    , m_field(move(prompt_text))
    , m_offer_no_more(offer_no_more)
    , m_on_answer(move(on_answer))
{
    if (m_message.length() > longest_message)
        m_message = ByteString::formatted("{}...", m_message.substring(0, character_before(m_message, longest_message)));
}

void MessagePopup::set_labels(char const* accept, char const* refuse)
{
    m_accept_label = accept;
    m_refuse_label = refuse;
}

void MessagePopup::draw(bwin_t& window, Gfx::IntRect page)
{
    static constexpr int line_height = 20;
    int width = clamp(page.width() - 24, 200, 460);
    int room = width - 32;
    if (room != m_lines_width) {
        m_lines = wrapped(m_message, room);
        m_lines_width = room;
    }
    bool prompts = m_kind == Kind::Prompt;
    int around = 16 + 24 + (prompts ? 38 : 0) + 14 + button_height + 14;
    int lines = static_cast<int>(m_lines.size());
    m_lines_shown = clamp((page.height() - 16 - around) / line_height, 1, max(1, lines));
    m_first_line = clamp(m_first_line, 0, max(0, lines - m_lines_shown));
    int height = around + m_lines_shown * line_height;
    Gfx::IntRect panel { page.x() + (page.width() - width) / 2, page.y() + min(48, max(4, (page.height() - height) / 2)), width, height };
    draw_panel(window, panel);

    int y = panel.y() + 14;
    write(window, panel.x() + 16, y, fitted(m_title, room), dim_text_color, small_text_size);
    y += 24;
    for (int i = 0; i < m_lines_shown && m_first_line + i < lines; ++i)
        write(window, panel.x() + 16, y + i * line_height, m_lines[m_first_line + i], text_color);
    if (lines > m_lines_shown) {
        // (more than fits: the wheel and the arrows turn it)
        int thumb = max(14, m_lines_shown * line_height * m_lines_shown / lines);
        int at = (m_lines_shown * line_height - thumb) * m_first_line / max(1, lines - m_lines_shown);
        bwin_fill_rect(&window, panel.right() - 10, y + at, 5, thumb, line_color);
    }
    y += m_lines_shown * line_height;
    if (prompts) {
        m_field.draw(window, { panel.x() + 16, y + 8, room, 28 });
        y += 38;
    }
    y += 14;
    int right = panel.right() - 16;
    ByteString accept { m_accept_label };
    ByteString refuse { m_refuse_label };
    m_accept_button = { right - button_width(accept), y, button_width(accept), button_height };
    draw_button(window, m_accept_button, accept, true);
    m_refuse_button = {};
    if (m_kind != Kind::Alert) {
        m_refuse_button = { m_accept_button.x() - 8 - button_width(refuse), y, button_width(refuse), button_height };
        draw_button(window, m_refuse_button, refuse, false);
    }
    m_no_more_button = {};
    if (m_offer_no_more) {
        ByteString label { "No more messages" };
        m_no_more_button = { panel.x() + 16, y, button_width(label), button_height };
        if (m_no_more_button.right() < (m_kind == Kind::Alert ? m_accept_button.x() : m_refuse_button.x()))
            draw_button(window, m_no_more_button, label, false);
        else
            m_no_more_button = {};
    }
}

PagePopup::Is MessagePopup::mouse_down(Gfx::IntPoint point, bool, bool)
{
    if (m_accept_button.contains(point)) {
        m_answer.accepted = true;
        return Is::Over;
    }
    if (m_no_more_button.contains(point)) {
        m_answer.no_more = true;
        return Is::Over;
    }
    return m_refuse_button.contains(point) ? Is::Over : Is::Open;
}

void MessagePopup::wheel(int notches)
{
    m_first_line = clamp(m_first_line + notches * 2, 0, max(0, static_cast<int>(m_lines.size()) - m_lines_shown));
}

PagePopup::Is MessagePopup::key(PopupKey const& key)
{
    if (key.key == '\n' || key.key == '\r') {
        m_answer.accepted = true;
        return Is::Over;
    }
    if (key.key == 27)
        return Is::Over;
    if (key.key == BANANA_KEY_UP || key.key == BANANA_KEY_DOWN)
        wheel(key.key == BANANA_KEY_UP ? -1 : 1);
    else if (m_kind == Kind::Prompt)
        m_field.key(key);
    return Is::Open;
}

void MessagePopup::answer()
{
    m_answer.text = m_field.text();
    m_on_answer(move(m_answer));
}

// ── the list of a <select> ────────────────────────────────────────────

SelectPopup::SelectPopup(Gfx::IntPoint at, int width, Vector<Web::HTML::SelectItem> const& items, Function<void(Optional<u32>)> on_answer)
    : m_at(at)
    , m_width(width)
    , m_on_answer(move(on_answer))
{
    auto add_option = [&](Web::HTML::SelectItemOption const& option, bool in_group) {
        if (option.selected)
            m_rows.marked = static_cast<int>(m_items.size());
        m_items.append({ Row::Kind::Option, option.label.to_utf8().to_byte_string(), option.id, option.disabled, in_group, option.selected });
    };
    for (auto const& item : items) {
        item.visit(
            [&](Web::HTML::SelectItemOption const& option) { add_option(option, false); },
            [&](Web::HTML::SelectItemOptionGroup const& group) {
                m_items.append({ Row::Kind::Group, group.label.to_utf8().to_byte_string() });
                for (auto const& option : group.items)
                    add_option(option, true);
            },
            [&](Web::HTML::SelectItemSeparator const&) { m_items.append({ Row::Kind::Line, {} }); });
    }
    m_rows.count = static_cast<int>(m_items.size());
    // (wide enough for the options; of a very long list, the first few hundred)
    for (size_t i = 0; i < min(m_items.size(), static_cast<size_t>(400)); ++i)
        m_width = max(m_width, width_of(m_items[i].label) + (m_items[i].in_group ? 44 : 32) + bar_width);
}

void SelectPopup::draw(bwin_t& window, Gfx::IntRect page)
{
    int width = clamp(m_width, 60, max(60, page.width() - 8));
    int rows = clamp(m_rows.count, 1, 16);
    int below = page.height() - m_at.y() - 6;
    int fit = max(1, below / m_rows.row_height);
    int y = m_at.y();
    if (rows > fit && fit < 5) {
        // (no room below: as low as the page goes)
        rows = min(rows, max(1, (page.height() - 8) / m_rows.row_height));
        y = max(2, page.height() - 4 - rows * m_rows.row_height);
    } else {
        rows = min(rows, fit);
    }
    int x = clamp(m_at.x(), 2, max(2, page.width() - width - 4));
    m_rows.box = { page.x() + x, page.y() + y, width, rows * m_rows.row_height };
    draw_panel(window, m_rows.box.inflated(2, 2));
    if (!m_placed) {
        m_placed = true;
        if (m_rows.marked >= 0)
            m_rows.scroll_to(m_rows.marked - rows / 2);
    }
    m_rows.scroll_to(m_rows.first);
    for (int i = m_rows.first; i < m_rows.count && i < m_rows.first + m_rows.fitting(); ++i) {
        auto const& item = m_items[i];
        auto rect = m_rows.row_rect(i);
        if (item.kind == Row::Kind::Line) {
            bwin_fill_rect(&window, rect.x() + 8, rect.y() + rect.height() / 2, rect.width() - 16, 1, line_color);
            continue;
        }
        if (i == m_rows.marked)
            bwin_fill_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), marked_color);
        int text_x = rect.x() + (item.in_group ? 24 : 12);
        bool strong = item.kind == Row::Kind::Group;
        write(window, text_x, rect.y() + (rect.height() - text_size) / 2 - 1, fitted(item.label, rect.right() - 6 - text_x),
            item.disabled ? dim_text_color : text_color, text_size, strong ? BANANA_FONT_SANS_BOLD : BANANA_FONT_SANS);
    }
    m_rows.draw_bar(window);
}

PagePopup::Is SelectPopup::mouse_down(Gfx::IntPoint point, bool, bool)
{
    if (m_rows.on_bar(point)) {
        m_rows.dragging_bar = true;
        m_rows.drag_bar(point.y());
        return Is::Open;
    }
    // (anywhere else: nothing chosen)
    if (!m_rows.box.contains(point))
        return Is::Over;
    int row = m_rows.row_at(point);
    if (!can_choose(row))
        return Is::Open;
    m_choice = m_items[row].id;
    return Is::Over;
}

void SelectPopup::mouse_move(Gfx::IntPoint point, bool held)
{
    if (m_rows.dragging_bar && held) {
        m_rows.drag_bar(point.y());
        return;
    }
    m_rows.dragging_bar = false;
    if (int row = m_rows.row_at(point); can_choose(row))
        m_rows.marked = row;
}

void SelectPopup::wheel(int notches)
{
    m_rows.scroll_to(m_rows.first + notches * 3);
}

void SelectPopup::step(int by)
{
    int row = m_rows.marked;
    if (row < 0)
        row = by > 0 ? -1 : m_rows.count;
    for (int left = abs(by), direction = by > 0 ? 1 : -1; left > 0;) {
        int next = row + direction;
        while (next >= 0 && next < m_rows.count && !can_choose(next))
            next += direction;
        if (next < 0 || next >= m_rows.count)
            break;
        row = next;
        --left;
    }
    if (can_choose(row))
        m_rows.marked = row;
    m_rows.show(m_rows.marked);
}

PagePopup::Is SelectPopup::key(PopupKey const& key)
{
    switch (key.key) {
    case 27:
    case 9:
        return Is::Over;
    case '\n':
    case '\r':
        if (can_choose(m_rows.marked))
            m_choice = m_items[m_rows.marked].id;
        return Is::Over;
    case BANANA_KEY_UP:
        step(-1);
        return Is::Open;
    case BANANA_KEY_DOWN:
        step(1);
        return Is::Open;
    case BANANA_KEY_PGUP:
        step(-m_rows.fitting());
        return Is::Open;
    case BANANA_KEY_PGDN:
        step(m_rows.fitting());
        return Is::Open;
    case BANANA_KEY_HOME:
        step(-m_rows.count);
        return Is::Open;
    case BANANA_KEY_END:
        step(m_rows.count);
        return Is::Open;
    default:
        break;
    }
    if (key.code_point == 0 || key.ctrl)
        return Is::Open;
    // (a letter: the next option that begins with it)
    StringBuilder typed;
    typed.append_code_point(key.code_point);
    for (int i = 1; i <= m_rows.count; ++i) {
        int row = (max(m_rows.marked, 0) + i) % m_rows.count;
        if (can_choose(row) && m_items[row].label.starts_with(typed.string_view(), CaseSensitivity::CaseInsensitive)) {
            m_rows.marked = row;
            m_rows.show(row);
            break;
        }
    }
    return Is::Open;
}

void SelectPopup::answer()
{
    m_on_answer(m_choice);
}

// ── files to send ─────────────────────────────────────────────────────

struct FileKind {
    char const* extension;
    char const* mime_type;
};
static constexpr FileKind file_kinds[] = {
    { "png", "image/png" }, { "jpg", "image/jpeg" }, { "jpeg", "image/jpeg" }, { "gif", "image/gif" }, { "webp", "image/webp" },
    { "bmp", "image/bmp" }, { "svg", "image/svg+xml" }, { "ico", "image/x-icon" }, { "avif", "image/avif" }, { "tif", "image/tiff" },
    { "tiff", "image/tiff" }, { "jxl", "image/jxl" }, { "heic", "image/heic" },
    { "mp3", "audio/mpeg" }, { "wav", "audio/wav" }, { "wav", "audio/x-wav" }, { "ogg", "audio/ogg" }, { "oga", "audio/ogg" }, { "opus", "audio/ogg" },
    { "flac", "audio/flac" }, { "m4a", "audio/mp4" }, { "aac", "audio/aac" }, { "weba", "audio/webm" }, { "mid", "audio/midi" },
    { "mp4", "video/mp4" }, { "m4v", "video/mp4" }, { "webm", "video/webm" }, { "mkv", "video/x-matroska" }, { "mov", "video/quicktime" },
    { "avi", "video/x-msvideo" }, { "ogv", "video/ogg" }, { "mpg", "video/mpeg" }, { "mpeg", "video/mpeg" },
    { "txt", "text/plain" }, { "log", "text/plain" }, { "csv", "text/csv" }, { "htm", "text/html" }, { "html", "text/html" }, { "css", "text/css" },
    { "md", "text/markdown" }, { "js", "text/javascript" }, { "json", "application/json" }, { "xml", "application/xml" }, { "xml", "text/xml" },
    { "pdf", "application/pdf" }, { "rtf", "application/rtf" }, { "zip", "application/zip" }, { "zip", "application/x-zip-compressed" },
    { "gz", "application/gzip" }, { "tar", "application/x-tar" }, { "7z", "application/x-7z-compressed" },
    { "doc", "application/msword" }, { "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document" },
    { "xls", "application/vnd.ms-excel" }, { "xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet" },
    { "ppt", "application/vnd.ms-powerpoint" }, { "pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation" },
    { "odt", "application/vnd.oasis.opendocument.text" }, { "ods", "application/vnd.oasis.opendocument.spreadsheet" },
    { "odp", "application/vnd.oasis.opendocument.presentation" },
};

// (where the last files came from: the next choice begins there)
static ByteString s_last_folder;

static i64 now_ms()
{
    return MonotonicTime::now_coarse().milliseconds();
}

static ByteString size_text(i64 size)
{
    if (size < 1000)
        return ByteString::formatted("{} B", size);
    if (size < 1000 * 1000)
        return ByteString::formatted("{} KB", (size + 999) / 1000);
    if (size < 1000ll * 1000 * 1000)
        return ByteString::formatted("{}.{} MB", size / 1000000, size / 100000 % 10);
    return ByteString::formatted("{}.{} GB", size / 1000000000, size / 100000000 % 10);
}

FilePopup::FilePopup(Web::HTML::FileFilter const& filter, bool several, Function<void(Vector<ByteString>)> on_answer)
    : m_several(several)
    , m_on_answer(move(on_answer))
{
    bool anything = filter.filters.is_empty();
    auto add_kinds = [&](StringView wanted, bool begins) {
        bool found = false;
        for (auto const& kind : file_kinds) {
            StringView mime_type { kind.mime_type, strlen(kind.mime_type) };
            if (begins ? mime_type.starts_with(wanted) : mime_type.equals_ignoring_ascii_case(wanted)) {
                m_extensions.append(kind.extension);
                found = true;
            }
        }
        // (a type not known here: every file is shown)
        if (!found)
            anything = true;
    };
    for (auto const& wanted : filter.filters) {
        wanted.visit(
            [&](Web::HTML::FileFilter::FileType type) {
                add_kinds(type == Web::HTML::FileFilter::FileType::Audio ? "audio/"sv : type == Web::HTML::FileFilter::FileType::Image ? "image/"sv : "video/"sv, true);
            },
            [&](Web::HTML::FileFilter::MimeType const& type) { add_kinds(type.value.to_utf8().to_byte_string(), false); },
            [&](Web::HTML::FileFilter::Extension const& extension) { m_extensions.append(extension.value.to_utf8().to_byte_string().trim("."sv, TrimMode::Left)); });
    }
    if (anything)
        m_extensions.clear();

    auto const* home = getenv("HOME");
    ByteString home_folder { home && home[0] == '/' ? home : "/" };
    auto add_place = [&](char const* label, ByteString path) {
        struct stat status {};
        if (stat(path.characters(), &status) == 0 && S_ISDIR(status.st_mode))
            m_places.append({ label, move(path) });
    };
    add_place("Home", home_folder);
    for (auto const* name : { "Documents", "Pictures", "Downloads", "Music", "Videos" })
        add_place(name, ByteString::formatted("{}/{}", home_folder, name));
    add_place("USB", "/mnt");
    add_place("Computer", "/");
    open_folder(s_last_folder.is_empty() ? home_folder : s_last_folder);
}

bool FilePopup::wanted(StringView name) const
{
    if (m_all_files || m_extensions.is_empty())
        return true;
    for (auto const& extension : m_extensions) {
        if (name.length() > extension.length() + 1 && name[name.length() - extension.length() - 1] == '.'
            && name.ends_with(extension, CaseSensitivity::CaseInsensitive))
            return true;
    }
    return false;
}

ByteString FilePopup::path_of(Entry const& entry) const
{
    return m_folder == "/" ? ByteString::formatted("/{}", entry.name) : ByteString::formatted("{}/{}", m_folder, entry.name);
}

void FilePopup::open_folder(ByteString path)
{
    m_folder = move(path);
    m_entries.clear();
    m_problem = {};
    m_typed = {};
    m_last_click_row = -1;
    if (auto* folder = opendir(m_folder.characters())) {
        while (auto const* item = readdir(folder)) {
            StringView name { item->d_name, strlen(item->d_name) };
            if (name.starts_with('.'))
                continue;
            Entry entry;
            entry.name = name;
            if (item->d_type == DT_DIR) {
                entry.is_folder = true;
            } else if (item->d_type != DT_REG) {
                // (a link, or a file system that does not say)
                struct stat status {};
                if (stat(path_of(entry).characters(), &status) != 0 || (!S_ISDIR(status.st_mode) && !S_ISREG(status.st_mode)))
                    continue;
                entry.is_folder = S_ISDIR(status.st_mode);
            }
            if (entry.is_folder || wanted(name))
                m_entries.append(move(entry));
        }
        closedir(folder);
    } else {
        m_problem = ByteString::formatted("This folder cannot be read: {}", StringView { strerror(errno), strlen(strerror(errno)) });
    }
    quick_sort(m_entries, [](auto const& a, auto const& b) {
        if (a.is_folder != b.is_folder)
            return a.is_folder;
        int order = strcasecmp(a.name.characters(), b.name.characters());
        return order != 0 ? order < 0 : a.name < b.name;
    });
    m_rows.count = static_cast<int>(m_entries.size());
    m_rows.first = 0;
    m_rows.marked = m_entries.is_empty() ? -1 : 0;
    m_anchor = m_rows.marked;
}

void FilePopup::go_up()
{
    if (m_folder == "/")
        return;
    auto from = LexicalPath::basename(m_folder);
    open_folder(LexicalPath::dirname(m_folder));
    // (the folder one comes from stays marked)
    for (size_t i = 0; i < m_entries.size(); ++i) {
        if (m_entries[i].is_folder && m_entries[i].name == from) {
            m_rows.marked = static_cast<int>(i);
            m_rows.show(m_rows.marked);
        }
    }
}

size_t FilePopup::chosen_count() const
{
    size_t count = 0;
    for (auto const& entry : m_entries)
        count += entry.chosen ? 1 : 0;
    return count;
}

void FilePopup::choose_only(int row)
{
    for (size_t i = 0; i < m_entries.size(); ++i)
        m_entries[i].chosen = static_cast<int>(i) == row && !m_entries[i].is_folder;
    m_rows.marked = m_anchor = row;
}

PagePopup::Is FilePopup::open_marked()
{
    if (chosen_count() == 0) {
        if (m_rows.marked < 0 || m_rows.marked >= m_rows.count)
            return Is::Open;
        auto& entry = m_entries[m_rows.marked];
        if (entry.is_folder) {
            open_folder(path_of(entry));
            return Is::Open;
        }
        entry.chosen = true;
    }
    m_accepted = true;
    return Is::Over;
}

void FilePopup::draw(bwin_t& window, Gfx::IntRect page)
{
    int width = clamp(page.width() - 16, 220, 680);
    int height = clamp(page.height() - 12, 130, 460);
    Gfx::IntRect panel { page.x() + (page.width() - width) / 2, page.y() + max(4, min(40, (page.height() - height) / 2)), width, height };
    draw_panel(window, panel);

    write(window, panel.x() + 14, panel.y() + 10, m_several ? "Choose files to send" : "Choose a file to send", text_color, text_size, BANANA_FONT_SANS_BOLD);

    // the places at the left, when there is room
    m_place_rects.clear();
    int side = width >= 420 ? 116 : 0;
    int top = panel.y() + 34;
    int bottom = panel.bottom() - button_height - 18;
    if (side > 0) {
        bwin_fill_rect(&window, panel.x() + 1, top, side, bottom - top, side_color);
        for (auto const& place : m_places) {
            Gfx::IntRect rect { panel.x() + 1, top + 4 + static_cast<int>(m_place_rects.size()) * 26, side, 26 };
            if (rect.bottom() > bottom)
                break;
            if (place.path == m_folder)
                bwin_fill_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), marked_color);
            write(window, rect.x() + 14, rect.y() + 5, place.label, text_color);
            m_place_rects.append(rect);
        }
    }

    // the folder's path, and the way up
    int x = panel.x() + side + 10;
    int room = panel.right() - 12 - x;
    m_up_button = { x, top, 44, 24 };
    draw_button(window, m_up_button, "Up", false, m_folder != "/");
    write(window, x + 54, top + 4, fitted_path(m_folder, room - 54), text_color);

    // what is in it
    m_rows.box = { x, top + 30, room, max(m_rows.row_height, (bottom - top - 34) / m_rows.row_height * m_rows.row_height) };
    m_rows.scroll_to(m_rows.first);
    bwin_rect(&window, m_rows.box.x() - 1, m_rows.box.y() - 1, m_rows.box.width() + 2, m_rows.box.height() + 2, line_color);
    if (m_entries.is_empty())
        write(window, x + 10, m_rows.box.y() + 5, fitted(!m_problem.is_empty() ? m_problem : m_extensions.is_empty() || m_all_files ? "This folder is empty." : "No file of the kind the page asks for.", room - 20), dim_text_color);
    for (int i = m_rows.first; i < m_rows.count && i < m_rows.first + m_rows.fitting(); ++i) {
        auto& entry = m_entries[i];
        auto rect = m_rows.row_rect(i);
        if (entry.chosen || (i == m_rows.marked && chosen_count() == 0))
            bwin_fill_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), marked_color);
        if (i == m_rows.marked)
            bwin_rect(&window, rect.x(), rect.y(), rect.width(), rect.height(), accent_color);
        int icon_y = rect.y() + 6;
        if (entry.is_folder) {
            bwin_fill_rect(&window, rect.x() + 8, icon_y, 7, 3, folder_color);
            bwin_fill_rect(&window, rect.x() + 8, icon_y + 2, 16, 10, folder_color);
        } else {
            bwin_fill_rect(&window, rect.x() + 11, icon_y - 1, 10, 13, 0xFFFFFFu);
            bwin_rect(&window, rect.x() + 11, icon_y - 1, 10, 13, dim_text_color);
        }
        int text_y = rect.y() + (rect.height() - text_size) / 2 - 1;
        int right = rect.right() - 8;
        if (!entry.is_folder) {
            if (!entry.size.has_value()) {
                struct stat status {};
                entry.size = stat(path_of(entry).characters(), &status) == 0 ? static_cast<i64>(status.st_size) : -1;
            }
            if (*entry.size >= 0) {
                auto size = size_text(*entry.size);
                right -= width_of(size, small_text_size);
                write(window, right, text_y, size, dim_text_color, small_text_size);
                right -= 10;
            }
        }
        write(window, rect.x() + 32, text_y, fitted(entry.name, right - rect.x() - 32), text_color);
    }
    m_rows.draw_bar(window);

    // the buttons
    int y = panel.bottom() - button_height - 10;
    auto count = chosen_count();
    ByteString open = count > 1 ? ByteString::formatted("Send {} files", count) : ByteString { "Send" };
    bool folder_marked = count == 0 && m_rows.marked >= 0 && m_rows.marked < m_rows.count && m_entries[m_rows.marked].is_folder;
    if (folder_marked)
        open = "Open";
    m_open_button = { panel.right() - 14 - button_width(open), y, button_width(open), button_height };
    draw_button(window, m_open_button, open, true, count > 0 || (m_rows.marked >= 0 && m_rows.count > 0));
    ByteString cancel { "Cancel" };
    m_cancel_button = { m_open_button.x() - 8 - button_width(cancel), y, button_width(cancel), button_height };
    draw_button(window, m_cancel_button, cancel, false);
    m_filter_button = {};
    if (!m_extensions.is_empty()) {
        ByteString label { m_all_files ? "Only the page's kind" : "All files" };
        if (Gfx::IntRect rect { panel.x() + 14, y, button_width(label), button_height }; rect.right() < m_cancel_button.x() - 4) {
            m_filter_button = rect;
            draw_button(window, rect, label, false);
        }
    }
}

PagePopup::Is FilePopup::mouse_down(Gfx::IntPoint point, bool ctrl, bool shift)
{
    if (m_cancel_button.contains(point))
        return Is::Over;
    if (m_open_button.contains(point))
        return open_marked();
    if (m_up_button.contains(point)) {
        go_up();
        return Is::Open;
    }
    if (m_filter_button.contains(point)) {
        m_all_files = !m_all_files;
        open_folder(m_folder);
        return Is::Open;
    }
    for (size_t i = 0; i < m_place_rects.size(); ++i) {
        if (m_place_rects[i].contains(point)) {
            open_folder(m_places[i].path);
            return Is::Open;
        }
    }
    if (m_rows.on_bar(point)) {
        m_rows.dragging_bar = true;
        m_rows.drag_bar(point.y());
        return Is::Open;
    }
    int row = m_rows.row_at(point);
    if (row < 0)
        return Is::Open;

    auto now = now_ms();
    bool twice = row == m_last_click_row && now - m_last_click_ms < 500 && !ctrl && !shift;
    m_last_click_row = row;
    m_last_click_ms = now;
    if (twice) {
        choose_only(row);
        return open_marked();
    }
    if (m_several && ctrl && !m_entries[row].is_folder) {
        m_entries[row].chosen = !m_entries[row].chosen;
        m_rows.marked = m_anchor = row;
    } else if (m_several && shift && m_anchor >= 0) {
        for (int i = 0; i < m_rows.count; ++i)
            m_entries[i].chosen = !m_entries[i].is_folder && i >= min(m_anchor, row) && i <= max(m_anchor, row);
        m_rows.marked = row;
    } else {
        choose_only(row);
    }
    return Is::Open;
}

void FilePopup::mouse_move(Gfx::IntPoint point, bool held)
{
    if (m_rows.dragging_bar && held)
        m_rows.drag_bar(point.y());
    else
        m_rows.dragging_bar = false;
}

void FilePopup::wheel(int notches)
{
    m_rows.scroll_to(m_rows.first + notches * 3);
}

PagePopup::Is FilePopup::key(PopupKey const& key)
{
    auto go = [&](int row) {
        if (m_rows.count == 0)
            return;
        choose_only(clamp(row, 0, m_rows.count - 1));
        m_rows.show(m_rows.marked);
    };
    switch (key.key) {
    case 27:
        return Is::Over;
    case '\n':
    case '\r':
        return open_marked();
    case 8:
        go_up();
        return Is::Open;
    case BANANA_KEY_UP:
        go(m_rows.marked - 1);
        return Is::Open;
    case BANANA_KEY_DOWN:
        go(m_rows.marked + 1);
        return Is::Open;
    case BANANA_KEY_PGUP:
        go(m_rows.marked - m_rows.fitting());
        return Is::Open;
    case BANANA_KEY_PGDN:
        go(m_rows.marked + m_rows.fitting());
        return Is::Open;
    case BANANA_KEY_HOME:
        go(0);
        return Is::Open;
    case BANANA_KEY_END:
        go(m_rows.count - 1);
        return Is::Open;
    default:
        break;
    }
    if (key.ctrl && to_ascii_lowercase(static_cast<u32>(key.key)) == 'a' && m_several) {
        for (auto& entry : m_entries)
            entry.chosen = !entry.is_folder;
        return Is::Open;
    }
    if (key.code_point == 0 || key.ctrl)
        return Is::Open;
    // (letters typed in a row: the first name that begins with them)
    auto now = now_ms();
    StringBuilder typed;
    if (now - m_typed_ms < 1500)
        typed.append(m_typed);
    typed.append_code_point(key.code_point);
    m_typed = typed.to_byte_string();
    m_typed_ms = now;
    for (int i = 0; i < m_rows.count; ++i) {
        if (m_entries[i].name.view().starts_with(m_typed, CaseSensitivity::CaseInsensitive)) {
            go(i);
            break;
        }
    }
    return Is::Open;
}

void FilePopup::answer()
{
    Vector<ByteString> paths;
    if (m_accepted) {
        s_last_folder = m_folder;
        for (auto const& entry : m_entries) {
            if (entry.chosen)
                paths.append(path_of(entry));
        }
    }
    m_on_answer(move(paths));
}

// ── a colour ──────────────────────────────────────────────────────────

static constexpr int swatch_columns = 10;
static constexpr int swatch_rows = 6;
static constexpr int swatch_size = 24;

static Gfx::Color swatch(int column, int row)
{
    if (row == 0) {
        u8 gray = static_cast<u8>(column * 255 / (swatch_columns - 1));
        return { gray, gray, gray };
    }
    static constexpr u32 hues[swatch_columns] = { 0xE53935, 0xF4511E, 0xFB8C00, 0xFDD835, 0x43A047, 0x00897B, 0x00ACC1, 0x1E88E5, 0x5E35B1, 0xD81B60 };
    auto base = hues[column];
    int red = base >> 16 & 0xFF;
    int green = base >> 8 & 0xFF;
    int blue = base & 0xFF;
    // (light above, the colour itself in the middle, dark below)
    static constexpr int light[swatch_rows] = { 0, 70, 35, 0, -30, -60 };
    auto shade = [&](int part) {
        int by = light[row];
        return static_cast<u8>(by >= 0 ? part + (255 - part) * by / 100 : part * (100 + by) / 100);
    };
    return { shade(red), shade(green), shade(blue) };
}

static ByteString color_text(Gfx::Color color)
{
    return ByteString::formatted("#{:02x}{:02x}{:02x}", color.red(), color.green(), color.blue());
}

static unsigned pixel_of(Gfx::Color color)
{
    return static_cast<unsigned>(color.red()) << 16 | static_cast<unsigned>(color.green()) << 8 | color.blue();
}

ColorPopup::ColorPopup(Gfx::Color current, Function<void(Optional<Gfx::Color>)> on_answer)
    : m_field(color_text(current))
    , m_on_answer(move(on_answer))
{
}

Optional<Gfx::Color> ColorPopup::typed_color() const
{
    auto text = m_field.text().view().trim_whitespace();
    if (text.starts_with('#'))
        text = text.substring_view(1);
    if (text.length() != 6 && text.length() != 3)
        return {};
    Vector<int, 6> digits;
    for (char c : text) {
        if (!is_ascii_hex_digit(static_cast<u32>(static_cast<u8>(c))))
            return {};
        int digit = static_cast<int>(parse_ascii_hex_digit(static_cast<u32>(static_cast<u8>(c))));
        digits.append(digit);
        if (text.length() == 3)
            digits.append(digit);
    }
    return Gfx::Color { static_cast<u8>(digits[0] * 16 + digits[1]), static_cast<u8>(digits[2] * 16 + digits[3]), static_cast<u8>(digits[4] * 16 + digits[5]) };
}

void ColorPopup::draw(bwin_t& window, Gfx::IntRect page)
{
    int width = swatch_columns * swatch_size + 28;
    int height = 14 + swatch_rows * swatch_size + 12 + 28 + 12 + button_height + 12;
    Gfx::IntRect panel { page.x() + max(2, (page.width() - width) / 2), page.y() + max(2, min(40, (page.height() - height) / 2)), width, height };
    draw_panel(window, panel);
    m_swatches = { panel.x() + 14, panel.y() + 14, swatch_columns * swatch_size, swatch_rows * swatch_size };
    auto color = typed_color();
    for (int row = 0; row < swatch_rows; ++row) {
        for (int column = 0; column < swatch_columns; ++column) {
            int x = m_swatches.x() + column * swatch_size;
            int y = m_swatches.y() + row * swatch_size;
            auto shown = swatch(column, row);
            bwin_fill_rect(&window, x + 2, y + 2, swatch_size - 4, swatch_size - 4, pixel_of(shown));
            bwin_rect(&window, x + 1, y + 1, swatch_size - 2, swatch_size - 2, color.has_value() && *color == shown ? accent_color : line_color);
        }
    }
    int y = m_swatches.bottom() + 12;
    if (color.has_value())
        bwin_fill_rect(&window, panel.x() + 14, y, 60, 28, pixel_of(*color));
    bwin_rect(&window, panel.x() + 14, y, 60, 28, line_color);
    m_field.draw(window, { panel.x() + 84, y, width - 98, 28 });
    y += 40;
    m_accept_button = { panel.right() - 14 - 76, y, 76, button_height };
    draw_button(window, m_accept_button, "OK", true, color.has_value());
    m_refuse_button = { m_accept_button.x() - 8 - button_width("Cancel"), y, button_width("Cancel"), button_height };
    draw_button(window, m_refuse_button, "Cancel", false);
}

PagePopup::Is ColorPopup::mouse_down(Gfx::IntPoint point, bool, bool)
{
    if (m_swatches.contains(point)) {
        auto color = swatch((point.x() - m_swatches.x()) / swatch_size, (point.y() - m_swatches.y()) / swatch_size);
        m_field.set_text(color_text(color));
        return Is::Open;
    }
    if (m_accept_button.contains(point) && typed_color().has_value()) {
        m_accepted = true;
        return Is::Over;
    }
    return m_refuse_button.contains(point) ? Is::Over : Is::Open;
}

PagePopup::Is ColorPopup::key(PopupKey const& key)
{
    if (key.key == 27)
        return Is::Over;
    if (key.key == '\n' || key.key == '\r') {
        m_accepted = typed_color().has_value();
        return m_accepted ? Is::Over : Is::Open;
    }
    m_field.key(key);
    return Is::Open;
}

void ColorPopup::answer()
{
    m_on_answer(m_accepted ? typed_color() : Optional<Gfx::Color> {});
}

}
