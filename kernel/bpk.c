/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bpk.h"
#include "repo.h"
#include "kheap.h"
#include "kstring.h"

int bpk_valid_name(const char* n) {
    int l = (int)strlen(n);
    if (l < 1 || l >= PKG_NAME_MAX) return 0;
    for (int i = 0; i < l; i++) {
        char c = n[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return 0;
    }
    return 1;
}

/* key=value from a manifest into out ("" if missing) */
void bpk_get(const char* mf, uint32_t len, const char* key, char* out, int cap) {
    out[0] = 0;
    size_t kl = strlen(key);
    for (uint32_t i = 0; i < len;) {
        uint32_t e = i;
        while (e < len && mf[e] != '\n') e++;
        if (e - i > kl && strncmp(mf + i, key, kl) == 0 && mf[i + kl] == '=') {
            uint32_t vs = i + (uint32_t)kl + 1, ve = e;
            while (ve > vs && (mf[ve - 1] == '\r' || mf[ve - 1] == ' ')) ve--;
            int n = 0;
            for (uint32_t k = vs; k < ve && n < cap - 1; k++) out[n++] = mf[k];
            out[n] = 0;
            return;
        }
        i = e + 1;
    }
}

void bpk_manifest(const char* mf, uint32_t len, pkg_info_t* p) {
    bpk_get(mf, len, "name", p->name, sizeof(p->name));
    bpk_get(mf, len, "title", p->title, sizeof(p->title));
    bpk_get(mf, len, "version", p->version, sizeof(p->version));
    bpk_get(mf, len, "type", p->type, sizeof(p->type));
    bpk_get(mf, len, "description", p->description, sizeof(p->description));
    bpk_get(mf, len, "author", p->author, sizeof(p->author));
    bpk_get(mf, len, "category", p->category, sizeof(p->category));
    bpk_get(mf, len, "depends", p->depends, sizeof(p->depends));
    if (!p->title[0]) kstrlcpy(p->title, p->name, sizeof(p->title));
    if (strcmp(p->type, "gui") != 0 && strcmp(p->type, "driver") != 0) kstrlcpy(p->type, "console", sizeof(p->type));
}

/* checks the archive; *count entries at data+8 */
int bpk_check(const uint8_t* d, uint32_t size, uint32_t* count, char* err, int ecap) {
    if (size < 8 || memcmp(d, "BPK1", 4) != 0) { kstrlcpy(err, "not a Banana OS package (.bpk)", (size_t)ecap); return -1; }
    uint32_t n = bpk_rd32(d + 4);
    if (n == 0 || n > BPK_MAX_FILES || 8 + n * BPK_ENT_SIZE > size) { kstrlcpy(err, "damaged package (bad file table)", (size_t)ecap); return -1; }
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* e = d + 8 + i * BPK_ENT_SIZE;
        uint32_t off = bpk_rd32(e + BPK_ENT_NAME), len = bpk_rd32(e + BPK_ENT_NAME + 4);
        int terminated = 0;
        for (uint32_t k = 0; k < BPK_ENT_NAME; k++) if (!e[k]) { terminated = 1; break; }
        if (off > size || len > size - off || !e[0] || !terminated) {
            kstrlcpy(err, "damaged package (bad file entry)", (size_t)ecap);
            return -1;
        }
        if (strstr((const char*)e, "..") || e[0] == '/') { kstrlcpy(err, "package has unsafe file names", (size_t)ecap); return -1; }
    }
    *count = n;
    return 0;
}

const uint8_t* bpk_find(const uint8_t* d, uint32_t count, const char* name, uint32_t* len) {
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* e = d + 8 + i * BPK_ENT_SIZE;
        if (strcmp((const char*)e, name) == 0) {
            *len = bpk_rd32(e + BPK_ENT_NAME + 4);
            return d + bpk_rd32(e + BPK_ENT_NAME);
        }
    }
    return NULL;
}

