/* SPDX-License-Identifier: GPL-3.0-or-later */
/* play, beep, volume, mic, webcam: on the sound, microphone and camera
 * calls every app has (sdk/include/banana_api.h). */
#include <banana.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static const char* me;

static int fail(const char* msg) { fflush(stdout); fprintf(stderr, "%s: %s\n", me, msg); return 1; }
static int usage(const char* s) { fprintf(stderr, "usage: %s\n", s); return 2; }

static unsigned now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static int number(const char* s, long lo, long hi, long* v) {
    char* e;
    *v = strtol(s, &e, 10);
    return isdigit((unsigned char)*s) && !*e && *v >= lo && *v <= hi;
}

static unsigned rd16(const uint8_t* p) { return p[0] | (unsigned)p[1] << 8; }
static uint32_t rd32(const uint8_t* p) { return rd16(p) | (uint32_t)rd16(p + 2) << 16; }
static void wr32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }

/* ── play ── */

/* this user's other `play`s: ended */
static void stop_players(void) {
    DIR* d = opendir("/proc");
    struct dirent* e;
    while (d && (e = readdir(d))) {
        char p[300], c[64] = "";
        struct stat st;
        int pid = atoi(e->d_name);
        if (pid <= 0 || pid == getpid()) continue;
        snprintf(p, sizeof(p), "/proc/%d/cmdline", pid);
        if (stat(p, &st) != 0 || (geteuid() && st.st_uid != geteuid())) continue;
        int fd = open(p, O_RDONLY);
        if (fd < 0) continue;
        ssize_t n = read(fd, c, sizeof(c) - 1);
        close(fd);
        if (n <= 0) continue;
        const char* b = strrchr(c, '/');
        if (!strcmp(b ? b + 1 : c, "play")) kill(pid, SIGTERM);
    }
    if (d) closedir(d);
}

static int play(int argc, char** argv) {
    if (argc != 2) return usage("play <file.wav>     (play -s stops what is playing)");
    if (!strcmp(argv[1], "-s") || !strcmp(argv[1], "stop")) {
        stop_players();
        usleep(20000);
        __banana->audio_stop();
        puts("stopped");
        return 0;
    }
    FILE* f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "play: %s: %s\n", argv[1], strerror(errno)); return 1; }
    uint8_t h[24];
    unsigned ch = 0, bits = 0, fmt = 0;
    uint32_t rate = 0, len = 0;
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) return fail("not a .wav file");
    while (fread(h, 1, 8, f) == 8) {
        uint32_t c = rd32(h + 4);
        if (!memcmp(h, "data", 4)) { len = c; break; }
        long skip = (long)c + (c & 1);
        if (!memcmp(h, "fmt ", 4) && c >= 16) {
            if (fread(h, 1, 16, f) != 16) break;
            fmt = rd16(h); ch = rd16(h + 2); rate = rd32(h + 4); bits = rd16(h + 14);
            skip -= 16;
        }
        if (fseek(f, skip, SEEK_CUR)) break;
    }
    if (fmt != 1) return fail("only uncompressed PCM .wav files");
    if (!len || (bits != 8 && bits != 16) || ch < 1 || ch > 2) return fail("8/16-bit mono/stereo PCM only");
    /* the first piece here (is there a sound card?), the rest in the background */
    static uint8_t b[65536];
    size_t n = fread(b, 1, len < sizeof(b) ? len : sizeof(b), f);
    if (__banana->audio_play(b, n, (int)rate, (int)ch, (int)bits) < 0) return fail("no sound card (lsaudio)");
    printf("playing %s - it goes on in the background; `play -s` stops it\n", argv[1]);
    fflush(stdout);
    pid_t p = fork();
    if (p) return p < 0 ? fail(strerror(errno)) : 0;
    setsid();
    int nul = open("/dev/null", O_RDWR);
    for (int i = 0; i < 3 && nul >= 0; i++) dup2(nul, i);
    for (len -= (uint32_t)n; len; len -= (uint32_t)n) {
        n = fread(b, 1, len < sizeof(b) ? len : sizeof(b), f);
        if (!n || __banana->audio_play(b, n, (int)rate, (int)ch, (int)bits) < 0) break;
    }
    while (__banana->audio_busy()) usleep(50000);
    _exit(0);
}

