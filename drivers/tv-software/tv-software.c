#
//программный композит
#include <stdio.h>
#include "graphics.h"
#include "hardware/clocks.h"
#include <stdalign.h>

#include "hardware/structs/pll.h"
#include "hardware/structs/systick.h"

#include "hardware/dma.h"
#include "hardware/irq.h"
#include <string.h>
#include "hardware/pio.h"
#include "pico/stdlib.h"
#include "stdlib.h"

#if defined(VGA_BASE_PIN)
#undef TV_BASE_PIN
#define TV_BASE_PIN VGA_BASE_PIN
#endif
#pragma GCC optimize("Ofast")
uint8_t* text_buffer = NULL;


//параметры по умолчанию
tv_out_mode_t tv_out_mode = {
        .tv_system = g_TV_OUT_NTSC,
        .N_lines = _524_lines,
        .mode_bpp = GRAPHICSMODE_DEFAULT,
        .c_freq = _3579545,
        .color_index = 1.0, //0-1
        .cb_sync_PI_shift_lines = false,
        .cb_sync_PI_shift_half_frame = true
};

//программы PIO
//программа видеовывода
static uint16_t pio_program_TV_instructions[] = {
    //	 .wrap_target

    //	 .wrap_target
    0x6008, //  0: out	pins, 8
    //	 .wrap
    //	 .wrap
};

static const struct pio_program program_pio_TV = {
    .instructions = pio_program_TV_instructions,
    .length = 1,
    .origin = -1,
};

typedef struct TV_MODE {
    int H_len;
    int begin_img_shx;
    int img_W;

    int N_lines;

    int sync_size;
    uint8_t SYNC_TMPL;
    uint8_t NO_SYNC_TMPL;
    uint8_t LVL_C_MAX;
    uint8_t LVL_BLACK;
    uint8_t LVL_BLACK_TMPL;
    uint8_t LVL_Y_MAX;
} TV_MODE;

typedef struct G_BUFFER {
    uint width;
    uint height;
    int shift_x;
    int shift_y;
    uint8_t* data;
} G_BUFFER;


//режим видеовыхода
static TV_MODE video_mode = {
    .H_len = 512,
    .N_lines = 525,
    .SYNC_TMPL = 0,
    .NO_SYNC_TMPL = 0,
    .LVL_C_MAX = 0,
    .LVL_BLACK = 0,
    .LVL_Y_MAX = 0,
};


static G_BUFFER graphics_buffer = {
    .data = NULL,
    .shift_x = 0,
    .shift_y = 0,
    .height = 240,
    .width = 320
};

#define OVERLAY_BAR_Y 228
#define OVERLAY_TEXT_MAX (TEXTMODE_COLS - 1)
static uint8_t overlay_text_cells[2][TEXTMODE_COLS * 2];
static volatile uint8_t overlay_text_index = 0;
static volatile bool overlay_enabled = false;


//пины
//пин синхросигнала(для совместимости с RGB по ч.б.) 0-7
#define SYNC_PIN (6)
//максимальное значение DAC
#define MAX_DAC (63)
//перераспределение порядка пинов(для совместимости с RGB по ч.б.)
#define CONV_DAC(x) ((((x)<<2)&0x30)|(((x)>>2)&0x0c)|((x)&0x03))

//буферы строк
//количество буферов задавать кратно степени двойки
//например 2^2=4 буфера
#define N_LINE_BUF_log2 (2)


#define N_LINE_BUF_DMA (1<<N_LINE_BUF_log2)
#define N_LINE_BUF (N_LINE_BUF_DMA)

//максимальный размер строки(кратно 4)
#define LINE_SIZE_MAX (1152)
//указатели на буферы строк
//выравнивание нужно для кольцевого буфера
static uint32_t rd_addr_DMA_CTRL[N_LINE_BUF * 2]__attribute__ ((aligned (4*N_LINE_BUF_DMA)));
static uint32_t transfer_count_DMA_CTRL[N_LINE_BUF * 2]__attribute__ ((aligned (4*N_LINE_BUF_DMA)));
//непосредственно буферы строк

static uint32_t lines_buf[N_LINE_BUF][LINE_SIZE_MAX / 4];


static int SM_video = -1;


//DMA каналы
//каналы работы с первичным графическим буфером
static int dma_chan_ctrl = -1;
static int dma_chan_ctrl2 = -1;
static int dma_chan = -1;


//ДМА палитра для конвертации(256 знач)
static uint32_t conv_colorNORM[2][256]; //2к
static uint32_t conv_colorINV[2][256]; //2к
static uint32_t* conv_color[2];

//палитра сохранённая
static uint8_t __scratch_y("buff4") paletteRGB[3][256]; //768 байт


/* Keep real-time scanline helpers/data out of XIP (RP2040 too: a font
 * read from flash in the line handler waited for the XIP cache). */
static uint8_t tv_font_6x8_sram[sizeof(font_6x8)];
static uint8_t tv_textmode_palette_sram[sizeof(textmode_palette)];
#define TV_FONT_6X8 tv_font_6x8_sram
#define TV_TEXTMODE_PALETTE tv_textmode_palette_sram

static inline __attribute__((always_inline))
void tv_fill_u8(void* dst_void, uint8_t value, size_t count)
{
    volatile uint8_t* dst8 = (volatile uint8_t*)dst_void;

    while (count && ((uintptr_t)dst8 & 3u)) {
        *dst8++ = value;
        --count;
    }

    const uint32_t word = (uint32_t)value * 0x01010101u;
    volatile uint32_t* dst32 = (volatile uint32_t*)dst8;
    while (count >= 16) {
        dst32[0] = word;
        dst32[1] = word;
        dst32[2] = word;
        dst32[3] = word;
        dst32 += 4;
        count -= 16;
    }
    while (count >= 4) {
        *dst32++ = word;
        count -= 4;
    }

    dst8 = (volatile uint8_t*)dst32;
    while (count--) *dst8++ = value;
}

static inline __attribute__((always_inline))
void tv_copy_u8(void* dst_void, const void* src_void, size_t count)
{
    volatile uint8_t* dst8 = (volatile uint8_t*)dst_void;
    const uint8_t* src8 = (const uint8_t*)src_void;

    if ((((uintptr_t)dst8 | (uintptr_t)src8) & 3u) == 0u) {
        volatile uint32_t* dst32 = (volatile uint32_t*)dst8;
        const uint32_t* src32 = (const uint32_t*)src8;
        while (count >= 16) {
            dst32[0] = src32[0];
            dst32[1] = src32[1];
            dst32[2] = src32[2];
            dst32[3] = src32[3];
            dst32 += 4;
            src32 += 4;
            count -= 16;
        }
        while (count >= 4) {
            *dst32++ = *src32++;
            count -= 4;
        }
        dst8 = (volatile uint8_t*)dst32;
        src8 = (const uint8_t*)src32;
    }

    while (count--) *dst8++ = *src8++;
}

