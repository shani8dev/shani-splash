/*
 * shanios-osk -- initramfs on-screen keyboard and boot splash for Plymouth.
 *
 * --generate     writes a Plymouth script theme and its artwork (PNG, drawn
 *                here, sized for the real screen) into /run/shanios-osk
 * --serve        reads a touchscreen / mouse / tablet and injects keys
 *                through /dev/uinput while a password prompt is pending and
 *                plymouthd is running (never into a desktop session)
 * --serve-prompt the same, exiting once no prompt is pending (real root)
 * --layout W H   prints the key geometry (TSV) for test robots
 *
 * The keyboard is the physical layout (number row to space bar), each key
 * resolved with libxkbcommon from the XKB fields in /etc/vconsole.conf, the
 * same ones Plymouth uses, so every layout and its Shift/AltGr levels work.
 * The helper never sees the passphrase: it only emits key codes. Nothing is
 * logged or written to /run apart from the generated theme.
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-keysyms.h>

/* ------------------------------------------------------------------ paths */

static const char *env_or(const char *name, const char *def)
{
    const char *p = getenv(name);
    return p && *p ? p : def;
}
#define RUN_DIR()   env_or("SHANIOS_OSK_RUN_DIR", "/run/shanios-osk")
#define VCONSOLE()  env_or("SHANIOS_OSK_VCONSOLE", "/etc/vconsole.conf")
/* The logo is the UKI firmware splash itself (shani-branding), so the
 * Plymouth logo and the one systemd-stub draws are the same picture. A .png
 * path is copied as it is. */
#define LOGO_SRC()  env_or("SHANIOS_OSK_LOGO", "/usr/share/systemd/bootctl/splash-shani.bmp")

static void die(const char *what)
{
    fprintf(stderr, "shanios-osk: %s: %s\n", what, strerror(errno));
    exit(1);
}

/* ---------------------------------------------------------------- palette
 * shani-shell's dark tokens (shani/Common/Theme.qml) so boot, greeter, lock
 * and desktop read as one surface: bg, text, accent #ff7f50, and the
 * greeter's glass card / ScreenKeyboard.qml key fills. 0xRRGGBBAA. */
#define C_PANEL     0x1b1614ebu     /* card surface at 92% */
#define C_STROKE    0xf1ebe914u     /* text at 8% */
#define C_KEY       0xf1ebe917u     /* text at 9% */
#define C_KEY_MOD   0xff7f5029u     /* accentSoft */
#define C_KEY_HI    0xff7f50a6u
#define C_CARD      0x1b1614f0u     /* card: a step up from the black */
#define C_FIELD     0xf1ebe90fu     /* text at 6% */
#define C_EDGE      0xf1ebe91au     /* text at 10% */
#define C_TEXT      0xf1ebe9ffu
#define C_ACCENT    0xff7f50ffu

/* ------------------------------------------------------------------- PNG */

static uint32_t crc_table[256];

static void crc_init(void)
{
    for (uint32_t n = 0; n < 256; n++) {
        uint32_t c = n;
        for (int k = 0; k < 8; k++) c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
}

static uint32_t crc_update(uint32_t crc, const uint8_t *b, size_t n)
{
    while (n--) crc = crc_table[(crc ^ *b++) & 0xff] ^ (crc >> 8);
    return crc;
}

static void put32(FILE *f, uint32_t v)
{
    fputc(v >> 24, f); fputc(v >> 16, f); fputc(v >> 8, f); fputc(v, f);
}

static void chunk(FILE *f, const char *type, const uint8_t *data, size_t len)
{
    uint32_t crc = 0xffffffffu;
    put32(f, (uint32_t)len);
    fwrite(type, 1, 4, f);
    crc = crc_update(crc, (const uint8_t *)type, 4);
    if (len) {
        fwrite(data, 1, len, f);
        crc = crc_update(crc, data, len);
    }
    put32(f, crc ^ 0xffffffffu);
}

struct canvas {
    int w, h;
    float *px;                  /* premultiplied RGBA, 0..1 */
};

static struct canvas canvas_new(int w, int h)
{
    struct canvas c = { w, h, calloc((size_t)w * h * 4, sizeof(float)) };
    if (!c.px) die("calloc canvas");
    return c;
}

/* An uncompressed (stored-deflate) PNG: no zlib needed in the initramfs. */
static void canvas_save(struct canvas *c, const char *name)
{
    char path[512];
    size_t raw_len = (size_t)c->h * (1 + (size_t)c->w * 4);
    size_t blocks = raw_len / 65535 + 1;
    size_t z_len = 2 + raw_len + blocks * 5 + 4;
    uint8_t *raw = malloc(raw_len), *z = malloc(z_len), *p;
    uint32_t a = 1, b = 0;
    uint8_t ihdr[13];
    FILE *f;

    if (!raw || !z) die("malloc png");
    p = raw;
    for (int y = 0; y < c->h; y++) {
        *p++ = 0;
        for (int x = 0; x < c->w; x++) {
            float *s = &c->px[((size_t)y * c->w + x) * 4];
            float al = s[3] > 1 ? 1 : s[3];
            for (int i = 0; i < 3; i++) {
                float v = al > 0 ? s[i] / al : 0;
                *p++ = (uint8_t)(v > 1 ? 255 : v * 255 + 0.5f);
            }
            *p++ = (uint8_t)(al * 255 + 0.5f);
        }
    }
    p = z;
    *p++ = 0x78; *p++ = 0x01;
    for (size_t off = 0; off < raw_len || off == 0;) {
        size_t n = raw_len - off > 65535 ? 65535 : raw_len - off;
        *p++ = off + n >= raw_len;
        *p++ = n & 0xff; *p++ = n >> 8;
        *p++ = ~n & 0xff; *p++ = (~n >> 8) & 0xff;
        memcpy(p, raw + off, n);
        p += n;
        off += n;
        if (!n) break;
    }
    for (size_t i = 0; i < raw_len; i++) {
        a = (a + raw[i]) % 65521;
        b = (b + a) % 65521;
    }
    *p++ = b >> 8; *p++ = b; *p++ = a >> 8; *p++ = a;

    snprintf(path, sizeof(path), "%s/%s", RUN_DIR(), name);
    f = fopen(path, "wb");
    if (!f) die(path);
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    ihdr[0] = c->w >> 24; ihdr[1] = c->w >> 16; ihdr[2] = c->w >> 8; ihdr[3] = c->w;
    ihdr[4] = c->h >> 24; ihdr[5] = c->h >> 16; ihdr[6] = c->h >> 8; ihdr[7] = c->h;
    ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    chunk(f, "IHDR", ihdr, 13);
    chunk(f, "IDAT", z, (size_t)(p - z));
    chunk(f, "IEND", NULL, 0);
    fclose(f);
    free(raw);
    free(z);
    free(c->px);
    c->px = NULL;
}

static void blend(struct canvas *c, int x, int y, uint32_t rgba, float cov)
{
    float a = ((rgba & 0xff) / 255.0f) * cov;
    float *d;
    if (x < 0 || y < 0 || x >= c->w || y >= c->h || a <= 0) return;
    d = &c->px[((size_t)y * c->w + x) * 4];
    d[0] = ((rgba >> 24) & 0xff) / 255.0f * a + d[0] * (1 - a);
    d[1] = ((rgba >> 16) & 0xff) / 255.0f * a + d[1] * (1 - a);
    d[2] = ((rgba >> 8) & 0xff) / 255.0f * a + d[2] * (1 - a);
    d[3] = a + d[3] * (1 - a);
}

/* Signed distance from (px,py) to a rounded rectangle. */
static float rrect_sd(float px, float py, float x, float y, float w, float h, float r)
{
    float hw = w / 2, hh = h / 2;
    float qx = fabsf(px - (x + hw)) - (hw - r);
    float qy = fabsf(py - (y + hh)) - (hh - r);
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    float in = qx > qy ? qx : qy;
    return sqrtf(ox * ox + oy * oy) + (in < 0 ? in : 0) - r;
}

static float clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

static void fill_rrect(struct canvas *c, float x, float y, float w, float h,
                       float r, uint32_t rgba)
{
    for (int py = (int)y - 1; py <= (int)(y + h) + 1; py++)
        for (int px = (int)x - 1; px <= (int)(x + w) + 1; px++)
            blend(c, px, py, rgba,
                  clamp01(0.5f - rrect_sd(px + 0.5f, py + 0.5f, x, y, w, h, r)));
}

static void ring_rrect(struct canvas *c, float x, float y, float w, float h,
                       float r, float bw, uint32_t rgba)
{
    for (int py = (int)y - 1; py <= (int)(y + h) + 1; py++)
        for (int px = (int)x - 1; px <= (int)(x + w) + 1; px++) {
            float d = rrect_sd(px + 0.5f, py + 0.5f, x, y, w, h, r);
            blend(c, px, py, rgba, clamp01(0.5f - d) * clamp01(0.5f + d + bw));
        }
}

/* A key cap: a soft drop edge under a rounded face. */
static void draw_key(int w, int h, uint32_t face, const char *name)
{
    struct canvas c = canvas_new(w, h);
    float r = h / 4.0f < 10 ? h / 4.0f : 10;    /* radiusSmall */
    fill_rrect(&c, 0, 0, w, h, r, face);
    canvas_save(&c, name);
}

static void draw_spinner(int s)
{
    struct canvas c = canvas_new(s, s);
    float cx = s / 2.0f, R = s / 2.0f - 1, t = s / 9.0f;
    for (int y = 0; y < s; y++)
        for (int x = 0; x < s; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cx;
            float d = sqrtf(dx * dx + dy * dy);
            float ring = clamp01(0.5f - (d - R)) * clamp01(0.5f + (d - (R - t)));
            float ang = atan2f(dy, dx) / (2 * (float)M_PI) + 0.5f;  /* 0..1 */
            blend(&c, x, y, C_ACCENT, ring * ang * ang);
        }
    canvas_save(&c, "spinner.png");
}

static void draw_keyboard_icon(struct canvas *c, float x, float y, float w, float h,
                               uint32_t col)
{
    float kw = (w - 10) / 6.0f, kh = (h - 10) / 3.5f;
    ring_rrect(c, x, y, w, h, 4, 2, col);
    for (int r = 0; r < 2; r++)
        for (int k = 0; k < 5; k++)
            fill_rrect(c, x + 4 + k * kw * 1.2f, y + 4 + r * kh * 1.25f,
                       kw * 0.8f, kh * 0.8f, 1, col);
    fill_rrect(c, x + w * 0.25f, y + h - 4 - kh * 0.8f, w * 0.5f, kh * 0.8f, 1, col);
}

static void draw_button(int w, int h, int on, const char *name)
{
    struct canvas c = canvas_new(w, h);
    fill_rrect(&c, 0, 0, w, h, h / 2.0f, C_CARD);
    if (on) fill_rrect(&c, 0, 0, w, h, h / 2.0f, C_KEY_MOD);
    ring_rrect(&c, 0, 0, w, h, h / 2.0f, 1, on ? C_ACCENT : C_STROKE);
    draw_keyboard_icon(&c, w / 2.0f - h * 0.45f, h * 0.27f, h * 0.9f, h * 0.46f,
                       on ? C_ACCENT : C_TEXT);
    canvas_save(&c, name);
}

static void draw_simple(int w, int h, float r, uint32_t fill, uint32_t edge,
                        const char *name)
{
    struct canvas c = canvas_new(w, h);
    fill_rrect(&c, 0, 0, w, h, r, fill);
    if (edge) ring_rrect(&c, 0, 0, w, h, r, 2, edge);
    canvas_save(&c, name);
}

static void draw_cursor(int s)
{
    struct canvas c = canvas_new(s, s);
    fill_rrect(&c, 0, 0, s, s, s / 2.0f, 0x000000ccu);
    fill_rrect(&c, 3, 3, s - 6, s - 6, (s - 6) / 2.0f, C_TEXT);
    canvas_save(&c, "cursor.png");
}

/* A Windows BMP (what systemd-stub's splash is): 24/32-bit, BI_RGB or
 * BI_BITFIELDS, bottom-up or top-down. Returns 0 and fills *out. */
static unsigned rd32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (unsigned)p[3] << 24; }
static float chan(unsigned v, unsigned mask)
{
    if (!mask) return 1.0f;
    int sh = 0;
    while (!((mask >> sh) & 1)) sh++;
    return (float)((v & mask) >> sh) / (float)(mask >> sh);
}
static int load_bmp(const char *path, struct canvas *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    if (n < 54 || n > 64L << 20) { fclose(f); return -1; }
    unsigned char *d = malloc((size_t)n);
    if (!d || fread(d, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(d); return -1; }
    fclose(f);
    int ok = -1;
    unsigned off = rd32(d + 10), hsz = rd32(d + 14), comp = rd32(d + 30);
    int w = (int)rd32(d + 18), h = (int)rd32(d + 22), bpp = d[28] | d[29] << 8;
    int topdown = h < 0;
    if (topdown) h = -h;
    unsigned rm = 0xff0000, gm = 0xff00, bm = 0xff, am = bpp == 32 ? 0xff000000u : 0;
    if (comp == 3 && 54 + 16 <= n) {
        rm = rd32(d + 54); gm = rd32(d + 58); bm = rd32(d + 62);
        am = hsz >= 56 ? rd32(d + 66) : 0;
    }
    size_t stride = ((size_t)w * bpp / 8 + 3) & ~(size_t)3;
    if (d[0] == 'B' && d[1] == 'M' && w > 0 && h > 0 && w < 8192 && h < 8192
        && (bpp == 24 || bpp == 32) && (comp == 0 || comp == 3)
        && off + stride * (size_t)h <= (size_t)n) {
        *out = canvas_new(w, h);
        for (int y = 0; y < h; y++) {
            const unsigned char *row = d + off + stride * (size_t)(topdown ? y : h - 1 - y);
            for (int x = 0; x < w; x++) {
                const unsigned char *p = row + (size_t)x * (bpp / 8);
                unsigned v = bpp == 32 ? rd32(p) : (unsigned)(p[0] | p[1] << 8 | p[2] << 16);
                float a = chan(v, am), *q = out->px + ((size_t)y * w + x) * 4;
                q[0] = chan(v, rm) * a; q[1] = chan(v, gm) * a; q[2] = chan(v, bm) * a; q[3] = a;
            }
        }
        ok = 0;
    }
    free(d);
    return ok;
}

static int copy_file(const char *from, const char *name)
{
    char path[512], buf[8192];
    size_t n;
    FILE *in = fopen(from, "rb"), *out;
    if (!in) return -1;
    snprintf(path, sizeof(path), "%s/%s", RUN_DIR(), name);
    out = fopen(path, "wb");
    if (!out) { fclose(in); return -1; }
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, n, out);
    fclose(in);
    fclose(out);
    return 0;
}

