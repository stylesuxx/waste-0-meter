/*
 * waste-0-meter - Mate, Beer, Coffee and Tschunk counter for the r0ket
 *
 * Based on waste.c by Chris L (stylesuxx, 2011). Rewritten:
 * - small stack: the old version kept a 1 KB buffer plus a FIL on the
 *   stack. Together with the file system calls that ran over the l0dable
 *   stack into the firmware's variables. It crashed the badge while it
 *   was writing waste.cfg and could destroy the FAT.
 * - waste.cfg stays in the old format (one number per line), so old and
 *   new versions read each other's counts. Reading also takes counts
 *   separated by spaces.
 * - works on the mono display (Nokia 1200) of every r0ket firmware, and
 *   in colour on a Nokia 1600 panel (PCF8833, controller ID 14).
 *
 * UP/DOWN select, ENTER +1, RIGHT reset (asks: ENTER = reset, else not),
 * LEFT exit.
 */
#include <sysinit.h>
#include <string.h>

#include "basic/basic.h"
#include "basic/config.h"
#include "lcd/render.h"
#include "lcd/display.h"
#include "core/ssp/ssp.h"
#include "usetable.h"

#define W      RESX                     /* 96 */
#define H      RESY                     /* 68 */
#define N      4
#define ROW0   10
#define ROWH   12
#define FOOT   (H - 9)
#define CFG    "waste.cfg"

static const char *const drink[N] = {"Mate", "Beer", "Coffee", "Tschunk"};
static const uint8_t icon[N][8] = {
    {0x18, 0x18, 0x3c, 0x3c, 0x7e, 0x7e, 0x7e, 0x7e},   /* bottle */
    {0xf8, 0x8e, 0x8a, 0x8a, 0x8e, 0x88, 0xf8, 0x00},   /* mug */
    {0x48, 0x24, 0x00, 0xfc, 0xfe, 0xfe, 0xfc, 0x78},   /* cup */
    {0xfe, 0x7c, 0x38, 0x10, 0x10, 0x10, 0x7c, 0x00},   /* cocktail */
};

static uint16_t count[N];
static int sel_, ask, colour;

/* ---- colour panel (Nokia 1600, PCF8833): 16 bit frames over SSP0 -------- */
#define RGB(r, g, b) ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | (((b) & 0xF8) >> 3))

/* icon colours: mate amber, beer gold, coffee brown, tschunk green */
static const uint16_t icol[N] = {
    RGB(0xff, 0xa0, 0x20), RGB(0xff, 0xe0, 0x40),
    RGB(0xc0, 0x80, 0x40), RGB(0x60, 0xff, 0x60),
};

static void sel(void) {
    SSP_SSP0CR0 = SSP_SSP0CR0_DSS_9BIT | SSP_SSP0CR0_FRF_SPI | SSP_SSP0CR0_SCR_8;
    gpioSetValue(RB_LCD_CS, 0);
}

static void desel(void) {
    gpioSetValue(RB_LCD_CS, 1);
    SSP_SSP0CR0 = SSP_SSP0CR0_DSS_8BIT | SSP_SSP0CR0_FRF_SPI | SSP_SSP0CR0_SCR_8;
}

static void wr(int data, uint8_t v) {   /* one 9 bit frame, 0: command */
    uint16_t frame = (data << 8) | v;
    while ((SSP_SSP0SR & (SSP_SSP0SR_TNF_NOTFULL | SSP_SSP0SR_BSY_BUSY)) != SSP_SSP0SR_TNF_NOTFULL);
    SSP_SSP0DR = frame;
    while ((SSP_SSP0SR & (SSP_SSP0SR_BSY_BUSY | SSP_SSP0SR_RNE_NOTEMPTY)) != SSP_SSP0SR_RNE_NOTEMPTY);
    frame = SSP_SSP0DR;
}

static void pixfmt(uint8_t mode) {      /* 2: 8 bit (the firmware), 5: 16 bit */
    sel();
    wr(0, 0x3A);
    wr(1, mode);
    desel();
}

/* colour of pixel x, y; lit: set in lcdBuffer */
static uint16_t pix(int x, int y, int lit) {
    int r;
    if (y < 9) {                        /* title bar */
        if (lit)
            return 0xFFFF;
        return y == 8 ? RGB(0x60, 0xa0, 0xff) : RGB(0x10, 0x40, 0xb0);
    }
    if (y >= FOOT) {                    /* total */
        if (y == FOOT)
            return RGB(0x20, 0x50, 0x90);
        return lit ? RGB(0xa0, 0xd0, 0xff) : RGB(0x00, 0x10, 0x30);
    }
    r = (y - ROW0 + 1) / ROWH;
    if (!ask && r >= 0 && r < N && r == sel_ && y >= ROW0 - 1)
        /* the selected row is inverted in lcdBuffer (for the mono panel) */
        return lit ? RGB(0xff, 0xb0, 0x20) : RGB(0x20, 0x10, 0x00);
    if (lit) {
        if (!ask && r >= 0 && r < N && x < 12)
            return icol[r];
        return RGB(0xe0, 0xf0, 0xff);
    }
    return RGB(0, 8, 0x18 + y * 2);     /* navy fade */
}