/* The samples of each pixel of a line. Every line maps pixels to samples
 * the same way, so per mode the first sample and the samples of each pixel
 * are tabled once and a line is written a pixel at a time: the per-sample
 * loops (a division a sample in 4:3) did not fit a 64 us line on RP2040 and
 * lines were shown twice. Pixels [0, fast) are written as 4 (8 in 4:3) bytes
 * at their first sample, the next pixel overwriting the extra ones; the rest
 * exactly. The bytes are those the per-sample loops wrote (c_4[i & 3], i from
 * the image start). */
#define TV_TEXT_PX (TEXTMODE_COLS * 6)
#define TV_STEP_PX 512 /* GRAPHICSMODE_DEFAULT: one pixel a di step */
#define TV_3X3_PX 160
typedef struct {
    int key, n, fast;
} tv_runs_t;
static uint16_t tv_text_start[TV_TEXT_PX], tv_text_run[TV_TEXT_PX];
static uint16_t tv_step_start[TV_STEP_PX], tv_step_run[TV_STEP_PX];
static uint16_t tv_3x3_start[TV_3X3_PX], tv_3x3_run[TV_3X3_PX];
static tv_runs_t tv_text_runs = { -1, 0, 0 }, tv_step_runs = { -1, 0, 0 }, tv_3x3_runs = { -1, 0, 0 };

static void __not_in_flash_func(tv_runs_close)(tv_runs_t* t, const uint16_t* start, const uint16_t* run,
                                               const int n, const int count, const int key, const int width) {
    int x = 0;
    while (x < n && run[x] <= width && start[x] + width <= count) x++;
    t->n = n;
    t->fast = x;
    t->key = key;
}

/* TEXTMODE_DEFAULT: Bresenham, one pixel per glyph column; the columns
 * past the last character keep its colour */
static void __noinline __not_in_flash_func(tv_runs_text)(const int count) {
    if (count == tv_text_runs.key) return;
    int acc = 0, id = 0, run = 0, first = 0;
    for (int i = 0; i < count; i++) {
        run++;
        acc += TV_TEXT_PX;
        if (acc >= count) {
            acc -= count;
            if (id < TV_TEXT_PX - 1) {
                tv_text_start[id] = (uint16_t)first;
                tv_text_run[id++] = (uint16_t)run;
                first = i + 1;
                run = 0;
            }
        }
    }
    if (run) {
        tv_text_start[id] = (uint16_t)first;
        tv_text_run[id++] = (uint16_t)run;
    }
    tv_runs_close(&tv_text_runs, tv_text_start, tv_text_run, id, count, count, 4);
}

/* GRAPHICSMODE_DEFAULT: next_ibuf from 0x100, minus di a sample */
static void __noinline __not_in_flash_func(tv_runs_step)(const int count, const int di) {
    const int key = count << 12 | di;
    if (key == tv_step_runs.key) return;
    int next = 0x100, id = 0, run = 0, first = 0;
    for (int i = 0; i < count; i++) {
        run++;
        next -= di;
        if (next <= 0) {
            if (id < TV_STEP_PX - 1) {
                tv_step_start[id] = (uint16_t)first;
                tv_step_run[id++] = (uint16_t)run;
                first = i + 1;
                run = 0;
            }
            next += 0x100;
        }
    }
    if (run) {
        tv_step_start[id] = (uint16_t)first;
        tv_step_run[id++] = (uint16_t)run;
    }
    tv_runs_close(&tv_step_runs, tv_step_start, tv_step_run, id, count, key, 4);
}

/* GRAPHICSMODE_3X3: sample i shows source pixel i * 160 / count */
static void __noinline __not_in_flash_func(tv_runs_3x3)(const int count) {
    if (count == tv_3x3_runs.key) return;
    int acc = 0, id = 0, run = 0, first = 0;
    for (int i = 0; i < count; i++) {
        run++;
        acc += TV_3X3_PX;
        if (acc >= count) {
            acc -= count;
            if (id < TV_3X3_PX - 1) {
                tv_3x3_start[id] = (uint16_t)first;
                tv_3x3_run[id++] = (uint16_t)run;
                first = i + 1;
                run = 0;
            }
        }
    }
    if (run) {
        tv_3x3_start[id] = (uint16_t)first;
        tv_3x3_run[id++] = (uint16_t)run;
    }
    tv_runs_close(&tv_3x3_runs, tv_3x3_start, tv_3x3_run, id, count, count, 8);
}

static inline __attribute__((always_inline)) uint32_t tv_phase(uint32_t w, const unsigned st) {
    const unsigned ph = (st & 3u) << 3;
    return (w >> ph) | (w << ((32u - ph) & 31u));
}

/* One pixel as 4 bytes at its first sample */
static inline __attribute__((always_inline)) void tv_px4(uint8_t* base, uint32_t w, const unsigned st) {
    w = tv_phase(w, st);
    uint8_t* p = base + st;
    p[0] = (uint8_t)w;
    w = (w >> 8) | (w << 24);
    p[1] = (uint8_t)w;
    w = (w >> 8) | (w << 24);
    p[2] = (uint8_t)w;
    w = (w >> 8) | (w << 24);
    p[3] = (uint8_t)w;
}

/* Samples [st, st + count) of one colour, exactly */
static inline __attribute__((always_inline)) void tv_px_exact(uint8_t* base, uint32_t w,
                                                             const unsigned st, const unsigned count) {
    w = tv_phase(w, st);
    uint8_t* p = base + st;
    for (unsigned i = 0; i < count; i++) {
        p[i] = (uint8_t)w;
        w = (w >> 8) | (w << 24);
    }
}

/* Pixels [0, count) of a span, colour of pixel i = src[i], 4 bytes each */
static void __noinline __not_in_flash_func(tv_px_span4)(uint8_t* base, const uint32_t* conv,
                                                        const uint8_t* src, const uint16_t* start,
                                                        const int count) {
    for (int i = 0; i < count; i++)
        tv_px4(base, conv[src[i]], start[i]);
}

/* The same with 8 bytes a pixel (4:3: 4..6 samples a pixel) */
static void __noinline __not_in_flash_func(tv_px_span8)(uint8_t* base, const uint32_t* conv,
                                                        const uint8_t* src, const uint16_t* start,
                                                        const int count) {
    for (int i = 0; i < count; i++) {
        const unsigned st = start[i];
        uint32_t w = tv_phase(conv[src[i]], st);
        uint8_t* p = base + st;
        p[0] = (uint8_t)w;
        p[4] = (uint8_t)w;
        w = (w >> 8) | (w << 24);
        p[1] = (uint8_t)w;
        p[5] = (uint8_t)w;
        w = (w >> 8) | (w << 24);
        p[2] = (uint8_t)w;
        p[6] = (uint8_t)w;
        w = (w >> 8) | (w << 24);
        p[3] = (uint8_t)w;
        p[7] = (uint8_t)w;
    }
}