/* ------------------------------------------------------------ XKB keymap */

struct xkb_opts { char *layout, *model, *variant, *options; };

static char *trim_quotes(char *s)
{
    char *end;
    while (*s == ' ' || *s == '\t') s++;
    end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n')) end--;
    *end = '\0';
    if (*s == '"' && end - s >= 2 && end[-1] == '"') { s++; end[-1] = '\0'; }
    return s;
}

static void read_xkb_options(struct xkb_opts *o)
{
    FILE *f = fopen(VCONSOLE(), "r");
    char line[512];
    memset(o, 0, sizeof(*o));
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '='), *v;
        if (!eq) continue;
        *eq = '\0';
        v = trim_quotes(eq + 1);
        if (!*v) continue;
        if (!strcmp(line, "XKBLAYOUT")) o->layout = strdup(v);
        else if (!strcmp(line, "XKBMODEL")) o->model = strdup(v);
        else if (!strcmp(line, "XKBVARIANT")) o->variant = strdup(v);
        else if (!strcmp(line, "XKBOPTIONS")) o->options = strdup(v);
    }
    fclose(f);
}

static char layout_name[32] = "us";

static struct xkb_keymap *build_keymap(void)
{
    struct xkb_opts o;
    struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_rule_names names = {0};
    struct xkb_keymap *km;

