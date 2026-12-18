/*
 * The browser's own pages that the browser process answers itself (about:history, about:version, about:downloads), and the browsing
 * history behind about:history.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <LibWebView/Forward.h>

namespace Banana {

// Ladybird's pages of its own come in two kinds. LibWebView answers some itself (about:settings, about:about). The
// others are the application's: Ladybird's Qt interface registers them (UI/Qt/Application.cpp, WebUIPage.cpp) and
// answers what they ask for (UI/Qt/HistoryPage.cpp, VersionPage.cpp). Banana's front end does the same for History
// and Version here. Without this, LibWebView takes about:history to be an ordinary page: no channel to the browser
// process is made for it, and it stays at "Loading history...".
void install_web_ui_pages(String command_line);

// The visited pages (Ladybird's History database in the profile's data folder, else in memory).
WebView::HistoryStore& history_store();

}