static void frame(void) {
    int row, col, mirror = GLOBAL(lcdmirror);
    sel();
    wr(0, 0x2A); wr(1, 1); wr(1, W);    /* columns 1..96 */
    wr(0, 0x2B); wr(1, 1); wr(1, H);    /* pages 1..68 */
    wr(0, 0x2C);
    for (row = 0; row < H; row++) {     /* the panel starts at the bottom */
        int y = H - 1 - row;
        for (col = 0; col < W; col++) {
            int x = mirror ? col : W - 1 - col;
            uint16_t p = pix(x, y, lcdGetPixel(x, y));
            wr(1, p >> 8);
            wr(1, p & 0xFF);
        }
    }
    desel();
}

/* ---- screen ---------------------------------------------------------------- */
static void num(int xr, int y, unsigned v) {   /* right aligned at xr */
    char s[6];
    int i = 5;
    s[5] = 0;
    do {
        s[--i] = '0' + v % 10;
        v /= 10;
    } while (v && i);
    DoString(xr - 7 * (5 - i), y, s + i);
}

static void draw(void) {
    int i, j, b, total = 0;
    lcdClear();
    DoString(2, 0, "waste-0-meter");
    if (ask) {
        DoString(2, ROW0 + 6, "Reset all");
        DoString(2, ROW0 + 14, "counters?");
        DoString(2, ROW0 + 30, "ENTER = reset");
        DoString(2, FOOT + 1, "other = no");
    } else {
        for (i = 0; i < N; i++) {
            int y = ROW0 + i * ROWH;
            for (j = 0; j < 8; j++)
                for (b = 0; b < 8; b++)
                    if (icon[i][j] & (0x80 >> b))
                        lcdSetPixel(2 + b, y + 1 + j, 1);
            DoString(14, y + 2, drink[i]);
            num(W - 3, y + 2, count[i]);
            total += count[i];
        }
        for (j = ROW0 - 1 + sel_ * ROWH; j < ROW0 - 1 + (sel_ + 1) * ROWH; j++)
            for (b = 0; b < W; b++)     /* invert the selected row */
                lcdSetPixel(b, j, !lcdGetPixel(b, j));
        DoString(2, FOOT + 1, "Total");
        num(W - 3, FOOT + 1, total);
    }
    if (colour)
        frame();
    else
        lcdDisplay();
}

/* ---- waste.cfg ------------------------------------------------------------- */
static void load(void) {
    char s[32];
    int n = readFile(CFG, s, sizeof(s) - 1), i, k = 0;
    memset(count, 0, sizeof(count));
    if (n <= 0)
        return;
    for (i = 0; i < n && k < N; i++) {  /* numbers, anything between */
        if (s[i] >= '0' && s[i] <= '9')
            count[k] = count[k] * 10 + s[i] - '0';
        else if (i && s[i - 1] >= '0' && s[i - 1] <= '9')
            k++;
    }
}

static void save(void) {                /* "mate\nbeer\ncoffee\ntschunk\n" */
    char s[32];
    int i, p = 0;
    for (i = 0; i < N; i++) {
        unsigned v = count[i];
        char t[6];
        int j = 0;
        do {
            t[j++] = '0' + v % 10;
            v /= 10;
        } while (v);
        while (j)
            s[p++] = t[--j];
        s[p++] = '\n';
    }
    writeFile(CFG, s, p);
}

void ram(void) {
    int k;

    colour = lcdRead(220) == 14;        /* ID3 14: Nokia 1600 colour panel */
    if (colour)
        pixfmt(5);
    sel_ = ask = 0;
    load();
    getInputWaitRelease();
    while (1) {
        draw();
        do
            k = getInputWaitTimeout(1000);
        while (k == BTN_NONE);
        getInputWaitRelease();
        if (ask) {
            if (k == BTN_ENTER) {
                memset(count, 0, sizeof(count));
                save();
            }
            ask = 0;
            continue;
        }
        if (k == BTN_UP)
            sel_ = (sel_ + N - 1) % N;
        else if (k == BTN_DOWN)
            sel_ = (sel_ + 1) % N;
        else if (k == BTN_ENTER) {
            if (count[sel_] < 65535)
                count[sel_]++;
            save();
        } else if (k == BTN_RIGHT)
            ask = 1;
        else if (k == BTN_LEFT)
            break;
    }
    if (colour) {                       /* back to the firmware's 8 bit mode */
        pixfmt(2);
        lcdClear();
    }
}