    if (!ctx) die("xkb_context_new");
    read_xkb_options(&o);
    names.layout = o.layout;
    names.model = o.model;
    names.variant = o.variant;
    names.options = o.options;
    km = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (km && o.layout) {
        /* First layout only: the OSK types group 0. */
        snprintf(layout_name, sizeof(layout_name), "%.*s",
                 (int)strcspn(o.layout, ","), o.layout);
        if (o.variant && *o.variant)
            snprintf(layout_name + strlen(layout_name),
                     sizeof(layout_name) - strlen(layout_name), " %.*s",
                     (int)strcspn(o.variant, ","), o.variant);
    }
    if (!km) {
        /* Unknown layout: Plymouth falls back to the default keymap too. */
        memset(&names, 0, sizeof(names));
        km = xkb_keymap_new_from_names(ctx, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }
    if (!km) die("xkb_keymap_new_from_names");
    return km;
}

/* -------------------------------------------------------- physical layout */

enum kind { K_CHAR, K_BACK, K_ENTER, K_SPACE, K_SHIFT, K_CAPS, K_ALTGR, K_HIDE, K_GAP };

struct spec { int code; enum kind kind; float u; };

struct vkey {
    int code;                   /* evdev code */
    enum kind kind;
    char label[4][16];          /* per level: base, Shift, AltGr, Shift+AltGr */
    int alpha;                  /* Caps Lock acts as Shift */
    float u;
    int x, y, w, h;
};

#define MAX_KEYS 80
static struct vkey keys[MAX_KEYS];
static int key_count;
static int has_altgr;
static int kb_top, kb_unit, kb_h, kb_gap;
static int scr_w = 1920, scr_h = 1080;

static int key_label(struct xkb_keymap *km, int code, int level, char *out, size_t n)
{
    const xkb_keysym_t *syms = NULL;
    int count = xkb_keymap_key_get_syms_by_level(km, code + 8, 0, level, &syms);
    /* Dead keys (fr ^, de ^ and ´, ...) type nothing themselves; show the
     * spacing accent, XKB order dead_grave..dead_ogonek. */
    static const char *dead[] = { "`", "´", "^", "~", "¯", "˘", "˙", "¨", "˚", "˝", "ˇ", "¸", "˛" };
    out[0] = '\0';
    if (count < 1) return 0;
    if (syms[0] >= XKB_KEY_dead_grave && syms[0] <= XKB_KEY_dead_ogonek) {
        snprintf(out, n, "%s", dead[syms[0] - XKB_KEY_dead_grave]);
        return 1;
    }
    if (xkb_keysym_to_utf8(syms[0], out, n) <= 1) { out[0] = '\0'; return 0; }
    if ((unsigned char)out[0] < 0x20 || (unsigned char)out[0] == 0x7f) {
        out[0] = '\0';
        return 0;
    }
    return 1;
}

static void build_keys(void)
{
    static const int r0[] = { 41, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13 };
    static const int r1[] = { 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 43 };
    static const int r2[] = { 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40 };
    static const int r3[] = { 86, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53 };
    struct spec rows[5][16];
    int rn[5] = {0};
    struct xkb_keymap *km = build_keymap();
    char tmp[16];
    int lsgt;

    /* The ISO key between Shift and Z exists only where it types something
     * the rest of the board does not (de "<", fr "<", ...). */
    lsgt = key_label(km, 86, 0, tmp, sizeof(tmp));
    if (lsgt) {
        char other[16];
        for (int code = 2; code < 60; code++)
            for (int l = 0; l < 2; l++)
                if (key_label(km, code, l, other, sizeof(other)) && !strcmp(other, tmp)) lsgt = 0;
    }

    /* Does any key on the board have its own AltGr symbols? (Not the keypad:
     * us gives KP_Multiply a level 3.) Otherwise drop the AltGr key. */
    has_altgr = 0;
    {
        const int *rs[] = { r0, r1, r2, r3 };
        const size_t rl[] = { sizeof(r0) / sizeof(*r0), sizeof(r1) / sizeof(*r1),
                              sizeof(r2) / sizeof(*r2), sizeof(r3) / sizeof(*r3) };
        for (int r = 0; r < 4 && !has_altgr; r++)
            for (size_t i = 0; i < rl[r] && !has_altgr; i++) {
                if (rs[r][i] == 86 && !lsgt) continue;   /* not on the board */
                char b0[16], b1[16];
                key_label(km, rs[r][i], 0, b0, sizeof(b0));
                key_label(km, rs[r][i], 1, b1, sizeof(b1));
                for (int l = 2; l < 4; l++)
                    if (key_label(km, rs[r][i], l, tmp, sizeof(tmp)) &&
                        strcmp(tmp, b0) && strcmp(tmp, b1))
                        has_altgr = 1;
            }
    }
#define ADD(r, c, k, uu) (rows[r][rn[r]++] = (struct spec){ (c), (k), (uu) })
    for (size_t i = 0; i < sizeof(r0) / sizeof(*r0); i++) ADD(0, r0[i], K_CHAR, 1);
    ADD(0, 14, K_BACK, 2);
    ADD(1, 0, K_GAP, 1.5f);
    for (size_t i = 0; i < sizeof(r1) / sizeof(*r1); i++) ADD(1, r1[i], K_CHAR, i == 12 ? 1.5f : 1);
    ADD(2, 0, K_CAPS, 1.75f);
    for (size_t i = 0; i < sizeof(r2) / sizeof(*r2); i++) ADD(2, r2[i], K_CHAR, 1);
    ADD(2, 28, K_ENTER, 2.25f);
    ADD(3, 42, K_SHIFT, lsgt ? 1.25f : 2.25f);
    for (size_t i = lsgt ? 0 : 1; i < sizeof(r3) / sizeof(*r3); i++) ADD(3, r3[i], K_CHAR, 1);
    ADD(3, 54, K_SHIFT, 2.75f);
    ADD(4, 0, K_HIDE, 2.5f);
    ADD(4, 57, K_SPACE, has_altgr ? 10 : 12.5f);
    if (has_altgr) ADD(4, 100, K_ALTGR, 2.5f);
#undef ADD

    /* Geometry: 15 units wide, 5 rows, docked at the bottom. */
    kb_h = scr_h / 13;
    if (kb_h > 72) kb_h = 72;
    if (kb_h < 34) kb_h = 34;
    kb_unit = (scr_w - 24) / 15;
    if (kb_unit > kb_h * 3 / 2) kb_unit = kb_h * 3 / 2;
    kb_gap = kb_unit / 14 < 4 ? 4 : kb_unit / 14;
    kb_top = scr_h - 5 * (kb_h + kb_gap) - kb_gap * 3 - 14;

    key_count = 0;
    for (int r = 0; r < 5; r++) {
        float total = 0;
        int real[16];
        for (int i = 0; i < rn[r]; i++) {
            real[i] = 1;    /* every physical key keeps its place, even blank */
            if (real[i]) total += rows[r][i].u;
        }
        float x = (scr_w - total * kb_unit) / 2.0f;
        int y = kb_top + kb_gap * 2 + r * (kb_h + kb_gap);
        for (int i = 0; i < rn[r]; i++) {
            struct spec *s = &rows[r][i];
            if (!real[i]) continue;
            if (s->kind != K_GAP && key_count < MAX_KEYS) {
                struct vkey *k = &keys[key_count++];
                memset(k, 0, sizeof(*k));
                k->code = s->code;
                k->kind = s->kind;
                k->u = s->u;
                k->x = (int)(x + kb_gap / 2.0f);
                k->y = y;
                k->w = (int)(s->u * kb_unit) - kb_gap;
                k->h = kb_h;
                switch (s->kind) {
                case K_CHAR:
                    for (int l = 0; l < 4; l++)
                        key_label(km, s->code, l, k->label[l], sizeof(k->label[l]));
                    {
                        const xkb_keysym_t *s0 = NULL, *s1 = NULL;
                        if (xkb_keymap_key_get_syms_by_level(km, s->code + 8, 0, 0, &s0) > 0 &&
                            xkb_keymap_key_get_syms_by_level(km, s->code + 8, 0, 1, &s1) > 0)
                            k->alpha = xkb_keysym_to_upper(s0[0]) == s1[0] && s0[0] != s1[0];
                    }
                    break;
                case K_BACK:  strcpy(k->label[0], "Back"); break;
                case K_ENTER: strcpy(k->label[0], "Enter"); break;
                case K_SPACE: snprintf(k->label[0], sizeof(k->label[0]), "%s", layout_name); break;
                case K_SHIFT: strcpy(k->label[0], "Shift"); break;
                case K_CAPS:  strcpy(k->label[0], "Caps"); break;
                case K_ALTGR: strcpy(k->label[0], "AltGr"); break;
                case K_HIDE:  strcpy(k->label[0], "Hide"); break;
                case K_GAP:   break;
                }
                if (s->kind != K_CHAR)
                    for (int l = 1; l < 4; l++) strcpy(k->label[l], k->label[0]);
            }
            x += s->u * kb_unit;
        }
    }
    xkb_keymap_unref(km);
}

/* Which level a key types for the current modifier state. */
static int key_level(const struct vkey *k, int shift, int caps, int altgr)
{
    int s = shift ^ (caps && k->alpha);
    return s + 2 * altgr;
}

/* ----------------------------------------------------------- screen size */

static int read_mode(const char *dir, int *w, int *h)
{
    char path[512], line[64];
    FILE *f;
    snprintf(path, sizeof(path), "/sys/class/drm/%s/status", dir);
    f = fopen(path, "r");
    if (!f) return 0;
    if (!fgets(line, sizeof(line), f) || strncmp(line, "connected", 9)) { fclose(f); return 0; }
    fclose(f);
    snprintf(path, sizeof(path), "/sys/class/drm/%s/modes", dir);
    f = fopen(path, "r");
    if (!f) return 0;
    int ok = fgets(line, sizeof(line), f) && sscanf(line, "%dx%d", w, h) == 2;
    fclose(f);
    return ok;
}

static void screen_size(void)
{
    const char *env = getenv("SHANIOS_OSK_SIZE");
    DIR *d;
    struct dirent *e;
    char line[64];
    FILE *f;
    int found = 0;

    if (env && sscanf(env, "%dx%d", &scr_w, &scr_h) == 2) return;
    /* Plymouth draws on the first connected output; prefer the panel. */
    d = opendir("/sys/class/drm");
    if (d) {
        while ((e = readdir(d)) && !found)
            if (strstr(e->d_name, "-eDP-") || strstr(e->d_name, "-DSI-"))
                found = read_mode(e->d_name, &scr_w, &scr_h);
        rewinddir(d);
        while ((e = readdir(d)) && !found)
            if (!strncmp(e->d_name, "card", 4) && strchr(e->d_name, '-'))
                found = read_mode(e->d_name, &scr_w, &scr_h);
        closedir(d);
    }
    if (found) return;
    f = fopen("/sys/class/graphics/fb0/virtual_size", "r");
    if (f) {
        if (fgets(line, sizeof(line), f)) sscanf(line, "%d,%d", &scr_w, &scr_h);
        fclose(f);
    }
}

/* ------------------------------------------------------------- generator */

static void sstr(FILE *f, const char *s)
{
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') fputc('\\', f);
        fputc(*p, f);
    }
    fputc('"', f);
}

/* The theme script. Fixed parts are one literal; per-screen and per-layout
 * values are emitted above it as globals. */
