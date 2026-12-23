/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef WEB_MIME_H
#define WEB_MIME_H
/* the type of a file, by its name's extension (page_mime_of, the browser's file:// pages) */
static inline const char* mime_of_name(const char* name) {
    static const char* const M[][2] = {
        { "png", "image/png" }, { "jpg", "image/jpeg" }, { "jpeg", "image/jpeg" }, { "gif", "image/gif" },
        { "webp", "image/webp" }, { "bmp", "image/bmp" }, { "svg", "image/svg+xml" }, { "ico", "image/x-icon" },
        { "mp4", "video/mp4" }, { "webm", "video/webm" }, { "mkv", "video/x-matroska" }, { "mov", "video/quicktime" },
        { "avi", "video/x-msvideo" }, { "mp3", "audio/mpeg" }, { "wav", "audio/wav" }, { "ogg", "audio/ogg" },
        { "flac", "audio/flac" }, { "txt", "text/plain" }, { "html", "text/html" }, { "htm", "text/html" },
        { "css", "text/css" }, { "js", "text/javascript" }, { "json", "application/json" }, { "pdf", "application/pdf" },
        { "zip", "application/zip" }, { "gz", "application/gzip" }, { "tar", "application/x-tar" },
        { "c", "text/plain" }, { "h", "text/plain" }, { "md", "text/markdown" }, { "csv", "text/csv" },
        { "ttf", "font/ttf" }, { "bpk", "application/octet-stream" },
    };
    const char* dot = strrchr(name, '.');
    if (dot) for (uint32_t i = 0; i < sizeof(M) / sizeof(M[0]); i++) if (!strcasecmp(dot + 1, M[i][0])) return M[i][1];
    return "application/octet-stream";
}
#endif