/* A text line of 53 cells over count samples */
static void __noinline __not_in_flash_func(tv_render_text_scanline)(uint8_t* base, const int count,
                                                                    const int li, const uint8_t* cell,
                                                                    const int glyph_y) {
    tv_runs_text(count);
    const uint32_t* conv = conv_color[li];
    const int n = tv_text_runs.n, fast = tv_text_runs.fast;
    int k = 0;
    for (int char_x = 0; char_x < TEXTMODE_COLS && k < n; char_x++, cell += 2) {
        const uint8_t glyph_row = TV_FONT_6X8[cell[0] * 8 + glyph_y];
        const uint8_t colorIndex = cell[1];
        uint32_t fg, bg;
        if (cell[0] == 0 && colorIndex >= 0xF0 && colorIndex <= 0xF3) {
            fg = bg = conv[31 + ((colorIndex & 3) << 5)]; // preview cell
        } else {
            fg = conv[TV_TEXTMODE_PALETTE[colorIndex & 0xf]];
            bg = conv[TV_TEXTMODE_PALETTE[colorIndex >> 4]];
        }
        for (int glyph_x = 0; glyph_x < 6 && k < n; glyph_x++, k++) {
            const uint32_t w = ((glyph_row >> glyph_x) & 1) ? fg : bg;
            if (k < fast) tv_px4(base, w, tv_text_start[k]);
            else tv_px_exact(base, w, tv_text_start[k], tv_text_run[k]);
        }
    }
}

static repeating_timer_t video_timer;


void graphics_set_modeTV(tv_out_mode_t mode) {
    if (SM_video == -1) return;
    //можно добавить проверку на валидность данных, но пока так
    tv_out_mode = mode;

    switch (tv_out_mode.N_lines) {
        case _624_lines:
            video_mode.N_lines = 312;
            break;
        case _625_lines:
            video_mode.N_lines = 625;
            break;
        case _524_lines:
            video_mode.N_lines = 262;
            break;
        case _525_lines:
            video_mode.N_lines = 525;
            break;
    }


    const double color_freq =
        tv_out_mode.c_freq == _3579545 ? 3.579545e6 : 4.43361875e6;

    video_mode.H_len = ((color_freq * 4) / 1e6) * 63.9;
    video_mode.H_len &= 0xfffffff8;

    video_mode.sync_size = 4.7 * video_mode.H_len / 64;
    video_mode.sync_size &= 0xfffffff8;

    video_mode.begin_img_shx = 10.5 * video_mode.H_len / 64;
    video_mode.img_W = video_mode.H_len - ((12 * video_mode.H_len) / 64);
    video_mode.img_W &= 0xfffffffc;

    video_mode.LVL_C_MAX = 15;
    video_mode.SYNC_TMPL = 0;
    video_mode.NO_SYNC_TMPL = CONV_DAC(video_mode.LVL_C_MAX) | (1 << SYNC_PIN);
    video_mode.LVL_BLACK = 0 + video_mode.LVL_C_MAX;

    video_mode.LVL_Y_MAX = 40;

    if (tv_out_mode.tv_system == g_TV_OUT_NTSC) {
        video_mode.LVL_BLACK += 2;
        video_mode.LVL_Y_MAX += 3;
    };
    video_mode.LVL_BLACK_TMPL = CONV_DAC(video_mode.LVL_BLACK) | (1 << SYNC_PIN);

    /* Rebuild palette after TV levels/system have been applied. */
    for (int i = 0; i < 256; i++) {
        graphics_set_palette(i, (paletteRGB[2][i] << 16) | (paletteRGB[1][i] << 8) | (paletteRGB[0][i] << 0));
    };

    pio_sm_set_clkdiv(PIO_VIDEO, SM_video,
                      (float)(clock_get_hz(clk_sys) / (color_freq * 4)));

};


static uint32_t cbNORM[2][10]; //цветовая вспышка 80байт
static uint32_t cbINV[2][10]; //цветовая вспышка	инвертированная 80 байт