static const char *theme_body =
"# Colours: shani-shell dark tokens. Font: Inter (the shell's), pango falls back.\n"
"TX_R = 0.945; TX_G = 0.922; TX_B = 0.914;\n"
"DM_R = 0.706; DM_G = 0.639; DM_B = 0.612;\n"
"AC_R = 1.0;   AC_G = 0.498; AC_B = 0.314;\n"
"# Flat black: systemd-stub fills the screen black behind the firmware logo,\n"
"# so the splash starts on the same background and nothing flashes.\n"
"Window.SetBackgroundTopColor(0, 0, 0);\n"
"Window.SetBackgroundBottomColor(0, 0, 0);\n"
"Plymouth.SetRefreshRate(50);\n"
"SW = Window.GetWidth(); SH = Window.GetHeight();\n"
"DX = Math.Int((SW - GEN_W) / 2); DY = SH - GEN_H;\n"
"F_TITLE = \"Inter Light 26\"; F_TEXT = \"Inter 13\"; F_SMALL = \"Inter 11\";\n"
"for (i = 0; i < 10; i++) digit[\"\" + i] = i;\n"
"\n"
"# ---- logo, spinner, messages\n"
"logo_image = Image(\"logo.png\");\n"
"# logo.png is the UKI's firmware splash (splash-shani.bmp). systemd-stub draws\n"
"# it unscaled at the screen centre, so the boot logo stays exactly there and\n"
"# Plymouth taking over does not move it. The prompt uses a smaller copy.\n"
"if (logo_image) { if (logo_image.GetWidth() > SW * 0.9) logo_image = logo_image.Scale(SW * 0.9, logo_image.GetHeight() * SW * 0.9 / logo_image.GetWidth()); }\n"
"else logo_image = Image.Text(\"Shani OS\", TX_R, TX_G, TX_B, 1, \"Inter Bold 36\");\n"
"logo_small = logo_image.Scale(Math.Int(logo_image.GetWidth() * 0.55), Math.Int(logo_image.GetHeight() * 0.55));\n"
"logo = Sprite(logo_image);\n"
"spinner_image = Image(\"spinner.png\");\n"
"spinner = Sprite(spinner_image);\n"
"angle = 0;\n"
"message = Sprite(); message.SetZ(10);\n"
"title = Sprite(); subtitle = Sprite();\n"
"bar_bg = Sprite(Image(\"bar_bg.png\")); bar_bg.SetOpacity(0);\n"
"bar_fg_image = Image(\"bar_fg.png\");\n"
"bar_fg = Sprite(); bar_fg.SetOpacity(0);\n"
"\n"
"# ---- passphrase card (greeter/shell.qml card + field)\n"
"card_image = Image(\"card.png\");\n"
"CW = card_image.GetWidth(); CH = card_image.GetHeight();\n"
"FIELD_X = 20; FIELD_Y = CH - 62; FIELD_W = CW - 40; FIELD_H = 42;\n"
"card = Sprite(card_image); card.SetOpacity(0);\n"
"bullet_image = Image(\"bullet.png\");\n"
"BULLET_STEP = bullet_image.GetWidth() + 8;\n"
"MAX_BULLETS = Math.Int((FIELD_W - 90) / BULLET_STEP);\n"
"for (i = 0; i < MAX_BULLETS; i++) { bullet[i] = Sprite(bullet_image); bullet[i].SetOpacity(0); }\n"
"prompt = Sprite(); prompt.SetOpacity(0);\n"
"caps = Sprite(Image.Text(\"Caps Lock is on\", 0.878, 0.686, 0.408, 1, F_SMALL)); caps.SetOpacity(0);\n"
"layout = Sprite(); layout.SetOpacity(0);\n"
"button_off = Image(\"button.png\"); button_on = Image(\"button_on.png\");\n"
"button = Sprite(button_off); button.SetPosition(DX + OSK_BTN_X, OSK_BTN_Y, 20); button.SetOpacity(0);\n"
"cursor = Sprite(Image(\"cursor.png\")); cursor.SetZ(100); cursor.SetOpacity(0);\n"
"\n"
"# ---- keyboard (ScreenKeyboard.qml look)\n"
"panel = Sprite(Image(\"panel.png\")); panel.SetPosition(DX, DY + KB_TOP, 30); panel.SetOpacity(0);\n"
"for (i = 0; i < key_count; i++) {\n"
"  key_bg[i] = Sprite(Image(key_img[i])); key_bg[i].SetPosition(DX + key_x[i], DY + key_y[i], 31); key_bg[i].SetOpacity(0);\n"
"  key_hi_image[i] = Image(key_hi[i]); key_lo_image[i] = Image(key_img[i]);\n"
"  r = TX_R; g = TX_G; b = TX_B;\n"
"  if (key_kind[i] == \"space\") { r = DM_R; g = DM_G; b = DM_B; }\n"
"  else if (key_kind[i] != \"char\") { r = AC_R; g = AC_G; b = AC_B; }\n"
"  for (l = 0; l < 4; l++) {\n"
"    if (key_label[i][l] != \"\") key_text[i][l] = Image.Text(key_label[i][l], r, g, b, 1, key_font[i]);\n"
"  }\n"
"  key_fg[i] = Sprite(); key_fg[i].SetZ(32); key_fg[i].SetOpacity(0);\n"
"  key_flash[i] = 0;\n"
"}\n"
"osk_on = 0; has_pointer = 0; in_password = 0; under = 0;\n"
"m_shift = 0; m_caps = 0; m_altgr = 0;\n"
"\n"
"fun center_x(img) { return Math.Int(SW / 2 - img.GetWidth() / 2); }\n"
"\n"
"fun key_lit(i) {\n"
"  if (key_flash[i] > 0) return 1;\n"
"  if (key_kind[i] == \"shift\" && m_shift) return 1;\n"
"  if (key_kind[i] == \"caps\" && m_caps) return 1;\n"
"  if (key_kind[i] == \"altgr\" && m_altgr) return 1;\n"
"  return 0;\n"
"}\n"
"\n"
"fun key_paint(i) {\n"
"  if (key_lit(i)) key_bg[i].SetImage(key_hi_image[i]); else key_bg[i].SetImage(key_lo_image[i]);\n"
"  s = m_shift; if (m_caps && key_alpha[i]) s = 1 - s;\n"
"  lv = s + 2 * m_altgr;\n"
"  img = key_text[i][lv];\n"
"  if (!img) { key_fg[i].SetOpacity(0); return; }\n"
"  key_fg[i].SetImage(img);\n"
"  key_fg[i].SetPosition(DX + key_x[i] + Math.Int((key_w[i] - img.GetWidth()) / 2), DY + key_y[i] + Math.Int((key_h[i] - img.GetHeight()) / 2), 32);\n"
"  key_fg[i].SetOpacity(osk_on);\n"
"}\n"
"\n"
"fun layout_screen() {\n"
"  # Boot: logo + spinner at the optical centre. Prompt: the card sits where\n"
"  # the greeter's does (8% below centre), or above the docked keyboard.\n"
"  if (in_password) {\n"
"    cy = Math.Int(SH * 0.58 - CH / 2);\n"
"    if (osk_on && cy + CH > DY + KB_TOP - 28) cy = DY + KB_TOP - 28 - CH;\n"
"    cx = center_x(card_image);\n"
"    card.SetPosition(cx, cy, 40);\n"
"    for (i = 0; i < MAX_BULLETS; i++) bullet[i].SetPosition(cx + FIELD_X + 18 + i * BULLET_STEP, cy + FIELD_Y + Math.Int((FIELD_H - bullet_image.GetHeight()) / 2), 41);\n"
"    pi = prompt.GetImage();\n"
"    if (pi) prompt.SetPosition(center_x(pi), cy + Math.Int((FIELD_Y - pi.GetHeight()) / 2), 41);\n"
"    caps.SetPosition(center_x(caps.GetImage()), cy + CH + 12, 40);\n"
"    li = layout.GetImage();\n"
"    if (li) layout.SetPosition(cx + FIELD_X + FIELD_W - li.GetWidth() - 16, cy + FIELD_Y + Math.Int((FIELD_H - li.GetHeight()) / 2), 41);\n"
"    li = logo_small;\n"
"    lh = li.GetHeight();\n"
"    ly = Math.Int(cy / 2 - lh / 2);\n"
"    if (ly < 12) ly = -1000;\n"
"  } else {\n"
"    li = logo_image;\n"
"    lh = li.GetHeight();\n"
"    ly = Math.Int(SH / 2 - lh / 2);\n"
"  }\n"
"  logo.SetImage(li);\n"
"  logo.SetPosition(center_x(li), ly, 5);\n"
"  sy = ly + lh + 40;\n"
"  if (!in_password && under > 0) sy = under + 32;   # below a mode title\n"
"  spinner.SetPosition(Math.Int(SW / 2 - spinner_image.GetWidth() / 2), sy, 5);\n"
"  spinner.SetOpacity(!in_password);\n"
"  message.SetPosition(message.GetX(), Math.Int(SH - 56), 10);\n"
"  message.SetOpacity(!(osk_on && in_password));\n"
"}\n"
"\n"
"fun osk_set(on) {\n"
"  osk_on = on;\n"
"  panel.SetOpacity(on);\n"
"  if (on) button.SetImage(button_on); else button.SetImage(button_off);\n"
"  for (i = 0; i < key_count; i++) { key_bg[i].SetOpacity(on); key_paint(i); }\n"
"  layout_screen();\n"
"}\n"
"\n"
"fun num_at(text, from, count) {\n"
"  n = 0; t = String(text);\n"
"  for (c = 0; c < count; c++) { d = digit[t.CharAt(from + c)]; if (d) n = n * 10 + d; else n = n * 10; }\n"
"  return n;\n"
"}\n"
"\n"
"# Control strings from the shanios-osk helper (plymouth display-message).\n"
"fun control(text) {\n"
"  head = String(text).SubString(0, 4);\n"
"  if (head == \"OSKS\") { osk_set(String(text).CharAt(4) == \"1\"); return 1; }\n"
"  if (head == \"OSKB\") { has_pointer = String(text).CharAt(4) == \"1\"; if (in_password && has_pointer) button.SetOpacity(1); return 1; }\n"
"  if (head == \"OSKM\") {\n"
"    m_shift = String(text).CharAt(4) == \"1\"; m_caps = String(text).CharAt(5) == \"1\"; m_altgr = String(text).CharAt(6) == \"1\";\n"
"    for (i = 0; i < key_count; i++) key_paint(i);\n"
"    return 1;\n"
"  }\n"
"  if (head == \"OSKP\") { i = num_at(text, 4, 3); if (i < key_count) { key_flash[i] = 8; key_paint(i); } return 1; }\n"
"  if (head == \"OSKC\") {\n"
"    cursor.SetPosition(DX + num_at(text, 4, 5) - 9, DY + num_at(text, 9, 5) - 9, 100);\n"
"    cursor.SetOpacity(1); return 1;\n"
"  }\n"
"  return 0;\n"
"}\n"
"\n"
"fun message_callback(text) {\n"
"  if (control(text)) return;\n"
"  message.SetImage(Image.Text(text, DM_R, DM_G, DM_B, 1, F_SMALL));\n"
"  message.SetX(center_x(message.GetImage()));\n"
"  layout_screen();\n"
"}\n"
"fun hide_message_callback(text) { message.SetOpacity(0); }\n"
"\n"
"fun refresh_callback() {\n"
"  if (spinner.GetOpacity() > 0) { angle += 0.11; spinner.SetImage(spinner_image.Rotate(angle)); }\n"
"  for (i = 0; i < key_count; i++) if (key_flash[i] > 0) { key_flash[i]--; if (key_flash[i] == 0) key_paint(i); }\n"
"}\n"
"\n"
"mode = Plymouth.GetMode();\n"
"# A mode title stacks under the centred logo: title, subtitle, progress\n"
"# track, then the spinner (layout_screen reads `under`).\n"
"fun show_title(t, s) {\n"
"  ty = Math.Int(SH / 2 + logo_image.GetHeight() / 2) + 32;\n"
"  ti = Image.Text(t, TX_R, TX_G, TX_B, 1, F_TITLE);\n"
"  title.SetImage(ti);\n"
"  title.SetPosition(center_x(ti), ty, 5);\n"
"  under = ty + ti.GetHeight();\n"
"  # Image.Text(\"\") is NULL: no subtitle at shutdown/reboot.\n"
"  if (s == \"\") subtitle.SetOpacity(0);\n"
"  else {\n"
"    si = Image.Text(s, DM_R, DM_G, DM_B, 1, F_TEXT);\n"
"    subtitle.SetImage(si);\n"
"    subtitle.SetPosition(center_x(si), under + 10, 5);\n"
"    under = under + 10 + si.GetHeight();\n"
"    bar_bg.SetPosition(center_x(bar_bg.GetImage()), under + 24, 5);\n"
"    bar_bg.SetOpacity(1);\n"
"    under = under + 24 + bar_bg.GetImage().GetHeight();\n"
"  }\n"
"  layout_screen();\n"
"}\n"
"fun mode_changed() {\n"
"  mode = Plymouth.GetMode();\n"
"  under = 0; title.SetOpacity(1); subtitle.SetOpacity(1); bar_fg.SetOpacity(0); bar_bg.SetOpacity(0);\n"
"  if (mode == \"updates\") show_title(\"Installing updates\", \"Do not turn off your computer\");\n"
"  if (mode == \"system-upgrade\") show_title(\"Upgrading system\", \"Do not turn off your computer\");\n"
"  if (mode == \"firmware-upgrade\") show_title(\"Updating firmware\", \"Do not turn off your computer\");\n"
"  if (mode == \"system-reset\") show_title(\"Resetting system\", \"Do not turn off your computer\");\n"
"  if (mode == \"shutdown\") show_title(\"Shutting down\", \"\");\n"
"  if (mode == \"reboot\") show_title(\"Restarting\", \"\");\n"

