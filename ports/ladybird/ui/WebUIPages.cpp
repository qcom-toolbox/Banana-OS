/*
 * The browser's own pages that the browser process answers itself: about:history, about:version and about:downloads. What they do is
 * Ladybird's Qt interface's (UI/Qt/HistoryPage.cpp, VersionPage.cpp, WebUIPage.cpp; Copyright (c) 2026, Tim Flynn
 * and the Ladybird developers), without Qt.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "WebUIPages.h"

#include <AK/Base64.h>
#include <AK/HashMap.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/NeverDestroyed.h>
#include <LibCore/BrowserVersion.h>
#include <LibCore/System.h>
#include <LibDatabase/Database.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebView/Application.h>
#include <LibWebView/BuildInformation.h>
#include <LibCore/Process.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/WebUI.h>
#include <LibWebView/WebUI/ApplicationWebUI.h>

namespace Banana {

// ── the history ─────────────────────────────────────────────────────

static OwnPtr<WebView::FaviconStore> s_favicon_store;
static OwnPtr<WebView::HistoryStore> s_history_store;

// (as the Qt interface's Application::create_history_store: the History database both stores share, else memory)
static void create_history_store()
{
    if (WebView::Application::browser_options().disable_sql_database == WebView::DisableSQLDatabase::No) {
        auto created = [&]() -> ErrorOr<bool> {
            auto database = TRY(Database::Database::create(WebView::Application::profile().paths().data, "History"sv));
            // NB: Both are checked before either changes, so a database a newer Ladybird made stays as it is.
            auto favicons = TRY(WebView::FaviconStore::migrate_schema(database, Database::MigrationMode::CheckOnly));
            auto history = TRY(WebView::HistoryStore::migrate_schema(database, Database::MigrationMode::CheckOnly));
            if (favicons != Database::MigrationOutcome::Success || history != Database::MigrationOutcome::Success)
                return false;
            if (TRY(WebView::FaviconStore::migrate_schema(database)) != Database::MigrationOutcome::Success)
                return false;
            if (TRY(WebView::HistoryStore::migrate_schema(database)) != Database::MigrationOutcome::Success)
                return false;
            s_favicon_store = TRY(WebView::FaviconStore::create(database));
            s_history_store = TRY(WebView::HistoryStore::create(database));
            return true;
        }();
        if (!created.is_error() && created.value())
            return;
        if (created.is_error())
            warnln("ladybird: the History database could not be opened ({}); history is kept for this session only", created.error());
        else
            warnln("ladybird: the History database is a newer Ladybird's; history is kept for this session only");
    }
    s_favicon_store = WebView::FaviconStore::create();
    s_history_store = WebView::HistoryStore::create(*s_favicon_store);
}

WebView::HistoryStore& history_store()
{
    if (!s_history_store)
        create_history_store();
    return *s_history_store;
}

// ── the pages ───────────────────────────────────────────────────────

// One open page of the browser's own; it reaches the browser process through LibWebView's ApplicationWebUI.
class WebUIPage {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit WebUIPage(u64 web_ui_id)
        : m_web_ui_id(web_ui_id)
    {
    }
    virtual ~WebUIPage() = default;

    virtual void received_message(String const& name, JsonValue const& data) = 0;

protected:
    void send_message(String const& name, JsonValue const& data) const
    {
        if (auto* web_ui = WebView::ApplicationWebUI::find(m_web_ui_id))
            web_ui->send_to_page(name, data);
    }

private:
    u64 m_web_ui_id { 0 };
};

class HistoryPage final : public WebUIPage {
public:
    HistoryPage(u64 web_ui_id, WebView::IsPrivate is_private)
        : WebUIPage(web_ui_id)
        , m_is_private(is_private)
    {
    }

    virtual void received_message(String const& name, JsonValue const& data) override
    {
        if (name == "loadHistoryEntries"sv)
            load_entries(data);
        else if (name == "removeHistoryEntry"sv)
            remove_entry(data);
        else if (name == "forgetHistorySite"sv)
            forget_site(data);
    }

private:
    static constexpr size_t default_page_size = 50;
    static constexpr size_t maximum_page_size = 100;

    static Optional<String> site_key_for_entry(WebView::HistoryEntry const& entry)
    {
        auto url = URL::Parser::basic_parse(entry.url);
        if (!url.has_value() || !url->host().has_value() || url->host()->is_empty_host())
            return {};
        if (auto registrable_domain = url->host()->registrable_domain(); registrable_domain.has_value())
            return registrable_domain.release_value();
        return MUST(String::from_utf8(url->serialized_host()));
    }

    static JsonObject serialize(WebView::HistoryEntry const& entry)
    {
        String favicon_base64_png;
        if (entry.favicon_png.has_value()) {
            if (auto encoded = encode_base64(entry.favicon_png->bytes()); !encoded.is_error())
                favicon_base64_png = encoded.release_value();
        }
        JsonObject object;
        object.set("url"sv, entry.url);
        object.set("title"sv, entry.title.value_or(String {}));
        object.set("faviconBase64Png"sv, move(favicon_base64_png));
        object.set("visitCount"sv, entry.visit_count);
        object.set("lastVisitedTime"sv, entry.last_visited_time.milliseconds_since_epoch());
        object.set("siteKey"sv, site_key_for_entry(entry).value_or(String {}));
        return object;
    }

    void load_entries(JsonValue const& data)
    {
        if (!data.is_object())
            return;
        auto const& object = data.as_object();
        auto offset = object.get_integer<size_t>("offset"sv).value_or(0);
        auto limit = min(object.get_integer<size_t>("limit"sv).value_or(default_page_size), maximum_page_size);
        auto request_id = object.get_integer<i64>("requestId"sv).value_or(0);
        auto query = object.get_string("query"sv).value_or(String {});

        // NB: A private window keeps no history, and shows none of the others'.
        Vector<WebView::HistoryEntry> entries;
        if (m_is_private == WebView::IsPrivate::No)
            entries = history_store().list_entries(query, offset, limit + 1);
        auto has_more = entries.size() > limit;
        if (has_more)
            entries.resize(limit);

        JsonArray list;
        list.ensure_capacity(entries.size());
        for (auto const& entry : entries)
            list.must_append(serialize(entry));

        JsonObject result;
        result.set("requestId"sv, request_id);
        result.set("query"sv, query);
        result.set("offset"sv, offset);
        result.set("hasMore"sv, has_more);
        result.set("entries"sv, move(list));
        send_message("loadHistoryEntries"_string, result);
    }

    Optional<URL::URL> url_of(JsonValue const& data) const
    {
        if (m_is_private == WebView::IsPrivate::Yes || !data.is_object())
            return {};
        auto url = data.as_object().get_string("url"sv);
        if (!url.has_value())
            return {};
        return URL::Parser::basic_parse(*url);
    }

    void remove_entry(JsonValue const& data)
    {
        // (no bookmarks here yet, so nothing typed to reach one is kept)
        if (auto url = url_of(data); url.has_value())
            history_store().remove_entry_for_url(*url);
    }

    void forget_site(JsonValue const& data)
    {
        if (auto url = url_of(data); url.has_value())
            history_store().remove_entries_for_same_site(*url);
    }

    WebView::IsPrivate m_is_private;
};

// ── the downloads ───────────────────────────────────────────────────

// about:downloads, as Ladybird's Qt interface's (UI/Qt/DownloadsPage.cpp), with the browser process's own downloader
// (Banana OS has no Hub process to keep them).
using WebView::FileDownloader;

static StringView download_status_name(FileDownloader::DownloadStatus status)
{
    switch (status) {
    case FileDownloader::DownloadStatus::InProgress:
        return "in-progress"sv;
    case FileDownloader::DownloadStatus::Paused:
        return "paused"sv;
    case FileDownloader::DownloadStatus::Completed:
        return "completed"sv;
    case FileDownloader::DownloadStatus::Canceled:
        return "canceled"sv;
    case FileDownloader::DownloadStatus::Failed:
        return "failed"sv;
    }
    VERIFY_NOT_REACHED();
}

static JsonObject serialize_download(FileDownloader::Download const& download)
{
    auto text = [](StringView path) { return String::from_utf8_with_replacement_character(path, String::WithBOMHandling::No); };
    JsonObject serialized;
    serialized.set("id"sv, download.id);
    serialized.set("url"sv, download.url.serialize());
    serialized.set("fileName"sv, text(download.destination.basename()));
    serialized.set("destination"sv, text(download.destination.string().view()));
    serialized.set("status"sv, download_status_name(download.status));
    serialized.set("downloadedSize"sv, download.downloaded_size);
    serialized.set("totalSize"sv, download.total_size.has_value() ? JsonValue { *download.total_size } : JsonValue {});
    serialized.set("error"sv, download.error.value_or(String {}));
    serialized.set("canResume"sv, download.can_resume);
    serialized.set("connectionCount"sv, download.connection_count);
    serialized.set("isWaitingToRetry"sv, download.is_waiting_to_retry);
    serialized.set("bytesPerSecond"sv, download.bytes_per_second.has_value() ? JsonValue { *download.bytes_per_second } : JsonValue {});
    auto time_remaining = download.estimated_time_remaining();
    serialized.set("secondsRemaining"sv, time_remaining.has_value() ? JsonValue { time_remaining->to_seconds() } : JsonValue {});
    JsonArray segments;
    for (auto const& segment : WebView::Application::the().file_downloader().segment_progress(download.id)) {
        JsonObject serialized_segment;
        serialized_segment.set("start"sv, segment.start_offset);
        serialized_segment.set("end"sv, segment.end_offset);
        serialized_segment.set("next"sv, segment.next_offset);
        segments.must_append(move(serialized_segment));
    }
    serialized.set("segments"sv, move(segments));
    return serialized;
}

// (Files, Banana's file explorer, at a folder: the shell's `files` command)
static void show_in_files(ByteString const& folder)
{
    ByteString command = ByteString::formatted("files '{}'", folder.replace("'"sv, "'\\''"sv));
    (void)Core::Process::spawn("/bin/sh"sv, ReadonlySpan<ByteString> { Vector<ByteString> { "-c", command } });
}

class DownloadsPage final
    : public WebUIPage
    , public WebView::FileDownloaderObserver {
public:
    DownloadsPage(u64 web_ui_id, WebView::IsPrivate is_private)
        : WebUIPage(web_ui_id)
        , m_is_private(is_private)
    {
    }

    virtual void received_message(String const& name, JsonValue const& data) override
    {
        auto& downloader = WebView::Application::the().file_downloader();
        if (name == "loadDownloads"sv) {
            JsonArray list;
            for (auto const& download : downloader.downloads_of_session(m_is_private))
                list.must_append(serialize_download(download));
            send_message("loadDownloads"_string, move(list));
            return;
        }
        if (name == "pruneInactiveDownloads"sv) {
            for (auto id : downloader.prune_inactive_downloads(m_is_private))
                send_message("downloadRemoved"_string, JsonValue { id });
            return;
        }
        auto download = download_of(data);
        if (!download.has_value())
            return;
        auto id = download->id;
        auto status = download->status;
        if (name == "cancelDownload"sv && FileDownloader::status_is_active(status))
            downloader.cancel_download(id);
        else if (name == "pauseDownload"sv && status == FileDownloader::DownloadStatus::InProgress && download->can_resume)
            downloader.pause_download(id);
        else if (name == "resumeDownload"sv && status == FileDownloader::DownloadStatus::Paused)
            downloader.resume_download(id);
        else if ((name == "openDownload"sv || name == "showDownloadInFolder"sv) && status == FileDownloader::DownloadStatus::Completed)
            show_in_files(download->destination.dirname());
    }

private:
    virtual void download_added(FileDownloader::Download const& download) override
    {
        if (download.is_private == m_is_private)
            send_message("downloadAdded"_string, serialize_download(download));
    }

    virtual void download_updated(FileDownloader::Download const& download) override
    {
        if (download.is_private == m_is_private)
            send_message("downloadUpdated"_string, serialize_download(download));
    }

    virtual void download_removed(u64 id, WebView::IsPrivate is_private) override
    {
        if (is_private == m_is_private)
            send_message("downloadRemoved"_string, JsonValue { id });
    }

    Optional<FileDownloader::Download const&> download_of(JsonValue const& data) const
    {
        if (!data.is_object())
            return {};
        auto id = data.as_object().get_integer<u64>("id"sv);
        if (!id.has_value())
            return {};
        auto download = WebView::Application::the().file_downloader().download(*id);
        if (!download.has_value() || download->is_private != m_is_private)
            return {};
        return download;
    }

    WebView::IsPrivate m_is_private;
};

static String& command_line()
{
    static NeverDestroyed<String> s_command_line;
    return *s_command_line;
}

class VersionPage final : public WebUIPage {
public:
    using WebUIPage::WebUIPage;

    virtual void received_message(String const& name, JsonValue const&) override
    {
        if (name != "loadVersionInfo"sv)
            return;
        auto text = [](StringView view) { return String::from_utf8_without_validation(view.bytes()); };
        JsonObject info;
        info.set("browserName"sv, text({ BROWSER_NAME, __builtin_strlen(BROWSER_NAME) }));
        info.set("browserVersion"sv, text({ BROWSER_VERSION, __builtin_strlen(BROWSER_VERSION) }));
        info.set("releaseStage"sv, text({ BROWSER_RELEASE_STAGE, __builtin_strlen(BROWSER_RELEASE_STAGE) }));
        info.set("productName"sv, text({ BROWSER_PRODUCT_NAME, __builtin_strlen(BROWSER_PRODUCT_NAME) }));
        info.set("browserCommit"sv, text(WebView::LADYBIRD_COMMIT));
        info.set("arch"sv, text({ CPU_STRING, __builtin_strlen(CPU_STRING) }));
        // (Ladybird calls the system Linux in its user agent, for the sites' sake; this page says what it runs on)
        info.set("platformName"sv, "Banana OS"_string);
        info.set("commandLine"sv, command_line());
        auto executable = Core::System::current_executable_path();
        info.set("executablePath"sv, executable.is_error() ? String {} : MUST(String::from_byte_string(executable.value())));
        send_message("renderVersionInfo"_string, info);
    }
};

using Factory = NonnullOwnPtr<WebUIPage> (*)(u64 web_ui_id, WebView::IsPrivate);

struct PageKind {
    StringView host;
    StringView title;
    Factory factory;
};

static constexpr PageKind s_page_kinds[] = {
    { "history"sv, "History"sv, [](u64 id, WebView::IsPrivate is_private) -> NonnullOwnPtr<WebUIPage> { return make<HistoryPage>(id, is_private); } },
    { "version"sv, "Version"sv, [](u64 id, WebView::IsPrivate) -> NonnullOwnPtr<WebUIPage> { return make<VersionPage>(id); } },
    { "downloads"sv, "Downloads"sv, [](u64 id, WebView::IsPrivate is_private) -> NonnullOwnPtr<WebUIPage> { return make<DownloadsPage>(id, is_private); } },
};

static HashMap<u64, NonnullOwnPtr<WebUIPage>>& open_pages()
{
    static NeverDestroyed<HashMap<u64, NonnullOwnPtr<WebUIPage>>> s_pages;
    return *s_pages;
}

void install_web_ui_pages(String line)
{
    command_line() = move(line);
    for (auto const& kind : s_page_kinds)
        WebView::WebUI::add_application_page(MUST(String::from_utf8(kind.host)), MUST(String::from_utf8(kind.title)));

    WebView::ApplicationWebUI::set_callbacks({
        .on_open = [](u64 id, String const& host, WebView::IsPrivate is_private) {
            for (auto const& kind : s_page_kinds) {
                if (kind.host == host.bytes_as_string_view())
                    open_pages().set(id, kind.factory(id, is_private));
            }
        },
        .on_message = [](u64 id, String name, JsonValue data) {
            if (auto page = open_pages().get(id); page.has_value())
                (*page)->received_message(name, data);
        },
        .on_close = [](u64 id) {
            open_pages().remove(id);
        },
    });
}

}