static uint32_t* cb[2]; //цветовая вспышка
//определение палитры(переделать)
void graphics_set_palette(uint8_t i, uint32_t color888) {
    conv_color[0] = conv_colorNORM[0];
    conv_color[1] = conv_colorNORM[1];
    cb[0] = cbNORM[0];
    cb[1] = cbNORM[1];

    uint8_t R8 = (color888 >> 16) & 0xff;
    uint8_t G8 = (color888 >> 8) & 0xff;
    uint8_t B8 = (color888 >> 0) & 0xff;
    paletteRGB[2][i] = R8;
    paletteRGB[1][i] = G8;
    paletteRGB[0][i] = B8;
    float R = R8 / 255.0;
    float G = G8 / 255.0;
    float B = B8 / 255.0;

    float Y = 0.299 * R + 0.587 * G + 0.114 * B;
    // if (active_out==g_TV_OUT_NTSC) Y=0.299*R+0.587*G+0.114*B;
    uint8_t base8 = video_mode.LVL_BLACK;

    const int cycle_size = 4;
    int8_t Y8 = ((int)(Y * video_mode.LVL_Y_MAX)) + base8;

    uint32_t cd0_32 = 0, cd1_32 = 0; // every byte is set below; for -Wmaybe-uninitialized
    int8_t* cd0 = (int8_t*)&cd0_32;
    int8_t* cd1 = (int8_t*)&cd1_32;

    float sin[] = { 0, 1, 0, -1 };
    // float sin[]={-1,1,1,-1,-1};//test

    float cos[] = { 1, 0, -1, 0 };
    switch (tv_out_mode.tv_system) {
        case g_TV_OUT_PAL: {
            float U = 0.493 * (B - Y);
            float V = 0.877 * (R - Y);

            int ph = 2;
            int dph = 0;
            if (tv_out_mode.cb_sync_PI_shift_lines) {
                dph = -1;
            }
            for (int i = 0; i < cycle_size; i++) {
                float k = 1.3 * tv_out_mode.color_index;
                //подобрать , чтобы не было перегруза 1.25 или увеличить для более ярких цветов
                int max_v = video_mode.LVL_C_MAX;
                int P = k * max_v * (U * sin[(i + ph + 1 + dph) % 4] + V * cos[(i + ph + 1 + dph) % 4]) + 0.0; //+1
                int M = k * max_v * (U * sin[(i + ph) % 4] - V * cos[(i + ph) % 4]) + 0.0;


                P = P < -max_v ? -max_v : P;
                P = P > max_v ? max_v : P;


                M = M < -max_v ? -max_v : M;
                M = M > max_v ? max_v : M;


                cd0[i] = (M);
                cd1[i] = (P);
            }
            // ph=0;

            //заполнение цветовой вспышки
            uint8_t* cb8_0 = (uint8_t *)cb[0];
            uint8_t* cb8_1 = (uint8_t *)cb[1];
            uint8_t* cb8_0_i = (uint8_t *)cbINV[0];
            uint8_t* cb8_1_i = (uint8_t *)cbINV[1];

            uint8_t ampl = 0;
            uint8_t max_ampl = video_mode.LVL_C_MAX;

            // изменение функций синуса и косинуса(доворот на пи/4)
            float Q = 0.7;
            float I = 0.7;
            for (int i = 0; i < cycle_size; i++) {
                cos[i] = cos[i] * Q - sin[i] * I;
                sin[i] = cos[i] * I + sin[i] * Q;
            }

            ph = 3; //3
            Q = 1;
            I = 0;
            //  Q=0.8;
            //  I=-0.1;
            if (tv_out_mode.cb_sync_PI_shift_lines) dph = 3;

            for (int i = 0; i < 40; i++) {
                ampl = max_ampl * 1;
                if (i < cycle_size * 1) ampl = i * max_ampl / cycle_size;
                if (i > (cycle_size * 9)) ampl = (cycle_size * 10 - i) * (max_ampl) / cycle_size;

                if (tv_out_mode.color_index == 0) ampl = 0; //полное отклюение цвета

                int bb = ampl * (Q * sin[(i + ph) % 4] + I * cos[(i + ph) % 4]) + 0.0;

                bb = (bb > max_ampl) ? max_ampl : bb;
                bb = (bb < -max_ampl) ? -max_ampl : bb;
                cb8_0[i] = max_ampl + bb;

                bb = ampl * (Q * sin[(i + ph + dph) % 4] + I * cos[(i + ph + dph) % 4]) + 0.0;

                bb = (bb > max_ampl) ? max_ampl : bb;
                bb = (bb < -max_ampl) ? -max_ampl : bb;
                cb8_1[i] = max_ampl + bb;


                cb8_0[i] = CONV_DAC(cb8_0[i]) | (1 << SYNC_PIN);
                cb8_1[i] = CONV_DAC(cb8_1[i]) | (1 << SYNC_PIN);

                //инверсная вспышка
                bb = -ampl * (Q * sin[(i + ph) % 4] + I * cos[(i + ph) % 4]) + 0.0;

                bb = (bb > max_ampl) ? max_ampl : bb;
                bb = (bb < -max_ampl) ? -max_ampl : bb;
                cb8_0_i[i] = max_ampl + bb;

                bb = -ampl * (Q * sin[(i + ph + dph) % 4] + I * cos[(i + ph + dph) % 4]) + 0.0;

                bb = (bb > max_ampl) ? max_ampl : bb;
                bb = (bb < -max_ampl) ? -max_ampl : bb;
                cb8_1_i[i] = max_ampl + bb;


                cb8_0_i[i] = CONV_DAC(cb8_0_i[i]) | (1 << SYNC_PIN);
                cb8_1_i[i] = CONV_DAC(cb8_1_i[i]) | (1 << SYNC_PIN);
            }
        }
        break;
        case g_TV_OUT_NTSC: {
            float Q = 0.4127 * (B - Y) + 0.4778 * (R - Y);
            float I = -0.268 * (B - Y) + 0.7358 * (R - Y);
            // Q*=0.7;
            // I*=0.8;
            // I=0;
            // I=-I;
            // int ph=3;

            int ph = 3;
            for (int i = 0; i < cycle_size; i++) {
                float k = 1.5 * tv_out_mode.color_index; //127;
                int max_v = video_mode.LVL_C_MAX;
                int C = ((int)(k * max_v * (Q * sin[(i + ph) % 4] + I * cos[(i + ph) % 4])));
                C = C < -max_v ? -max_v : C;
                C = C > max_v ? max_v : C;
                cd0[i] = (C);
                cd1[i] = (-C);
            }


            uint8_t* cb8_0 = (uint8_t *)cb[0];
            uint8_t* cb8_1 = (uint8_t *)cb[1];
            uint8_t ampl = 127;
            uint8_t max_ampl = video_mode.LVL_C_MAX;


            //  Q=0.75;
            //  I=0.75;
            Q = 1;
            I = -1;
            for (int i = 0; i < 40; i++) {
                ampl = max_ampl * 0.5; //уменьшение амплитуды - ярче цвета, но и больше размазывание цвета
                if (i < cycle_size * 1) ampl = i * max_ampl / cycle_size;
                if (i > (cycle_size * 9)) ampl = (cycle_size * 10 - i) * (max_ampl) / cycle_size;

                if (tv_out_mode.color_index == 0) ampl = 0; //полное отклюение цвета

                // cb8_0[i]=ampl+ampl*(sin(ph))+0.5;
                // cb8_1[i]=ampl+ampl*(sin(ph+3*M_PI/2))+0.5;

                // cb8_0[i]=127+ampl*(sin[i%4])+0.5;
                // cb8_1[i]=127+ampl*(sin[(i+2)%4])+0.5;   //+3

                int dd = ampl * (Q * sin[i % 4] + I * cos[i % 4]);
                dd = dd > max_ampl ? max_ampl : dd;
                dd = dd < -max_ampl ? -max_ampl : dd;


                cb8_0[i] = max_ampl + dd;
                cb8_1[i] = max_ampl - dd; //+3


                cb8_0[i] = CONV_DAC(cb8_0[i]) | (1 << SYNC_PIN);
                cb8_1[i] = CONV_DAC(cb8_1[i]) | (1 << SYNC_PIN);
            }
        }
        break;
        default:
            break;
    }


    uint32_t Y32 = (Y8 << 24) | (Y8 << 16) | (Y8 << 8) | (Y8 << 0);
    int8_t* yi = (int8_t*)&Y32;
    int8_t* ci = (int8_t*)&cd0_32;

    for (int i = 0; i < 4; i++) { yi[i] = CONV_DAC(yi[i]+ci[i]) | (1 << SYNC_PIN); };
    conv_color[0][i] = Y32;

    Y32 = (Y8 << 24) | (Y8 << 16) | (Y8 << 8) | (Y8 << 0);
    ci = (int8_t*)&cd1_32;
    for (int i = 0; i < 4; i++) { yi[i] = CONV_DAC(yi[i]+ci[i]) | (1 << SYNC_PIN); };
    conv_color[1][i] = Y32;

    //цвет со сдвигом фазы
    uint32_t c32 = conv_color[0][i];
    conv_colorINV[0][i] = (c32 >> 16) | ((c32 & 0xffff) << 16);
    c32 = conv_color[1][i];
    conv_colorINV[1][i] = (c32 >> 16) | ((c32 & 0xffff) << 16);
}


//основная функция заполнения буферов видеоданных
/* -funroll-loops (CMakeLists) made this handler 45 KB of RP2040 RAM; the
 * pixel loops are in the kernels above and need no unrolling here. */