"}\n"
"mode_changed();\n"
"\n"
"fun system_update_callback(progress) {\n"
"  mode_changed();\n"
"  w = Math.Int(bar_bg.GetImage().GetWidth() * progress / 100);\n"
"  if (w < 1) w = 1;\n"
"  bar_fg.SetImage(bar_fg_image.Scale(w, bar_fg_image.GetHeight()));\n"
"  bar_fg.SetPosition(bar_bg.GetX(), bar_bg.GetY(), 6); bar_fg.SetOpacity(1);\n"
"}\n"
"# Unit names (systemd status) are noise on a splash; Esc shows the log.\n"
"fun update_status_callback(status) { }\n"
"fun boot_progress_callback(duration, progress) { }\n"
"\n"
"fun display_password_callback(prompt_text, bullets) {\n"
"  first = !in_password;\n"
"  in_password = 1;\n"
"  if (prompt_text == \"\") prompt_text = \"Enter passphrase\";\n"
"  pi = Image.Text(prompt_text, TX_R, TX_G, TX_B, 1, F_TEXT);\n"
"  if (pi.GetWidth() > CW - 40) pi = pi.Scale(CW - 40, pi.GetHeight() * (CW - 40) / pi.GetWidth());\n"
"  prompt.SetImage(pi); prompt.SetOpacity(1);\n"
"  card.SetOpacity(1);\n"
"  shown = bullets; if (shown > MAX_BULLETS) shown = MAX_BULLETS;\n"
"  for (i = 0; i < MAX_BULLETS; i++) bullet[i].SetOpacity(i < shown);\n"
"  kl = Plymouth.GetKeyboardLayout();\n"
"  if (!kl) kl = LAYOUT_NAME;\n"
"  layout.SetImage(Image.Text(kl, DM_R, DM_G, DM_B, 1, F_SMALL)); layout.SetOpacity(1);\n"
"  caps.SetOpacity(Plymouth.GetCapslockState());\n"
"  if (has_pointer) button.SetOpacity(1);\n"
"  if (first) osk_set(osk_on); else layout_screen();\n"
"}\n"
"\n"
"fun display_normal_callback() {\n"
"  in_password = 0;\n"
"  card.SetOpacity(0); prompt.SetOpacity(0); caps.SetOpacity(0); layout.SetOpacity(0);\n"
"  button.SetOpacity(0); cursor.SetOpacity(0);\n"
"  for (i = 0; i < MAX_BULLETS; i++) bullet[i].SetOpacity(0);\n"
"  osk_set(0);\n"
"}\n"
"\n"
"fun quit_callback() {\n"
"  logo.SetOpacity(0); spinner.SetOpacity(0); message.SetOpacity(0);\n"
"  display_normal_callback();\n"
"}\n"
"\n"
"Plymouth.SetRefreshFunction(refresh_callback);\n"
"Plymouth.SetBootProgressFunction(boot_progress_callback);\n"
"Plymouth.SetDisplayMessageFunction(message_callback);\n"
"Plymouth.SetHideMessageFunction(hide_message_callback);\n"
"Plymouth.SetUpdateStatusFunction(update_status_callback);\n"
"Plymouth.SetSystemUpdateFunction(system_update_callback);\n"
"Plymouth.SetDisplayPasswordFunction(display_password_callback);\n"
"Plymouth.SetDisplayNormalFunction(display_normal_callback);\n"
"Plymouth.SetQuitFunction(quit_callback);\n"
"layout_screen();\n";

#define OSK_BTN_W 76
#define OSK_BTN_H 44
#define OSK_BTN_X (scr_w - OSK_BTN_W - 24)
#define OSK_BTN_Y 24

static const char *kind_name(enum kind k)
{
    switch (k) {
    case K_SHIFT: return "shift";
    case K_CAPS:  return "caps";
    case K_ALTGR: return "altgr";
    case K_CHAR:  return "char";
    case K_SPACE: return "space";
    default:      return "special";
    }
}