/* ── beep, volume ── */

static int beep(int argc, char** argv) {
    long hz = 880, ms = 200;
    if (argc > 3 || (argc > 1 && !number(argv[1], 20, 20000, &hz)) || (argc > 2 && !number(argv[2], 1, 10000, &ms)))
        return usage("beep [hz] [ms]   (20 to 20000 Hz, 10 s at most)");
    __banana->audio_beep((int)hz, (int)ms);
    return 0;
}

static int volume(int argc, char** argv) {
    long v;
    if (argc > 2 || (argc == 2 && !number(argv[1], 0, 100, &v))) return usage("volume [0-100]");
    if (argc == 2) {                                     /* (sysconf sets it and keeps it for the next start) */
        int st = 0;
        pid_t p = fork();
        if (!p) {
            int nul = open("/dev/null", O_WRONLY);
            dup2(nul, 1);
            execl("/bin/sysconf", "sysconf", "volume", argv[1], (char*)NULL);
            _exit(127);
        }
        if (p < 0 || waitpid(p, &st, 0) != p || st) return fail("cannot set it");
    }
    printf("volume: %d%%\n", __banana->audio_volume(-1));
    return 0;
}

/* ── mic ── */

static int mic(int argc, char** argv) {
    int record = argc == 4 && !strcmp(argv[1], "record"), level = (argc == 2 || argc == 3) && !strcmp(argv[1], "level");
    long secs = level ? 5 : 1;
    if ((argc > 1 && !record && !level) || (argc > 2 && !number(argv[2], 1, 60, &secs)))
        return usage("mic | mic level [seconds] | mic record <seconds> <file.wav>   (60 seconds at most)");
    int rate = __banana->mic(BANANA_MIC_OPEN, NULL, 0);
    if (rate == -ENODEV) return fail("no microphone (lsaudio)");
    if (rate <= 0) return fail("the microphone does not start");
    FILE* f = record ? fopen(argv[3], "wb") : NULL;
    if (record && !f) { fprintf(stderr, "mic: %s: %s\n", argv[3], strerror(errno)); return 1; }
    uint8_t h[44] = "RIFF....WAVEfmt \x10\0\0\0\x01\0\x01\0........\x02\0\x10\0data";
    wr32(h + 24, (uint32_t)rate);                        /* PCM, mono, 16-bit */
    wr32(h + 28, (uint32_t)rate * 2);
    if (f) fwrite(h, 1, 44, f);
    char name[96] = "";
    __banana->mic(BANANA_MIC_NAME, name, sizeof(name));
    name[sizeof(name) - 1] = 0;
    printf("mic: %s - %s %ld s\n", name, record ? "recording" : "listening", secs);
    fflush(stdout);
    static int16_t s[4096];
    uint32_t want = (uint32_t)(secs * rate), got = 0;
    int peak = 0, shown = 0;
    unsigned start = now_ms(), next = start + 200;
    while (got < want && now_ms() - start < (unsigned)secs * 1000 + 2000) {
        int n = __banana->mic(BANANA_MIC_READ_MONO, s, sizeof(s));
        if (n < 0) break;
        if ((uint32_t)n > want - got) n = (int)(want - got);
        for (int i = 0; i < n; i++) {
            int a = abs(s[i]);
            if (a > peak) peak = a;
            if (a > shown) shown = a;
        }
        if (f) fwrite(s, 2, (size_t)n, f);
        got += (uint32_t)n;
        if (level && (int)(now_ms() - next) >= 0) {
            char bar[41];
            for (int i = 0; i < 40; i++) bar[i] = i < shown * 40 / 32768 ? '#' : '.';
            bar[40] = 0;
            printf("  [%s] %5d\n", bar, shown);
            fflush(stdout);
            shown = 0;
            next += 200;
        }
        if (n < 1024) usleep(10000);
    }
    __banana->mic(BANANA_MIC_CLOSE, NULL, 0);
    printf("mic: %u of %u frames in %u ms, peak %d (%d%%)\n", got, want, now_ms() - start, peak, peak * 100 / 32767);
    if (f) {
        wr32(h + 4, got * 2 + 36);
        wr32(h + 40, got * 2);
        int bad = fseek(f, 0, SEEK_SET) || fwrite(h, 1, 44, f) != 44 || ferror(f);
        if (fclose(f) || bad) return fail("cannot write the file");
        printf("mic: saved %s (%u bytes, %d Hz 16-bit mono) - `play %s` plays it\n", argv[3], 44 + got * 2, rate, argv[3]);
    }
    return got ? 0 : 1;
}

