/* SPDX-License-Identifier: GPL-3.0-or-later */
/* File, folder and place icons (fileicons.h): which is whose; vecicon.c draws them. */
#include "fileicons.h"
#include "vecicon.h"
#include "kstring.h"

/* ── kinds of files ─────────────────────────────────────────────── */

static const struct { const char* ext; fileicon_t kind; const char* type; } EXT[] = {
    { "txt", FI_TEXT, "Text Document" }, { "md", FI_TEXT, "Markdown text" }, { "log", FI_TEXT, "Log file" },
    { "conf", FI_TEXT, "Settings file" }, { "cfg", FI_TEXT, "Settings file" }, { "ini", FI_TEXT, "Settings file" },
    { "csv", FI_SHEET, "CSV table" }, { "tsv", FI_SHEET, "Table with tabs" }, { "xlsx", FI_SHEET, "Excel workbook" }, { "xlsm", FI_SHEET, "Excel workbook with macros" }, { "docx", FI_LETTER, "Word document" }, { "docm", FI_LETTER, "Word document with macros" }, { "json", FI_CODE, "JSON data" }, { "xml", FI_CODE, "XML document" },
    { "png", FI_IMAGE, "PNG image" }, { "jpg", FI_IMAGE, "JPEG image" }, { "jpeg", FI_IMAGE, "JPEG image" },
    { "gif", FI_IMAGE, "GIF image" }, { "bmp", FI_IMAGE, "Bitmap image" }, { "webp", FI_IMAGE, "WebP image" },
    { "svg", FI_IMAGE, "SVG drawing" }, { "ico", FI_IMAGE, "Icon" },
    { "mp3", FI_AUDIO, "MP3 audio" }, { "wav", FI_AUDIO, "WAV audio" }, { "flac", FI_AUDIO, "FLAC audio" },
    { "ogg", FI_AUDIO, "Ogg audio" }, { "oga", FI_AUDIO, "Ogg audio" }, { "opus", FI_AUDIO, "Opus audio" },
    { "m4a", FI_AUDIO, "MPEG-4 audio" }, { "aac", FI_AUDIO, "AAC audio" }, { "wma", FI_AUDIO, "Windows Media audio" },
    { "mp4", FI_VIDEO, "MP4 video" }, { "m4v", FI_VIDEO, "MP4 video" }, { "mkv", FI_VIDEO, "Matroska video" },
    { "webm", FI_VIDEO, "WebM video" }, { "avi", FI_VIDEO, "AVI video" }, { "mov", FI_VIDEO, "QuickTime video" },
    { "mpg", FI_VIDEO, "MPEG video" }, { "mpeg", FI_VIDEO, "MPEG video" }, { "wmv", FI_VIDEO, "Windows Media video" },
    { "flv", FI_VIDEO, "Flash video" }, { "ts", FI_VIDEO, "MPEG-TS video" }, { "3gp", FI_VIDEO, "3GP video" },
    { "bpk", FI_PACKAGE, "Banana OS app" },
    { "zip", FI_ARCHIVE, "ZIP archive" }, { "gz", FI_ARCHIVE, "Gzip archive" }, { "tgz", FI_ARCHIVE, "Gzip archive" },
    { "tar", FI_ARCHIVE, "Tar archive" }, { "7z", FI_ARCHIVE, "7-Zip archive" }, { "xz", FI_ARCHIVE, "XZ archive" },
    { "bz2", FI_ARCHIVE, "Bzip2 archive" }, { "rar", FI_ARCHIVE, "RAR archive" }, { "z", FI_ARCHIVE, "Compressed file" },
    { "iso", FI_DISK, "Disc image" }, { "img", FI_DISK, "Disk image" },
    { "exe", FI_PROGRAM, "Windows program" }, { "elf", FI_PROGRAM, "Program" }, { "sh", FI_PROGRAM, "Shell script" },
    { "bin", FI_PROGRAM, "Binary file" }, { "msi", FI_PROGRAM, "Windows installer" },
    { "html", FI_WEB, "Web page" }, { "htm", FI_WEB, "Web page" }, { "php", FI_WEB, "PHP page" }, { "css", FI_CODE, "Style sheet" },
    { "pdf", FI_PDF, "PDF document" },
    { "c", FI_CODE, "C source" }, { "h", FI_CODE, "C header" }, { "cpp", FI_CODE, "C++ source" }, { "py", FI_CODE, "Python script" },
    { "js", FI_CODE, "JavaScript" }, { "asm", FI_CODE, "Assembly source" }, { "rs", FI_CODE, "Rust source" },
    { "java", FI_CODE, "Java source" }, { "go", FI_CODE, "Go source" }, { "cs", FI_CODE, "C# source" }, { "cc", FI_CODE, "C++ source" },
    { "cxx", FI_CODE, "C++ source" }, { "hpp", FI_CODE, "C++ header" }, { "lua", FI_CODE, "Lua script" }, { "pl", FI_CODE, "Perl script" },
    { "jar", FI_ARCHIVE, "Java program" },
};
#define NEXT (int)(sizeof(EXT) / sizeof(EXT[0]))

static int find_ext(const char* name) {
    const char* dot = strrchr(name, '.');
    if (!dot || dot == name) return -1;
    for (int i = 0; i < NEXT; i++) if (strcasecmp(dot + 1, EXT[i].ext) == 0) return i;
    return -1;
}

fileicon_t fileicon_for_name(const char* name) {
    int i = find_ext(name);
    return i >= 0 ? EXT[i].kind : FI_FILE;
}

const char* fileicon_type_name(const char* name, char* buf, int cap) {
    int i = find_ext(name);
    if (i >= 0) { kstrlcpy(buf, EXT[i].type, (size_t)cap); return buf; }
    const char* dot = strrchr(name, '.');
    if (dot && dot != name && dot[1] && strlen(dot + 1) <= 6) {
        char up[8];
        int n = 0;
        for (const char* p = dot + 1; *p && n < 7; p++) up[n++] = (*p >= 'a' && *p <= 'z') ? (char)(*p - 32) : *p;
        up[n] = 0;
        ksnprintf(buf, (size_t)cap, "%s File", up);
    } else {
        kstrlcpy(buf, "File", (size_t)cap);
    }
    return buf;
}

/* (vecicon.h has them in the order of fileicon_t, before the programs') */
_Static_assert((int)VI_TRASH_FULL == (int)FI_TRASH_FULL && (int)VI_TERMINAL == (int)FI_COUNT, "vecicon.h: the order of fileicons.h");
void fileicon_draw(fileicon_t k, int x, int y, int size) { vecicon_draw((unsigned)k < FI_COUNT ? (vecicon_t)k : VI_FILE, x, y, size); }