static void generate(void)
{
    char path[512], name[64];
    int widths[MAX_KEYS], nw = 0;
    FILE *f;

    crc_init();
    if (mkdir(RUN_DIR(), 0700) && errno != EEXIST) die("mkdir run dir");
    screen_size();
    build_keys();

    /* Artwork, sized for this screen. */
    for (int i = 0; i < key_count; i++) {
        int seen = 0;
        for (int j = 0; j < nw; j++) if (widths[j] == keys[i].w) seen = 1;
        if (seen) continue;
        widths[nw++] = keys[i].w;
        snprintf(name, sizeof(name), "key%d.png", keys[i].w);
        draw_key(keys[i].w, kb_h, C_KEY, name);
        snprintf(name, sizeof(name), "mod%d.png", keys[i].w);
        draw_key(keys[i].w, kb_h, C_KEY_MOD, name);
        snprintf(name, sizeof(name), "hi%d.png", keys[i].w);
        draw_key(keys[i].w, kb_h, C_KEY_HI, name);
    }
    {
        /* ScreenKeyboard.qml: floating glass panel, 10 px margins, radius 22. */
        struct canvas c = canvas_new(scr_w, scr_h - kb_top);
        fill_rrect(&c, 10, 0, scr_w - 20, scr_h - kb_top - 10, 22, C_PANEL);
        ring_rrect(&c, 10, 0, scr_w - 20, scr_h - kb_top - 10, 22, 1, C_STROKE);
        canvas_save(&c, "panel.png");
    }
    {
        /* The greeter's card (greeter/shell.qml): 380 wide, radius 22, with
         * its 42-high, 12-radius field focused (accent border); the prompt
         * text is drawn over it. FIELD_* in the script must match. */
        int cw = scr_w - 32 < 380 ? scr_w - 32 : 380, ch = 120;
        struct canvas c = canvas_new(cw, ch);
        fill_rrect(&c, 0, 0, cw, ch, 22, C_CARD);
        ring_rrect(&c, 0, 0, cw, ch, 22, 1, C_STROKE);
        fill_rrect(&c, 20, ch - 20 - 42, cw - 40, 42, 12, C_FIELD);
        ring_rrect(&c, 20, ch - 20 - 42, cw - 40, 42, 12, 1, C_ACCENT);
        canvas_save(&c, "card.png");
    }
    draw_simple(10, 10, 5, C_TEXT, 0, "bullet.png");
    draw_simple(320, 4, 2, C_EDGE, 0, "bar_bg.png");
    draw_simple(2, 4, 0, C_ACCENT, 0, "bar_fg.png");
    draw_spinner(44);
    draw_button(OSK_BTN_W, OSK_BTN_H, 0, "button.png");
    draw_button(OSK_BTN_W, OSK_BTN_H, 1, "button_on.png");
    draw_cursor(18);
    {
        const char *src = LOGO_SRC();
        size_t l = strlen(src);
        struct canvas lc;
        int bad;
        if (l > 4 && !strcasecmp(src + l - 4, ".bmp")) {
            bad = load_bmp(src, &lc);
            if (!bad) { canvas_save(&lc, "logo.png"); free(lc.px); }
        } else {
            bad = copy_file(src, "logo.png");
        }
        if (bad) fprintf(stderr, "shanios-osk: no logo at %s, using text\n", src);
    }

    snprintf(path, sizeof(path), "%s/generated.script", RUN_DIR());
    f = fopen(path, "w");
    if (!f) die("open generated.script");
    fprintf(f, "# Generated by shanios-osk --generate. Do not edit.\n");
    fprintf(f, "GEN_W = %d; GEN_H = %d; KB_TOP = %d; OSK_BTN_X = %d; OSK_BTN_Y = %d;\n",
            scr_w, scr_h, kb_top, OSK_BTN_X, OSK_BTN_Y);
    fprintf(f, "LAYOUT_NAME = "); sstr(f, layout_name); fprintf(f, ";\n");
    fprintf(f, "key_count = %d;\n", key_count);
    for (int i = 0; i < key_count; i++) {
        struct vkey *k = &keys[i];
        fprintf(f, "key_x[%d] = %d; key_y[%d] = %d; key_w[%d] = %d; key_h[%d] = %d;\n",
                i, k->x, i, k->y, i, k->w, i, k->h);
        fprintf(f, "key_img[%d] = \"%s%d.png\"; key_hi[%d] = \"hi%d.png\";\n",
                i, k->kind == K_CHAR || k->kind == K_SPACE ? "key" : "mod", k->w, i, k->w);
        fprintf(f, "key_kind[%d] = \"%s\"; key_alpha[%d] = %d;\n",
                i, kind_name(k->kind), i, k->alpha);
        fprintf(f, "key_font[%d] = \"%s\";\n", i, k->kind == K_CHAR ? "Inter 18" : "Inter 12");
        for (int l = 0; l < 4; l++) {
            fprintf(f, "key_label[%d][%d] = ", i, l);
            sstr(f, k->label[l]);
            fprintf(f, ";\n");
        }
    }
    fputs(theme_body, f);
    fclose(f);
    printf("shanios-osk: generated %d keys (%s), %dx%d\n", key_count, layout_name, scr_w, scr_h);
}

/* Key geometry for test robots: what to click for each character. */
static void print_layout(void)
{
    printf("# shanios-osk layout %dx%d %s\n", scr_w, scr_h, layout_name);
    printf("button\t%d\t%d\n", OSK_BTN_X + OSK_BTN_W / 2, OSK_BTN_Y + OSK_BTN_H / 2);
    for (int i = 0; i < key_count; i++) {
        struct vkey *k = &keys[i];
        int cx = k->x + k->w / 2, cy = k->y + k->h / 2;
        if (k->kind == K_CHAR) {
            for (int l = 0; l < 4; l++)
                if (k->label[l][0])
                    printf("char\t%s\t%d\t%d\t%d\n", k->label[l], cx, cy, l);
        } else if (k->kind == K_SPACE) {
            printf("char\t \t%d\t%d\t0\n", cx, cy);
        } else {
            printf("%s\t%d\t%d\n", k->kind == K_BACK ? "back" : k->kind == K_ENTER ? "enter" :
                   k->kind == K_HIDE ? "hide" : kind_name(k->kind), cx, cy);
        }
    }
}

/* ----------------------------------------------------------------- serve */

static int cmdline_has(const char *arg)
{
    char line[4096], needle[80];
    FILE *f = fopen("/proc/cmdline", "r");
    if (!f) return 0;
    line[0] = ' ';
    if (!fgets(line + 1, sizeof(line) - 2, f)) { fclose(f); return 0; }
    fclose(f);
    line[strcspn(line, "\n")] = ' ';
    snprintf(needle, sizeof(needle), " %s ", arg);
    return strstr(line, needle) != NULL;
}

/* Keys go into uinput, which reaches whatever reads input: only type while
 * plymouthd is the thing on screen, never into a running desktop. */
static int plymouth_alive(void)
{
    static long checked = -100000;
    static int alive;
    struct timespec ts;
    long now;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    now = ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
    if (now - checked < 1000) return alive;
    checked = now;
    pid_t pid = fork();
    if (pid == 0) {
        int dev = open("/dev/null", O_WRONLY);
        if (dev >= 0) { dup2(dev, 1); dup2(dev, 2); }
        execlp("plymouth", "plymouth", "--ping", (char *)NULL);
        _exit(1);
    }
    int st = 1;
    if (pid > 0) waitpid(pid, &st, 0);
    alive = pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    return alive;
}

static int password_pending(void)
{
    DIR *d = opendir("/run/systemd/ask-password");
    struct dirent *e;
    int n = 0;
    if (!d) return 0;
    while ((e = readdir(d)))
        if (!strncmp(e->d_name, "ask.", 4)) { n = 1; break; }
    closedir(d);
    return n && plymouth_alive();
}

/* Script themes have no file I/O and no pointer events, so a control string
 * through `plymouth display-message` is the channel to the theme. */
/* --replay (tests): control strings and key taps are printed, not sent. */
static int replay;

static void send_control(const char *fmt, ...)
{
    char text[64], arg[96];
    va_list ap;
    pid_t pid;

    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    if (replay) { printf("%s\n", text); return; }
    snprintf(arg, sizeof(arg), "--text=%s", text);
    pid = fork();
    if (pid == 0) {
        int dev = open("/dev/null", O_WRONLY);
        if (dev >= 0) { dup2(dev, 1); dup2(dev, 2); }
        execlp("plymouth", "plymouth", "display-message", arg, (char *)NULL);
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);   /* keep messages in order */
}

static int open_uinput(void)
{
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    struct uinput_setup us;
    if (fd < 0) die("open /dev/uinput");
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0) die("UI_SET_EVBIT");
    for (int code = 1; code < 128; code++)
        if (ioctl(fd, UI_SET_KEYBIT, code) < 0) die("UI_SET_KEYBIT");
    memset(&us, 0, sizeof(us));
    us.id.bustype = BUS_VIRTUAL;
    us.id.vendor = 0x5348;
    us.id.product = 0x4b42;
    snprintf(us.name, sizeof(us.name), "Shani OS Boot Keyboard");
    if (ioctl(fd, UI_DEV_SETUP, &us) < 0) die("UI_DEV_SETUP");
    if (ioctl(fd, UI_DEV_CREATE) < 0) die("UI_DEV_CREATE");
    return fd;
}

static void emit(int fd, int type, int code, int value)
{
    struct input_event ev;
    if (fd < 0) return;                 /* SHANIOS_OSK_NO_UINPUT (tests) */
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    if (write(fd, &ev, sizeof(ev)) != (ssize_t)sizeof(ev)) die("write uinput");
}

static void tap(int fd, int code, int level)
{
    if (replay) { printf("TAP %d %d\n", code, level); return; }
    if (level & 1) emit(fd, EV_KEY, KEY_LEFTSHIFT, 1);
    if (level & 2) emit(fd, EV_KEY, KEY_RIGHTALT, 1);
    emit(fd, EV_KEY, code, 1);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    emit(fd, EV_KEY, code, 0);
    if (level & 2) emit(fd, EV_KEY, KEY_RIGHTALT, 0);
    if (level & 1) emit(fd, EV_KEY, KEY_LEFTSHIFT, 0);
    emit(fd, EV_SYN, SYN_REPORT, 0);
}

struct osk_state { int shown, shift, caps, altgr; };

static void send_mods(struct osk_state *s)
{
    send_control("OSKM%d%d%d", s->shift, s->caps, s->altgr);
}

static void click_at(int uinput, int x, int y, struct osk_state *s)
{
    if (x >= OSK_BTN_X && x < OSK_BTN_X + OSK_BTN_W && y >= OSK_BTN_Y && y < OSK_BTN_Y + OSK_BTN_H) {
        s->shown = !s->shown;
        send_control("OSKS%d", s->shown);
        return;
    }
    if (!s->shown) return;
    for (int i = 0; i < key_count; i++) {
        struct vkey *k = &keys[i];
        /* Hit boxes include half the gap, so no tap falls between keys. */
        if (x < k->x - kb_gap / 2 || x >= k->x + k->w + (kb_gap + 1) / 2 ||
            y < k->y - kb_gap / 2 || y >= k->y + k->h + (kb_gap + 1) / 2)
            continue;
        switch (k->kind) {
        case K_SHIFT: s->shift = !s->shift; send_mods(s); return;
        case K_CAPS:  s->caps = !s->caps; send_mods(s); return;
        case K_ALTGR: s->altgr = !s->altgr; send_mods(s); return;
        case K_HIDE:  s->shown = 0; send_control("OSKS0"); return;
        case K_CHAR: {
            int lv = key_level(k, s->shift, s->caps, s->altgr);
            if (!k->label[lv][0]) return;          /* nothing on that level */
            tap(uinput, k->code, lv);
            break;
        }
        default:
            tap(uinput, k->code, 0);
            break;
        }
        send_control("OSKP%03d", i);
        if (k->kind == K_CHAR && (s->shift || s->altgr)) {
            s->shift = s->altgr = 0;                /* one-shot, like a phone */
            send_mods(s);
        }
        return;
    }
}