int pkg_inspect_mem(const uint8_t* d, uint32_t size, pkg_info_t* out, char* err, int ecap) {
    uint32_t count;
    memset(out, 0, sizeof(*out));
    if (bpk_check(d, size, &count, err, ecap) != 0) return -1;
    uint32_t ml;
    const uint8_t* mf = bpk_find(d, count, "manifest", &ml);
    if (!mf) { kstrlcpy(err, "the package has no manifest", (size_t)ecap); return -1; }
    bpk_manifest((const char*)mf, ml, out);
    if (!bpk_valid_name(out->name)) {
        kstrlcpy(err, "bad app name in the manifest (a-z, 0-9, - and _, at most 24)", (size_t)ecap);
        return -1;
    }
    uint32_t l;
    out->has_i686 = bpk_find(d, count, "app-i686", &l) != NULL || bpk_find(d, count, "driver-i686", &l) != NULL;
    out->has_x86_64 = bpk_find(d, count, "app-x86_64", &l) != NULL || bpk_find(d, count, "driver-x86_64", &l) != NULL;
    out->files = count;
    out->bytes = size;
    return 0;
}

/* ── an index ────────────────────────────────────────────────────── */

int bpk_index_add(bpk_index_t* x, const uint8_t* pkg, uint32_t pkg_len, uint32_t size, const uint8_t sha256[32], const char* file) {
    static const char H[] = "0123456789abcdef";
    pkg_info_t info;
    char err[96], hx[65], st[1024];
    if (pkg_inspect_mem(pkg, pkg_len, &info, err, sizeof(err)) != 0) return 0;
    for (int i = 0; i < 32; i++) { hx[2 * i] = H[sha256[i] >> 4]; hx[2 * i + 1] = H[sha256[i] & 15]; }
    hx[64] = 0;
    ksnprintf(st, sizeof(st),
              "Package: %s\nVersion: %s\nTitle: %s\nType: %s\nCategory: %s\nDescription: %s\nAuthor: %s\n"
              "Depends: %s\nArch: %s%s%s\nFilename: %s\nSize: %u\nSHA256: %s\n\n",
              info.name, info.version[0] ? info.version : "0", info.title, info.type, info.category,
              info.description, info.author, info.depends, info.has_i686 ? "i686" : "",
              info.has_i686 && info.has_x86_64 ? " " : "", info.has_x86_64 ? "x86_64" : "", file, size, hx);
    uint32_t sl = (uint32_t)strlen(st);
    if (x->len + sl + 1 > x->cap) {
        uint32_t nc = (x->len + sl + 1) * 2;
        char* nb = (char*)krealloc(x->text, nc);
        if (!nb) return 0;
        x->text = nb;
        x->cap = nc;
    }
    memcpy(x->text + x->len, st, sl + 1);
    x->len += sl;
    x->count++;
    return 1;
}

/* ── versions ────────────────────────────────────────────────────── */

static int order(int c) {
    if (k_isdigit(c)) return 0;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return c;
    if (c == '~') return -1;
    if (c) return c + 256;
    return 0;
}

/* dpkg's algorithm: non-digit runs compare character by character (letters
 * before other signs, ~ before everything, even the end), digit runs as numbers */
int repo_vercmp(const char* a, const char* b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a || *b) {
        while ((*a && !k_isdigit(*a)) || (*b && !k_isdigit(*b))) {
            int ac = order(*a), bc = order(*b);
            if (ac != bc) return ac - bc;
            a++;
            b++;
        }
        while (*a == '0') a++;
        while (*b == '0') b++;
        int first = 0;
        while (k_isdigit(*a) && k_isdigit(*b)) {
            if (!first) first = *a - *b;
            a++;
            b++;
        }
        if (k_isdigit(*a)) return 1;
        if (k_isdigit(*b)) return -1;
        if (first) return first;
    }
    return 0;
}