static bool __attribute__((optimize("no-unroll-loops", "no-tree-loop-distribute-patterns")))
__time_critical_func(video_timer_callbackTV)(repeating_timer_t* rt) {
    static uint dma_inx_out = 0;
    static uint lines_buf_inx = N_LINE_BUF - 1;

    if (dma_chan_ctrl == -1) return 1; //не определен дма канал

    //получаем индекс выводимой строки
    uint dma_inx = (N_LINE_BUF_DMA - 2 + ((dma_channel_hw_addr(dma_chan_ctrl)->read_addr - (uint32_t)rd_addr_DMA_CTRL) /
                                          4)) % (N_LINE_BUF_DMA);

    //uint n_loop=(N_LINE_BUF_DMA+dma_inx-dma_inx_out)%N_LINE_BUF_DMA;

    static uint32_t line_active = UINT32_MAX;
    static uint8_t* input_buffer = NULL;
    static uint32_t frame_i = 0;
    static uint32_t g_str_index = 1;
    //while(n_loop--)
    while (dma_inx_out != dma_inx) {
        //режим VGA
        line_active++;
        g_str_index++;

        int dec_str = 0;


        /* >=, not ==: a TV system switch (625 -> 525 lines) while the field
         * is running left the counter past the new end, as in pico-gameboy */
        if (line_active >= (uint32_t)video_mode.N_lines) {
            line_active = 0;
            frame_i++;
            input_buffer = graphics_buffer.data;
        }

        lines_buf_inx = (lines_buf_inx + 1) % N_LINE_BUF;
        uint8_t* output_buffer8 = (uint8_t *)lines_buf[lines_buf_inx];

        bool is_line_visible = true;
        // if (false)
        switch (tv_out_mode.N_lines) {
            case _624_lines:
            case _625_lines:

                switch (line_active) {
                    case 0:
                    case 1:
                        //|___|--|___|--| type=1
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        output_buffer8 += video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        is_line_visible = false;
                        break;

                    case 2:
                        // ____|--|_|----type=2
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        output_buffer8 += video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 3:
                    case 4: //|_|----|_|---- type=0
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;

                    case 5: break; //шаблон как у видимой строки, но без изображения


                    case 310:
                    case 311:
                        //|_|----|_|---- type=0
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 312:
                        //|_|---|____|--| type=3
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        is_line_visible = false;
                        break;
                    case 313:
                    case 314:
                        //|___|--|___|--| type=1
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        output_buffer8 += video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        is_line_visible = false;
                        break;
                    case 315:
                    case 316:
                        //|_|----|_|---- type=0
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 317:
                        //|_|---------type=4
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 622:
                        //|__|---|_|----type=5
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size);
                        output_buffer8 += video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                }
                break;
            case _524_lines:
            case _525_lines:

                switch (line_active) {
                    case 0:
                    case 1:
                    case 2:
                        //|_|----|_|---- type=0
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 3:
                    case 4:
                    case 5:
                        //|___|--|___|--| type=1
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        output_buffer8 += video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        is_line_visible = false;
                        break;
                    case 6:
                    case 7:
                    case 8:

                        //|_|----|_|---- type=0
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;

                    case 262:
                        //|__|---|_|----type=5
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size);
                        output_buffer8 += video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 263:
                    case 264:
                        //|_|----|_|---- type=0
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 265:
                        //
                        //|_|---|____|--| type=3
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        is_line_visible = false;
                        break;
                    case 266:
                    case 267:

                        // PIO_VIDEO->txf[SM_video]=v_mode.NO_SYNC_TMPL|(v_mode.NO_SYNC_TMPL<<8);
                        //|___|--|___|--| type=1
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        output_buffer8 += video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        is_line_visible = false;
                        break;
                    case 268:

                        // ____|--|_|----type=2
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, (video_mode.H_len / 2) - video_mode.sync_size);
                        output_buffer8 += (video_mode.H_len / 2) - video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL, video_mode.sync_size);
                        output_buffer8 += video_mode.sync_size;
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 269:
                    case 270:
                        //|_|----|_|---- type=0
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        output_buffer8 += (video_mode.H_len / 2) - (video_mode.sync_size / 2);
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len / 2) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;
                    case 271:

                        //|_|---------type=4
                        tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size / 2);
                        output_buffer8 += video_mode.sync_size / 2;
                        tv_fill_u8(output_buffer8, video_mode.NO_SYNC_TMPL,
                               (video_mode.H_len) - (video_mode.sync_size / 2));
                        is_line_visible = false;
                        break;


                    default:
                        break;
                }
                break;
        }

        int li = 0;

        if (tv_out_mode.tv_system == g_TV_OUT_PAL) {
            li = g_str_index & 1;


            // static bool is_even_frame;

            //   dec_str+=2;
            //625 строк
            //  if (false)
            if (tv_out_mode.cb_sync_PI_shift_lines) {
                if (tv_out_mode.cb_sync_PI_shift_half_frame) {
                    if ((line_active == 0) ||
                        ((line_active == (uint32_t)(video_mode.N_lines / 2)) && (
                             (tv_out_mode.N_lines == _625_lines) || (tv_out_mode.N_lines == _525_lines)))) {
                        dec_str += 2;
                        static bool is_inv;
                        if (is_inv) {
                            cb[0] = cbINV[0];
                            conv_color[0] = conv_colorINV[0];

                            cb[1] = cbINV[1];
                            conv_color[1] = conv_colorINV[1];
                        }
                        else {
                            cb[0] = cbNORM[0];
                            conv_color[0] = conv_colorNORM[0];
                            cb[1] = cbNORM[1];
                            conv_color[1] = conv_colorNORM[1];
                        }
                        is_inv = !is_inv;
                    } //нейтрализация сдвига фазы "лишней строки"(не кратной 4)
                    // if ((tv_out_mode.N_lines==_625_lines)||(tv_out_mode.N_lines==_525_lines))
                    // 	if (line_active==v_mode.N_lines/2)  {g_str_index+=1;dec_str+=2;}
                }
            }
            else {
                if (tv_out_mode.cb_sync_PI_shift_half_frame) {
                    if ((line_active == 0)) {
                        g_str_index += 2;
                        dec_str += 2;
                    } //нейтрализация сдвига фазы "лишней строки"(не кратной 4)
                    if ((tv_out_mode.N_lines == _625_lines) || (tv_out_mode.N_lines == _525_lines))
                        if (line_active == (uint32_t)(video_mode.N_lines / 2)) {
                            g_str_index += 2;
                            dec_str += 2;
                        }
                }

                dec_str += 1;

                switch (g_str_index & 3) {
                    case 0:
                        cb[0] = cbNORM[0];
                        conv_color[0] = conv_colorNORM[0];
                        break;
                    case 3:
                        cb[1] = cbNORM[1];
                        conv_color[1] = conv_colorNORM[1];
                        break;
                    case 2:
                        cb[0] = cbINV[0];
                        conv_color[0] = conv_colorINV[0];
                        break;
                    case 1:
                        cb[1] = cbINV[1];
                        conv_color[1] = conv_colorINV[1];


                    default:
                        break;
                }
            }
        }

        else {
            if (tv_out_mode.cb_sync_PI_shift_lines) //сдвиг фазы поднесущей соседних строк относительно ССИ на пи
            {
                dec_str = 2;
            }
            else {
                g_str_index += 1;
            }

            if (tv_out_mode.cb_sync_PI_shift_half_frame) {
                if ((line_active == 0)) {
                    dec_str ^= 2;
                    g_str_index -= 1;
                } //нейтрализация сдвига фазы "лишней строки"(не кратной 4)
                if ((tv_out_mode.N_lines == _625_lines) || (tv_out_mode.N_lines == _525_lines))
                    if (line_active == (uint32_t)(video_mode.N_lines / 2)) {
                        dec_str ^= 2;
                        g_str_index -= 1;
                    }
            }
            li = (g_str_index) & 1;
        };


        //ТВ строка с изображением
        if (is_line_visible) {
            tv_fill_u8(output_buffer8, video_mode.SYNC_TMPL, video_mode.sync_size);
            tv_fill_u8(output_buffer8 + video_mode.sync_size, video_mode.NO_SYNC_TMPL,
                   video_mode.begin_img_shx - video_mode.sync_size);
            int post_img_clear = 60;
            tv_fill_u8(output_buffer8 + (video_mode.H_len - post_img_clear), video_mode.NO_SYNC_TMPL, post_img_clear);


            // // //цветовая вспышка
            int mul_sh = 19;
            if (tv_out_mode.c_freq == _4433619) mul_sh = 23; //сдвиг вспышки для более высокой частоты
            if (li) tv_copy_u8(output_buffer8 + 0 + mul_sh * 4, cb[1], 40);
            else tv_copy_u8(output_buffer8 + 0 + mul_sh * 4, cb[0], 40);

            //цветовая вспышка V2

            // uint32_t* out_buf32_cb=(uint32_t*)lines_buf[lines_buf_inx];
            // out_buf32_cb+=19;//сдвиг начала цветовой вспышки

            // uint32_t* cb32=cb[li];
            // for(int i=10;i--;)*out_buf32_cb++=*cb32++;


            output_buffer8 += video_mode.begin_img_shx;
            //di коэффициент сжатия с учётом количества строк и частоты поднесущей
            uint16_t di = 0x100;
            int d_end = 0;
            int buffer_shift = 0;
            int y = -1;

            switch (tv_out_mode.N_lines) {
                case _624_lines:
                case _625_lines:
                    di = (tv_out_mode.c_freq == _4433619) ? 0xD7 / 2 : 0x10B / 2;
                    d_end = (tv_out_mode.c_freq == _4433619) ? 152 : 118;
                    buffer_shift = (tv_out_mode.c_freq == _4433619) ? 72 : 60;
                    if ((line_active > 4) && (line_active < 310)) { y = line_active - 23; }; //-23
                    if ((line_active > 317) && (line_active < 622)) { y = line_active - 335; }; //-335
                    y -= 24;
                    break;
                case _524_lines:
                case _525_lines:
                    di = (tv_out_mode.c_freq == _4433619) ? 0xB6 / 2 : 0xDE / 2;


                    if ((line_active > 8) && (line_active < 262)) { y = line_active - 20; };
                    if ((line_active > 271)) { y = line_active - 282; };
                    break;
            }

            if ((y >= 240) || (y < 0) || (input_buffer == NULL)) {
                //вне изображения
                tv_fill_u8(output_buffer8, video_mode.LVL_BLACK_TMPL, video_mode.img_W);
            }
            else {
                //зона изображения
                //цветовая вспышка(тест в зоне изображения)
                // if (li)	tv_copy_u8(out_buf8-v_mode.begin_img_shx+22*4,cb[1],40);
                // else tv_copy_u8(out_buf8-v_mode.begin_img_shx+22*4,cb[0],40);


                // tv_fill_u8(out_buf8,v_mode.LVL_BLACK_TMPL,v_mode.img_W);	//test


                //if (active_out==g_TV_OUT_PAL) out_buf8+=33;


                // uint16_t* out_buf16=(uint16_t*)lines_buf[lines_buf_inx];//(((uint32_t)out_buf8)&0xfffffffe);
                // out_buf16+=v_mode.begin_img_shx/2;

                uint32_t* out_buf32 = (uint32_t *)lines_buf[lines_buf_inx];
                out_buf32 += video_mode.begin_img_shx / 4;

                /*
                if (tv_out_mode.mode_bpp == g_mode_320x240x4bpp) {
                    uint8_t* vbuf8 = vbuf + (line_inx) * g_buf.width / 2;
                    // uint16_t c16=(v_mode.LVL_BLACK_TMPL)|(v_mode.LVL_BLACK_TMPL<<8);

                    uint8_t c8 = *vbuf8;
                    uint32_t cout32;
                    cout32 = conv_color[li][c8 & 0xf];
                    // uint8_t* c_4=&conv_color[0][c8&0xf];
                    uint8_t* c_4 = &cout32;


                    out_buf8 += buf_sh;

                    bool is_read_buf = false;

                    if (vbuf != NULL)
                        for (int i = 0; i < (v_mode.img_W - d_end) / 4; i++)
                        // for(int i=0;i<(g_buf.width*2);i++)
                        {
                            *out_buf8++ = c_4[0];
                            next_ibuf -= di;
                            if (next_ibuf <= 0) {
                                if (is_read_buf) {
                                    c8 = *(++vbuf8);
                                    cout32 = conv_color[li][c8 & 0xf];
                                }
                                else cout32 = conv_color[li][c8 >> 4];
                                next_ibuf += 0x100;
                                is_read_buf = !is_read_buf;
                            }

                            *out_buf8++ = c_4[1];
                            next_ibuf -= di;
                            if (next_ibuf <= 0) {
                                if (is_read_buf) {
                                    c8 = *(++vbuf8);
                                    cout32 = conv_color[li][c8 & 0xf];
                                }
                                else cout32 = conv_color[li][c8 >> 4];
                                next_ibuf += 0x100;
                                is_read_buf = !is_read_buf;
                            }

                            *out_buf8++ = c_4[2];
                            next_ibuf -= di;
                            if (next_ibuf <= 0) {
                                if (is_read_buf) {
                                    c8 = *(++vbuf8);
                                    cout32 = conv_color[li][c8 & 0xf];
                                }
                                else cout32 = conv_color[li][c8 >> 4];
                                next_ibuf += 0x100;
                                is_read_buf = !is_read_buf;
                            }

                            *out_buf8++ = c_4[3];
                            next_ibuf -= di;
                            if (next_ibuf <= 0) {
                                if (is_read_buf) {
                                    c8 = *(++vbuf8);
                                    cout32 = conv_color[li][c8 & 0xf];
                                }
                                else cout32 = conv_color[li][c8 >> 4];
                                next_ibuf += 0x100;
                                is_read_buf = !is_read_buf;
                            }
                        }


                    // }
                }
                else
                */
                if (input_buffer != NULL) {
                    if (overlay_enabled && y >= OVERLAY_BAR_Y) {
                        const int overlay_y = y - OVERLAY_BAR_Y;
                        const int out_width = video_mode.img_W - d_end;
                        output_buffer8 += buffer_shift;

                        if (overlay_y >= 2 && overlay_y < 10) {
                            const uint8_t overlay_index = overlay_text_index;
                            tv_render_text_scanline(output_buffer8, out_width, li,
                                                    overlay_text_cells[overlay_index],
                                                    overlay_y - 2);
                        } else {
                            tv_px_exact(output_buffer8, conv_color[li][200], 0, out_width);
                        }
                    } else switch (tv_out_mode.mode_bpp) {
                        case TEXTMODE_DEFAULT: {
                            const int out_width = video_mode.img_W - d_end;
                            const int text_row = y >> 3;
                            const int glyph_y = y & 7;
                            output_buffer8 += buffer_shift;
                            tv_render_text_scanline(output_buffer8, out_width, li,
                                                    text_buffer + text_row * (TEXTMODE_COLS * 2),
                                                    glyph_y);
                        }
                        break;
                        case GRAPHICSMODE_3X3: {
                            /* Watara fullscreen 4:3.  The emulated LCD is
                             * 160x160; map it to the complete logical
                             * 320x240 TV raster before the analog sample
                             * conversion.  Keep chroma phase tied to the
                             * physical output sample, not to source pixels. */
                            const int out_width = video_mode.img_W - d_end;
                            const int source_y = (y * 171) >> 8; // y * 2 / 3 for y < 240
                            const uint8_t *source = input_buffer +
                                                    source_y * graphics_buffer.width;

                            output_buffer8 += buffer_shift;
                            tv_runs_3x3(out_width); // sample i: source pixel i * 160 / out_width
                            const uint32_t* conv = conv_color[li];
                            const int n = tv_3x3_runs.n, fast = tv_3x3_runs.fast;
                            tv_px_span8(output_buffer8, conv, source, tv_3x3_start, fast);
                            for (int x = fast; x < n; x++)
                                tv_px_exact(output_buffer8, conv[source[x]], tv_3x3_start[x], tv_3x3_run[x]);
                        }
                        break;
                        case GRAPHICSMODE_DEFAULT: {
                            const int out_width = video_mode.img_W - d_end;
                            const uint32_t* conv = conv_color[li];
                            if (y < graphics_buffer.shift_y || y >= (int)graphics_buffer.height + graphics_buffer.shift_y) {
                                tv_px_exact(output_buffer8, conv[200], 0, out_width);
                            } else {
                                //для 8-битного буфера
                                const uint8_t* input_buffer8 = input_buffer + (y-graphics_buffer.shift_y) * graphics_buffer.width;
                                output_buffer8 += buffer_shift;
                                tv_runs_step(out_width, di);
                                const int n = tv_step_runs.n, fast = tv_step_runs.fast;
                                const int sx = graphics_buffer.shift_x;
                                const int w = (int)graphics_buffer.width;
                                /* pixel 0: the border (todo bgcolor) or the first byte >> 4;
                                 * pixels sx+1 .. sx+w-1 the source from its next byte,
                                 * the others the border, as the per-sample loop chose */
                                const uint8_t* src = input_buffer8 + (sx ? 0 : 1);
                                const uint32_t border = conv[200];
                                const uint32_t first = sx ? border : conv[input_buffer8[0] >> 4];
                                if (n > 0) {
                                    if (fast > 0) tv_px4(output_buffer8, first, tv_step_start[0]);
                                    else tv_px_exact(output_buffer8, first, tv_step_start[0], tv_step_run[0]);
                                }
                                int a = sx + 1 < n ? sx + 1 : n; // the left border: pixels [1, a)
                                if (a > 1)
                                    tv_px_exact(output_buffer8, border, tv_step_start[1],
                                                (a < n ? tv_step_start[a] : out_width) - tv_step_start[1]);
                                int b = sx + w < n ? sx + w : n; // the source: pixels [a, b)
                                if (b > a) {
                                    const int f = b < fast ? b : fast;
                                    if (f > a) tv_px_span4(output_buffer8, conv, src, tv_step_start + a, f - a);
                                    for (int x = f > a ? f : a; x < b; x++)
                                        tv_px_exact(output_buffer8, conv[src[x - sx - 1]],
                                                    tv_step_start[x], tv_step_run[x]);
                                }
                                if (b < 1) b = 1;
                                if (b < n) // the right border to the line end
                                    tv_px_exact(output_buffer8, border, tv_step_start[b], out_width - tv_step_start[b]);
                            }
                        }
                        break;
                        default: // the other modes are not drawn by this driver
                            break;
                    }
                }
            }
        }

        //управление длиной строки
        transfer_count_DMA_CTRL[dma_inx_out] = video_mode.H_len - dec_str;
        rd_addr_DMA_CTRL[dma_inx_out] = (uint32_t)&lines_buf[lines_buf_inx];
        //включаем заполненный буфер в данные для вывода
        dma_inx_out = (dma_inx_out + 1) % (N_LINE_BUF_DMA);
        dma_inx = (N_LINE_BUF_DMA - 2 + ((dma_channel_hw_addr(dma_chan_ctrl)->read_addr - (uint32_t)rd_addr_DMA_CTRL) /
                                         4)) % (N_LINE_BUF_DMA);
        // dma_inx=(N_LINE_BUF_DMA-2+((dma_channel_hw_addr(dma_chan_ctrl)->read_addr-(uint32_t)rd_addr_DMA_CTRL)/4))%(N_LINE_BUF_DMA);
    }
    return true;
}