static int test_bit(const unsigned char *bits, int bit)
{
    return bits[bit / 8] & (1 << (bit % 8));
}

/* Pointing devices. Ranked for the auto-shown keyboard only: every device
 * found is used at once (a laptop's touchscreen, touchpad and a USB mouse
 * all work together), and new ones are picked up while the prompt is up. */
enum ptr { P_NONE, P_TOUCH, P_TABLET, P_TOUCHPAD, P_MOUSE };

/* Decide what an evdev device is from its capability bits. Pure, so the
 * replay test exercises the same decision as a real boot.
 *  - touchscreen: absolute and INPUT_PROP_DIRECT (a tap lands where it is)
 *  - touchpad: absolute, not direct, with a finger tool or INPUT_PROP_POINTER
 *    (the finger moves a cursor; it is not a position on the screen)
 *  - tablet: absolute, not direct, no finger tool (QEMU's usb-tablet, a pen)
 *  - mouse: relative X/Y and a left button (also TrackPoints, PS/2 pads) */
static enum ptr classify(const unsigned char *ev, const unsigned char *abs,
                         const unsigned char *rel, const unsigned char *key,
                         const unsigned char *props)
{
    int has_abs = test_bit(ev, EV_ABS) && test_bit(abs, ABS_X) && test_bit(abs, ABS_Y);
    int has_mt = test_bit(ev, EV_ABS) && test_bit(abs, ABS_MT_POSITION_X) &&
                 test_bit(abs, ABS_MT_POSITION_Y);
    int button = test_bit(key, BTN_LEFT) || test_bit(key, BTN_TOUCH);

    if ((has_abs || has_mt) && test_bit(props, INPUT_PROP_DIRECT))
        return P_TOUCH;
    if (has_abs && button &&
        (test_bit(key, BTN_TOOL_FINGER) || test_bit(props, INPUT_PROP_POINTER)))
        return P_TOUCHPAD;
    if (has_abs && button)
        return P_TABLET;
    if (test_bit(ev, EV_REL) && test_bit(rel, REL_X) && test_bit(rel, REL_Y) &&
        test_bit(key, BTN_LEFT))
        return P_MOUSE;
    return P_NONE;
}

struct pdev {
    int fd;
    dev_t rdev;
    enum ptr kind;
    int min_x, max_x, min_y, max_y;
    int ax, ay;              /* last absolute position, device units */
    int down;                /* touch/tablet: 2 = pressed, fire at SYN */
    /* touchpad */
    int touching, based, bx, by, travel, clicked;
    long touch_ms;
};

#define MAX_PDEV 16
static struct pdev pdevs[MAX_PDEV];
static int npdev;
static int cur_x, cur_y;     /* the one cursor every relative device moves */
static long cursor_sent_ms = -1000;

static int scale(int v, int lo, int hi, int out)
{
    if (hi <= lo) return 0;
    long r = (long)(v - lo) * out / (hi - lo + 1);
    return r < 0 ? 0 : r >= out ? out - 1 : (int)r;
}

static long ev_ms(const struct input_event *ev)
{
    return ev->input_event_sec * 1000L + ev->input_event_usec / 1000L;
}

static void move_cursor(int dx, int dy, long t, int force)
{
    cur_x += dx;
    cur_y += dy;
    cur_x = cur_x < 0 ? 0 : cur_x >= scr_w ? scr_w - 1 : cur_x;
    cur_y = cur_y < 0 ? 0 : cur_y >= scr_h ? scr_h - 1 : cur_y;
    /* Each control string is a fork+exec of plymouth: 25 a second at most. */
    if (force || t - cursor_sent_ms >= 40) {
        send_control("OSKC%05d%05d", cur_x, cur_y);
        cursor_sent_ms = t;
    }
}

static void click_cursor(int uinput, struct osk_state *st, long t)
{
    move_cursor(0, 0, t, 1);              /* the cursor is where the click is */
    click_at(uinput, cur_x, cur_y, st);
}

/* One evdev event from device d. pending = a passphrase prompt is up. */
static void pointer_event(struct pdev *d, const struct input_event *ev, int pending,
                          int uinput, struct osk_state *st)
{
    long t = ev_ms(ev);

    if (d->kind == P_MOUSE) {
        if (!pending) return;
        if (ev->type == EV_REL && ev->code == REL_X) move_cursor(ev->value, 0, t, 0);
        else if (ev->type == EV_REL && ev->code == REL_Y) move_cursor(0, ev->value, t, 0);
        else if (ev->type == EV_KEY && ev->code == BTN_LEFT && ev->value == 1)
            click_cursor(uinput, st, t);
        return;
    }

    if (d->kind == P_TOUCHPAD) {
        /* Relative motion from finger travel, the way a desktop moves a
         * cursor: the pad's full width moves it across the whole screen.
         * A physical press (clickpad) clicks; so does a short, still tap. */
        if (ev->type == EV_ABS && ev->code == ABS_X) d->ax = ev->value;
        else if (ev->type == EV_ABS && ev->code == ABS_Y) d->ay = ev->value;
        else if (ev->type == EV_KEY && ev->code == BTN_TOUCH) {
            if (ev->value == 1 && !d->touching) {
                d->touching = 1; d->based = 0; d->travel = 0; d->clicked = 0;
                d->touch_ms = t;
            } else if (ev->value == 0 && d->touching) {
                int slop = (d->max_x - d->min_x) / 40 + 1;
                d->touching = 0;
                if (pending && !d->clicked && t - d->touch_ms <= 250 && d->travel <= slop)
                    click_cursor(uinput, st, t);
            }
        } else if (ev->type == EV_KEY && ev->code == BTN_LEFT && ev->value == 1) {
            d->clicked = 1;
            if (pending) click_cursor(uinput, st, t);
        } else if (ev->type == EV_SYN && ev->code == SYN_REPORT && d->touching) {
            if (!d->based) {
                d->bx = d->ax; d->by = d->ay; d->based = 1;
            } else if (d->ax != d->bx || d->ay != d->by) {
                int ddx = d->ax - d->bx, ddy = d->ay - d->by;
                long w = d->max_x - d->min_x + 1, h = d->max_y - d->min_y + 1;
                d->travel += abs(ddx) + abs(ddy);
                d->bx = d->ax; d->by = d->ay;
                /* same scale on both axes, so the cursor is not stretched */
                if (pending && w > 0 && h > 0)
                    move_cursor((int)((long)ddx * scr_w / w), (int)((long)ddy * scr_w / w), t, 0);
            }
        }
        return;
    }

    /* Touchscreen and tablet: act on press, at the last reported position. */
    if (ev->type == EV_ABS && (ev->code == ABS_X || ev->code == ABS_MT_POSITION_X))
        d->ax = ev->value;
    else if (ev->type == EV_ABS && (ev->code == ABS_Y || ev->code == ABS_MT_POSITION_Y))
        d->ay = ev->value;
    else if (ev->type == EV_KEY && (ev->code == BTN_TOUCH || ev->code == BTN_LEFT)) {
        if (ev->value == 1 && !d->down) d->down = 2;   /* fire at the next SYN */
        if (ev->value == 0) d->down = 0;
    } else if (ev->type == EV_SYN && d->down == 2) {
        d->down = 1;
        if (pending) {
            int x = scale(d->ax, d->min_x, d->max_x, scr_w);
            int y = scale(d->ay, d->min_y, d->max_y, scr_h);
            if (d->kind == P_TABLET) {        /* a tablet is a pointer: show it */
                cur_x = x; cur_y = y;
                move_cursor(0, 0, t, 1);
            }
            click_at(uinput, x, y, st);
        }
    }
}

static int has_kind(enum ptr k)
{
    for (int i = 0; i < npdev; i++) if (pdevs[i].kind == k) return 1;
    return 0;
}

static void drop_pdev(int i)
{
    if (pdevs[i].fd >= 0) close(pdevs[i].fd);
    pdevs[i] = pdevs[--npdev];
}

/* Open every pointing device under /dev/input not already open.
 * Returns the number added. */