/* ── webcam: how many pictures come; snap: the first one, a .bmp or the
 * camera's own JPEG ── */

static int save(const char* path, const uint8_t* b, const banana_camframe_t* c) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    if (c->format == BANANA_CAM_JPEG) fwrite(b, 1, c->bytes, f);
    else {
        uint8_t h[54] = "BM";
        size_t row = (size_t)c->width * 4;
        uint32_t img = (uint32_t)(row * (size_t)c->height);
        wr32(h + 2, 54 + img); h[10] = 54; h[14] = 40;
        wr32(h + 18, (uint32_t)c->width); wr32(h + 22, (uint32_t)c->height);
        h[26] = 1; h[28] = 32;
        wr32(h + 34, img);
        fwrite(h, 1, 54, f);
        for (int y = c->height; y-- > 0;) fwrite(b + row * (size_t)y, 1, row, f);    /* (bottom up) */
    }
    int bad = ferror(f);
    return fclose(f) || bad ? -1 : 0;
}

static int webcam(int argc, char** argv) {
    int snap = argc == 3 && !strcmp(argv[1], "snap"), saved = 0, rc = 0;
    if (argc > 1 && !snap) return usage("webcam | webcam snap <file.bmp|file.jpg>");
    banana_camframe_t c;
    memset(&c, 0, sizeof(c));
    int r = __banana->camera(BANANA_CAM_OPEN, NULL, 0, &c);
    if (r == -ENODEV) return fail("no camera (a USB webcam: USB Video Class, on an xHCI port)");
    if (r < 0) return fail("the camera does not start");
    unsigned cap = c.bytes, got = 0, start = now_ms();
    uint8_t* b = malloc(cap ? cap : 1);
    char name[96] = "";
    if (!b) return fail("out of memory");
    __banana->camera(BANANA_CAM_NAME, name, sizeof(name), NULL);
    name[sizeof(name) - 1] = 0;
    printf("webcam: %s, %dx%d\n", name, c.width, c.height);
    while (now_ms() - start < (snap ? 5000u : 3000u) && !saved) {
        if (__banana->camera(BANANA_CAM_FRAME, b, cap, &c) != 1) { usleep(10000); continue; }
        if (!got++) printf("webcam: first picture after %u ms (%s, %u bytes)\n", now_ms() - start, c.format == BANANA_CAM_JPEG ? "JPEG" : "pixels", c.bytes);
        if (snap) {
            saved = 1;
            if (save(argv[2], b, &c)) rc = fail("cannot write the file");
            else printf("webcam: saved %s\n", argv[2]);
        }
    }
    unsigned ms = now_ms() - start;
    __banana->camera(BANANA_CAM_CLOSE, NULL, 0, NULL);
    if (!got) return fail("no picture came");
    if (!snap) printf("webcam: %u pictures in %u ms (%u.%u per second)\n", got, ms, got * 1000 / ms, got * 10000 / ms % 10);
    return rc;
}

int main(int argc, char** argv) {
    me = strrchr(argv[0], '/');
    me = me ? me + 1 : argv[0];
    if (argc > 1 && !strcmp(argv[1], "--help")) { execl("/bin/help", "help", me, (char*)NULL); perror("/bin/help"); return 1; }
    if (!strcmp(me, "play")) return play(argc, argv);
    if (!strcmp(me, "beep")) return beep(argc, argv);
    if (!strcmp(me, "volume")) return volume(argc, argv);
    if (!strcmp(me, "mic")) return mic(argc, argv);
    if (!strcmp(me, "webcam")) return webcam(argc, argv);
    fputs("soundtools: play, beep, volume, mic, webcam\n", stderr);
    return 2;
}