void graphics_set_overlay(const char *text, bool enabled) {
    if (enabled && text) {
        const uint8_t next = overlay_text_index ^ 1u;
        uint8_t *cells = overlay_text_cells[next];
        for (int i = 0; i < TEXTMODE_COLS; ++i) {
            cells[i * 2] = ' ';
            cells[i * 2 + 1] = 0x0f; /* white on black, text-mode palette */
        }

        int len = 0;
        while (len < OVERLAY_TEXT_MAX && text[len]) ++len;
        const int start = (TEXTMODE_COLS - len) / 2;
        for (int i = 0; i < len; ++i)
            cells[(start + i) * 2] = (uint8_t)text[i];

        __asm volatile ("dmb" ::: "memory");
        overlay_text_index = next;
    }
    __asm volatile ("dmb" ::: "memory");
    overlay_enabled = enabled;
}

void graphics_set_buffer(uint8_t* buffer, const uint16_t width, const uint16_t height) {
    graphics_buffer.data = buffer;
    graphics_buffer.width = width;
    graphics_buffer.height = height;
}

//выделение и настройка общих ресурсов - 4 DMA канала, PIO программ и 2 SM
void graphics_init() {
    memcpy(tv_font_6x8_sram, font_6x8, sizeof(tv_font_6x8_sram));
    memcpy(tv_textmode_palette_sram, textmode_palette, sizeof(tv_textmode_palette_sram));
    //настройка PIO
    SM_video = pio_claim_unused_sm(PIO_VIDEO, true);
    //выделение  DMA каналов
    dma_chan_ctrl = dma_claim_unused_channel(true);
    dma_chan_ctrl2 = dma_claim_unused_channel(true);
    dma_chan = dma_claim_unused_channel(true);


    //---------------

    //заполнение палитры по умолчанию(ч.б.)
    for (int ci = 0; ci < 256; ci++) graphics_set_palette(ci, (ci << 16) | (ci << 8) | ci); //


    //настройка рабочей SM TV

    uint offs_prg0 = 0;
    offs_prg0 = pio_add_program(PIO_VIDEO, &program_pio_TV);

    pio_sm_config c_c = pio_get_default_sm_config();

    sm_config_set_wrap(&c_c, offs_prg0, offs_prg0 + (program_pio_TV.length - 1));
    for (int i = 0; i < 8; i++) {
        gpio_set_slew_rate(TV_BASE_PIN + i, GPIO_SLEW_RATE_FAST);
        pio_gpio_init(PIO_VIDEO, TV_BASE_PIN + i);
        gpio_set_drive_strength(TV_BASE_PIN + i, GPIO_DRIVE_STRENGTH_12MA);
        gpio_set_slew_rate(TV_BASE_PIN + i, GPIO_SLEW_RATE_FAST);
    }
    pio_sm_set_consecutive_pindirs(PIO_VIDEO, SM_video, TV_BASE_PIN, 8, true); //конфигурация пинов на выход
    sm_config_set_out_pins(&c_c, TV_BASE_PIN, 8);

    sm_config_set_out_shift(&c_c, true, true, 8); //16,32
    sm_config_set_fifo_join(&c_c, PIO_FIFO_JOIN_TX);

    pio_sm_init(PIO_VIDEO, SM_video, offs_prg0, &c_c);
    pio_sm_set_enabled(PIO_VIDEO, SM_video, true);

    //установка параметров по умолчанию
    graphics_set_modeTV(tv_out_mode);

    //настройки DMA

    //основной рабочий канал
    dma_channel_config cfg_dma = dma_channel_get_default_config(dma_chan);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_8);
    channel_config_set_chain_to(&cfg_dma, dma_chan_ctrl2); // chain to other channel

    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, false);


    uint dreq = DREQ_PIO1_TX0 + SM_video;
    if (PIO_VIDEO == pio0) dreq = DREQ_PIO0_TX0 + SM_video;
    channel_config_set_dreq(&cfg_dma, dreq);

    dma_channel_configure(
        dma_chan,
        &cfg_dma,
        &PIO_VIDEO->txf[SM_video], // Write address
        lines_buf[0], // read address
        video_mode.H_len / 1, //
        false // Don't start yet
    );

    //контрольный канал для основного(адрес чтения)
    cfg_dma = dma_channel_get_default_config(dma_chan_ctrl);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan); // chain to other channel

    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, false);
    channel_config_set_ring(&cfg_dma,false, 2 + N_LINE_BUF_log2);


    dma_channel_configure(
        dma_chan_ctrl,
        &cfg_dma,
        &dma_hw->ch[dma_chan].read_addr, // Write address
        // &dma_hw->ch[dma_chan].al2_transfer_count,
        rd_addr_DMA_CTRL, // read address
        1, //
        false // Don't start yet
    );


    //контрольный канал для основного(количество транзакций)
    cfg_dma = dma_channel_get_default_config(dma_chan_ctrl2);
    channel_config_set_transfer_data_size(&cfg_dma, DMA_SIZE_32);
    channel_config_set_chain_to(&cfg_dma, dma_chan_ctrl); // chain to other channel

    channel_config_set_read_increment(&cfg_dma, true);
    channel_config_set_write_increment(&cfg_dma, false);
    channel_config_set_ring(&cfg_dma,false, 2 + N_LINE_BUF_log2);

    for (int i = 0; i < N_LINE_BUF_DMA; i++) {
        transfer_count_DMA_CTRL[i] = video_mode.H_len;
        rd_addr_DMA_CTRL[i] = (uint32_t)&lines_buf[i & (N_LINE_BUF - 1)];
    }

    dma_channel_configure(
        dma_chan_ctrl2,
        &cfg_dma,
        &dma_hw->ch[dma_chan].transfer_count, // Write address
        // &dma_hw->ch[dma_chan].al2_transfer_count,
        transfer_count_DMA_CTRL, // read address
        1, //
        false // Don't start yet
    );


    dma_start_channel_mask((1u << dma_chan_ctrl2));

    int hz = 30000;
    if (!alarm_pool_add_repeating_timer_us(alarm_pool_create(2, 16), 1000000 / hz, video_timer_callbackTV, NULL,
                                           &video_timer)) {
        return;
    }
    // graphics_get_default_modeTV();
    graphics_set_modeTV(tv_out_mode);
    // FIXME сделать конфигурацию пользователем
    graphics_set_palette(200, RGB888(0x00, 0x00, 0x00)); //black
    graphics_set_palette(201, RGB888(0x00, 0x00, 0xC4)); //blue
    graphics_set_palette(202, RGB888(0x00, 0xC4, 0x00)); //green
    graphics_set_palette(203, RGB888(0x00, 0xC4, 0xC4)); //cyan
    graphics_set_palette(204, RGB888(0xC4, 0x00, 0x00)); //red
    graphics_set_palette(205, RGB888(0xC4, 0x00, 0xC4)); //magenta
    graphics_set_palette(206, RGB888(0xC4, 0x7E, 0x00)); //brown
    graphics_set_palette(207, RGB888(0xC4, 0xC4, 0xC4)); //light gray
    graphics_set_palette(208, RGB888(0x4E, 0x4E, 0x4E)); //dark gray
    graphics_set_palette(209, RGB888(0x4E, 0x4E, 0xDC)); //light blue
    graphics_set_palette(210, RGB888(0x4E, 0xDC, 0x4E)); //light green
    graphics_set_palette(211, RGB888(0x4E, 0xF3, 0xF3)); //light cyan
    graphics_set_palette(212, RGB888(0xDC, 0x4E, 0x4E)); //light red
    graphics_set_palette(213, RGB888(0xF3, 0x4E, 0xF3)); //light magenta
    graphics_set_palette(214, RGB888(0xF3, 0xF3, 0x4E)); //yellow
    graphics_set_palette(215, RGB888(0xFF, 0xFF, 0xFF)); //white
};