static int scan_pointers(void)
{
    DIR *d = opendir("/dev/input");
    struct dirent *e;
    int added = 0;
    if (!d) return 0;
    while ((e = readdir(d)) && npdev < MAX_PDEV) {
        unsigned char ev[(EV_MAX + 8) / 8] = {0}, abs[(ABS_MAX + 8) / 8] = {0};
        unsigned char rel[(REL_MAX + 8) / 8] = {0}, key[(KEY_MAX + 8) / 8] = {0};
        unsigned char props[(INPUT_PROP_MAX + 8) / 8] = {0};
        char path[300];
        struct stat sb;
        int fd, known = 0;
        enum ptr kind;

        if (strncmp(e->d_name, "event", 5)) continue;
        snprintf(path, sizeof(path), "/dev/input/%s", e->d_name);
        if (stat(path, &sb) < 0) continue;
        for (int i = 0; i < npdev; i++) if (pdevs[i].rdev == sb.st_rdev) known = 1;
        if (known) continue;
        fd = open(path, O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        ioctl(fd, EVIOCGBIT(0, sizeof(ev)), ev);
        ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs)), abs);
        ioctl(fd, EVIOCGBIT(EV_REL, sizeof(rel)), rel);
        ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key)), key);
        ioctl(fd, EVIOCGPROP(sizeof(props)), props);
        kind = classify(ev, abs, rel, key, props);
        if (kind == P_NONE) { close(fd); continue; }

        struct pdev p;
        memset(&p, 0, sizeof(p));
        p.fd = fd; p.rdev = sb.st_rdev; p.kind = kind;
        if (kind != P_MOUSE) {
            int mt = kind == P_TOUCH && !test_bit(abs, ABS_X);
            struct input_absinfo ax, ay;
            if (ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_X : ABS_X), &ax) < 0 ||
                ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_Y : ABS_Y), &ay) < 0) {
                close(fd);
                continue;
            }
            p.min_x = ax.minimum; p.max_x = ax.maximum;
            p.min_y = ay.minimum; p.max_y = ay.maximum;
        }
        pdevs[npdev++] = p;
        added++;
        fprintf(stderr, "shanios-osk: %s is pointer kind %d\n", path, kind);
    }
    closedir(d);
    return added;
}

static long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* The prompt came up, or the set of devices changed while it is up. */
static void announce(struct osk_state *st)
{
    send_control("OSKB%d", npdev > 0);
    if (has_kind(P_TOUCH) && !st->shown) {     /* no keyboard? show it */
        st->shown = 1;
        send_control("OSKS1");
    }
}

/* once: real-root mode (shanios-osk-serve.service, started per prompt by
 * its .path unit): exit when no prompt has been pending for 3 s. */
static void serve(int once)
{
    int uinput, pending = 0;
    long last_scan = -100000;
    struct osk_state st = {0};

    if (cmdline_has("plymouth.enable=0") || cmdline_has("rd.plymouth=0")) return;
    screen_size();
    build_keys();
    cur_x = scr_w / 2;
    cur_y = scr_h / 2;
    /* Tests drive the prompt/plymouth gating without a real virtual keyboard
     * (never create one on a developer's desktop: it is a live device). */
    uinput = getenv("SHANIOS_OSK_NO_UINPUT") ? -1 : open_uinput();
    long idle_since = now_ms();

    for (;;) {
        /* Prompt appeared or went away. */
        int now = password_pending();
        if (now) idle_since = now_ms();
        else if (once && now_ms() - idle_since > 3000) return;
        if (now != pending) {
            pending = now;
            if (pending) {
                send_mods(&st);
                announce(&st);
                move_cursor(0, 0, now_ms(), 1);
            } else {
                memset(&st, 0, sizeof(st));
            }
        }

        /* Hot-plug: look again every 2 s (a USB mouse plugged in at the
         * prompt, or a touchpad whose driver loaded late). */
        if (now_ms() - last_scan >= 2000) {
            last_scan = now_ms();
            if (scan_pointers() && pending) announce(&st);
        }
        if (!npdev) { usleep(250000); continue; }

        struct pollfd pfd[MAX_PDEV];
        for (int i = 0; i < npdev; i++) pfd[i] = (struct pollfd){ pdevs[i].fd, POLLIN, 0 };
        int r = poll(pfd, npdev, 250);
        if (r <= 0) continue;
        for (int i = npdev - 1; i >= 0; i--) {
            if (pfd[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                drop_pdev(i);                         /* unplugged */
                if (pending) announce(&st);
                continue;
            }
            if (!(pfd[i].revents & POLLIN)) continue;
            struct input_event ev;
            while (read(pdevs[i].fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev))
                pointer_event(&pdevs[i], &ev, pending, uinput, &st);
        }
    }
}

/* --replay FILE: the pointer logic without devices, for tests. Lines:
 *   size W H
 *   dev N CAP... [range MINX MAXX MINY MAXY]   capabilities by name
 *   ev N MS TYPE CODE VALUE                    one evdev event, MS = time
 * Prints "kind N K" per device and every control string / key tap. A
 * prompt is taken as up. */
static const struct { const char *name; int type, code; } cap_names[] = {
    { "EV_SYN", 0, EV_SYN }, { "EV_KEY", 0, EV_KEY }, { "EV_REL", 0, EV_REL },
    { "EV_ABS", 0, EV_ABS },
    { "ABS_X", EV_ABS, ABS_X }, { "ABS_Y", EV_ABS, ABS_Y },
    { "ABS_MT_POSITION_X", EV_ABS, ABS_MT_POSITION_X },
    { "ABS_MT_POSITION_Y", EV_ABS, ABS_MT_POSITION_Y },
    { "REL_X", EV_REL, REL_X }, { "REL_Y", EV_REL, REL_Y },
    { "BTN_LEFT", EV_KEY, BTN_LEFT }, { "BTN_TOUCH", EV_KEY, BTN_TOUCH },
    { "BTN_TOOL_FINGER", EV_KEY, BTN_TOOL_FINGER }, { "BTN_TOOL_PEN", EV_KEY, BTN_TOOL_PEN },
    { "SYN_REPORT", EV_SYN, SYN_REPORT },
    { "PROP_DIRECT", -1, INPUT_PROP_DIRECT }, { "PROP_POINTER", -1, INPUT_PROP_POINTER },
};

static int cap_lookup(const char *s, int *type, int *code)
{
    for (size_t i = 0; i < sizeof(cap_names) / sizeof(cap_names[0]); i++)
        if (!strcmp(s, cap_names[i].name)) { *type = cap_names[i].type; *code = cap_names[i].code; return 1; }
    return 0;
}

static int replay_file(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[512];
    struct osk_state st = {0};
    if (!f) { perror(path); return 2; }
    replay = 1;
    scr_w = 1280; scr_h = 800;
    while (fgets(line, sizeof(line), f)) {
        char *tok = strtok(line, " \t\n");
        if (!tok || tok[0] == '#') continue;
        if (!strcmp(tok, "size")) {
            scr_w = atoi(strtok(NULL, " \t\n"));
            scr_h = atoi(strtok(NULL, " \t\n"));
            build_keys();
            cur_x = scr_w / 2; cur_y = scr_h / 2;
        } else if (!strcmp(tok, "dev")) {
            unsigned char ev[(EV_MAX + 8) / 8] = {0}, abs[(ABS_MAX + 8) / 8] = {0};
            unsigned char rel[(REL_MAX + 8) / 8] = {0}, key[(KEY_MAX + 8) / 8] = {0};
            unsigned char props[(INPUT_PROP_MAX + 8) / 8] = {0};
            struct pdev p;
            int n = atoi(strtok(NULL, " \t\n")), type, code;
            memset(&p, 0, sizeof(p));
            p.fd = -1;
            while ((tok = strtok(NULL, " \t\n"))) {
                if (!strcmp(tok, "range")) {
                    p.min_x = atoi(strtok(NULL, " \t\n")); p.max_x = atoi(strtok(NULL, " \t\n"));
                    p.min_y = atoi(strtok(NULL, " \t\n")); p.max_y = atoi(strtok(NULL, " \t\n"));
                    break;
                }
                if (!cap_lookup(tok, &type, &code)) { fprintf(stderr, "unknown cap %s\n", tok); return 2; }
                unsigned char *set = type == 0 ? ev : type == EV_ABS ? abs : type == EV_REL ? rel
                                   : type == EV_KEY ? key : props;
                set[code / 8] |= 1 << (code % 8);
            }
            p.kind = classify(ev, abs, rel, key, props);
            printf("kind %d %d\n", n, p.kind);
            if (n != npdev) { fprintf(stderr, "dev numbers must count from 0\n"); return 2; }
            pdevs[npdev++] = p;
        } else if (!strcmp(tok, "prompt")) {
            send_mods(&st);
            announce(&st);
        } else if (!strcmp(tok, "ev")) {
            struct input_event e;
            int n = atoi(strtok(NULL, " \t\n"));
            long ms = atol(strtok(NULL, " \t\n"));
            const char *ty = strtok(NULL, " \t\n"), *co = strtok(NULL, " \t\n");
            int type, code, dummy;
            memset(&e, 0, sizeof(e));
            if (n < 0 || n >= npdev || !cap_lookup(ty, &dummy, &type) || !cap_lookup(co, &dummy, &code)) {
                fprintf(stderr, "bad ev line\n");
                return 2;
            }
            e.input_event_sec = ms / 1000;
            e.input_event_usec = (ms % 1000) * 1000;
            e.type = type; e.code = code; e.value = atoi(strtok(NULL, " \t\n"));
            pointer_event(&pdevs[n], &e, 1, -1, &st);
        }
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--generate")) { generate(); return 0; }
    if (argc == 2 && !strcmp(argv[1], "--serve")) { serve(0); return 0; }
    if (argc == 2 && !strcmp(argv[1], "--serve-prompt")) { serve(1); return 0; }
    if (argc == 3 && !strcmp(argv[1], "--replay")) return replay_file(argv[2]);
    if (argc == 4 && !strcmp(argv[1], "--layout")) {
        scr_w = atoi(argv[2]);
        scr_h = atoi(argv[3]);
        if (scr_w < 320 || scr_h < 240) { fprintf(stderr, "bad size\n"); return 2; }
        build_keys();
        print_layout();
        return 0;
    }
    fprintf(stderr, "usage: shanios-osk --generate | --serve | --serve-prompt | --layout W H | --replay FILE\n");
    return 2;
}