void graphics_set_textbuffer(uint8_t* buffer) {
    text_buffer = buffer;
};

void graphics_set_offset(const int x, const int y) {
    // Four DAC samples form one colour-carrier period.
    graphics_buffer.shift_x = (x / 4) * 4;
    graphics_buffer.shift_y = y;
};

void clrScr(const uint8_t color) {
    if (text_buffer)
        memset(text_buffer, 0, TEXTMODE_COLS * TEXTMODE_ROWS * 2);
}

void graphics_set_mode(const enum graphics_mode_t mode) {
    tv_out_mode.mode_bpp = mode;

    // PAL/NTSC is a coherent timing set, not independent parameters.
    if (tv_out_mode.tv_system == g_TV_OUT_PAL) {
        tv_out_mode.N_lines = _624_lines;
        tv_out_mode.c_freq = _4433619;
    } else {
        tv_out_mode.N_lines = _524_lines;
        tv_out_mode.c_freq = _3579545;
    }
    tv_out_mode.cb_sync_PI_shift_lines = false;
    tv_out_mode.cb_sync_PI_shift_half_frame = true;

    graphics_set_modeTV(tv_out_mode);
    clrScr(0);
}

void __not_in_flash_func(adjust_clk)(void) {
    if (SM_video == -1) return;
    const double color_freq =
        tv_out_mode.c_freq == _3579545 ? 3.579545e6 : 4.43361875e6;
    pio_sm_set_clkdiv(PIO_VIDEO, SM_video,
                      (float)(clock_get_hz(clk_sys) / (color_freq * 4)));
}
