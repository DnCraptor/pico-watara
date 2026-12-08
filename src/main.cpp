#include <pico.h>

#include "main.h"
#ifdef PICO_RP2350
#include <hardware/regs/qmi.h>
#include <hardware/structs/qmi.h>
#endif

#include <cstdio>
#include <cstring>
#include <hardware/flash.h>
#include <hardware/clocks.h>
#include <hardware/vreg.h>
#include <pico/multicore.h>
#include <pico/stdlib.h>
#include <hardware/watchdog.h>

extern "C" {
#include <potator/supervision.h>
#include "potator/sound.h"
}
#include "frame.h"
#include <graphics.h>
#include "audio.h"
#include "psram.h"
#include "clocks.h"
#include "sdcard.h"

#include "nespad.h"
#include "ff.h"
#include "ps2kbd_mrmltr.h"

#define HOME_DIR "\\WATARA"
#define SAVE_DIR "/.config/watara"
extern char __flash_binary_end;
#define FLASH_TARGET_OFFSET (((((uintptr_t)&__flash_binary_end - XIP_BASE) / FLASH_SECTOR_SIZE) + 4) * FLASH_SECTOR_SIZE)
static uintptr_t rom = XIP_BASE + FLASH_TARGET_OFFSET;

#define AUDIO_SAMPLE_RATE SV_SAMPLE_RATE
#define AUDIO_BUFFER_SIZE ((SV_SAMPLE_RATE / 60) << 1)

char __uninitialized_ram(filename[256]);
static uint32_t __uninitialized_ram(rom_size) = 0;
static volatile bool render_ready = false;
static bool rom_image_damaged = false;
#define CLOCKS_RESET_MAGIC 0x4B4C4352u
static volatile uint32_t __uninitialized_ram(clocks_reset_magic);

static FATFS fs;
bool volatile reboot = false;
bool limit_fps = true;
semaphore vga_start_semaphore;

uint8_t SCREEN[200][240];
uint8_t TEXT_BUFFER[TEXTMODE_COLS*TEXTMODE_ROWS*2];

SETTINGS settings = {
    .version = 5,
    .swap_ab = false,
    .aspect_ratio = false,
    .ghosting = 4,
    .palette = SV_COLOR_SCHEME_WATAROO,
    .save_slot = 0,
    .rgb0 = 0xCCFFFF,
    .rgb1 = 0xFFB266,
    .rgb2 = 0xCC0066,
    .rgb3 = 0x663300,
    .instant_ignition = false,
    .tv_system = 0,
    .gray_lines = 0,
    .gray_level = 1,
    .demo_duration = 0,
    .color_mode = true,
    .preset_rgb0 = 0,
    .preset_rgb1 = 0,
    .preset_rgb2 = 0,
    .preset_rgb3 = 0,
    .demo_name = true
};

uint32_t rgb0;
uint32_t rgb1;
uint32_t rgb2;
uint32_t rgb3;

static const uint32_t preset_rgb0[] = {
    0xD4FFFD, 0xD4FFF3, 0xFFF2FC, 0xE9E9FF, 0xE9FAFF, 0xE9FFF4,
    0xF5FFE9, 0xFFF8E9, 0xFFF1F0, 0xD4FFDA, 0xEDFFD4
};
// Spreadsheet columns B..G are Cold; H..L are Warm.
static const uint32_t preset_rgb1_cold[] = {
    0x139566, 0x3DB4DF, 0x009999, 0x7296B6, 0xC0CBD5, 0xC3D5B5
};
static const uint32_t preset_rgb1_warm[] = { 0xE8AE74, 0xFC8AEC, 0xF1B77D, 0xFFF279, 0xE0A3F1 };
static const uint32_t preset_rgb2_cold[] = { 0x106F4C, 0x1C5165, 0x006565, 0x496074, 0xA3AFB9, 0xA2B197 };
static const uint32_t preset_rgb2_warm[] = { 0xF79036, 0xE07100, 0xD58B41, 0xD8C835, 0xE98EA8 };
static const uint32_t preset_rgb3[] = {
    0x6C6800, 0x6B0400, 0x366C00, 0x006C48, 0x00686C, 0x00326C,
    0x04006C, 0x44006C, 0x6C0044, 0x6C0004, 0x000000
};
static constexpr uint8_t PRESET_RGB1_COLD_COUNT = count_of(preset_rgb1_cold);
static constexpr uint8_t PRESET_RGB1_COUNT = count_of(preset_rgb1_cold) + count_of(preset_rgb1_warm);
static constexpr uint8_t PRESET_RGB2_COLD_COUNT = count_of(preset_rgb2_cold);
static constexpr uint8_t PRESET_RGB2_COUNT = count_of(preset_rgb2_cold) + count_of(preset_rgb2_warm);
static constexpr uint8_t PALETTE_CUSTOM = SV_COLOR_SCHEME_COUNT;
static constexpr uint8_t PALETTE_CUSTOM_PRESET = SV_COLOR_SCHEME_COUNT + 1;
static constexpr uint8_t PALETTE_CUSTOM_RANDOM = SV_COLOR_SCHEME_COUNT + 2;

static uint32_t preset_rgb1_at(uint8_t i) {
    return i < PRESET_RGB1_COLD_COUNT ? preset_rgb1_cold[i] : preset_rgb1_warm[i - PRESET_RGB1_COLD_COUNT];
}
static uint32_t preset_rgb2_at(uint8_t i) {
    return i < PRESET_RGB2_COLD_COUNT ? preset_rgb2_cold[i] : preset_rgb2_warm[i - PRESET_RGB2_COLD_COUNT];
}

static uint32_t palette_random_state = 0x6D2B79F5u;
static uint32_t palette_random_next() {
    uint32_t x = palette_random_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return palette_random_state = x;
}
static void randomize_custom_palette() {
    palette_random_state ^= (uint32_t)time_us_64() ^ (uint32_t)(time_us_64() >> 32);
    rgb0 = preset_rgb0[palette_random_next() % count_of(preset_rgb0)];
    // RGB1/RGB2 are paired crosswise: Cold + Warm or Warm + Cold.
    const uint8_t i1 = palette_random_next() % PRESET_RGB1_COUNT;
    rgb1 = preset_rgb1_at(i1);
    if (i1 < PRESET_RGB1_COLD_COUNT)
        rgb2 = preset_rgb2_warm[palette_random_next() % count_of(preset_rgb2_warm)];
    else
        rgb2 = preset_rgb2_cold[palette_random_next() % count_of(preset_rgb2_cold)];
    rgb3 = preset_rgb3[palette_random_next() % count_of(preset_rgb3)];
}

volatile uint8_t watara_gray_lines = 0;
volatile uint8_t watara_gray_level = 1;

static kbd_t keyboard = {
    .bits = { false, false, false, false, false, false, false, false },
    .h_code = -1
};
controller gamepad1 = { false, false, false, false, false, false, false, false };
//static input_bits_t gamepad2_bits = { false, false, false, false, false, false, false, false };

bool swap_ab = false;

void gamepad1_update() {
    nespad_read();

    if ((nespad_state & DPAD_DOWN) && (nespad_state & DPAD_UP)) nespad_state = 0;
    
    if (settings.swap_ab) {
        gamepad1.bits.b = keyboard.bits.a || (nespad_state & DPAD_A) != 0;
        gamepad1.bits.a = keyboard.bits.b || (nespad_state & DPAD_B) != 0;
    } else {
        gamepad1.bits.a = keyboard.bits.a || (nespad_state & DPAD_A) != 0;
        gamepad1.bits.b = keyboard.bits.b || (nespad_state & DPAD_B) != 0;
    }

    gamepad1.bits.select = keyboard.bits.select || (nespad_state & DPAD_SELECT) != 0;
    gamepad1.bits.start = keyboard.bits.start || (nespad_state & DPAD_START) != 0;
    gamepad1.bits.up = keyboard.bits.up || (nespad_state & DPAD_UP) != 0;
    gamepad1.bits.down = keyboard.bits.down ||(nespad_state & DPAD_DOWN) != 0;
    gamepad1.bits.left = keyboard.bits.left || (nespad_state & DPAD_LEFT) != 0;
    gamepad1.bits.right = keyboard.bits.right || (nespad_state & DPAD_RIGHT) != 0;
}

static bool isInReport(hid_keyboard_report_t const* report, const unsigned char keycode) {
    for (unsigned char i: report->keycode) {
        if (i == keycode) {
            return true;
        }
    }
    return false;
}

static volatile bool altPressed = false;
static volatile bool ctrlPressed = false;
static volatile uint8_t fxPressedV = 0;
static volatile bool pageUpPressed = false;
static volatile bool pageDownPressed = false;
static volatile bool palette_random_requested = false;
static volatile bool palette_random_save_requested = false;
static volatile bool palette_save_requested = false;
static volatile bool palette_default_requested = false;
static volatile bool filebrowser_toggle_requested = false;
static bool browser_f10_menu = false;
// Written by USB/keyboard (core 1), consumed by the file browser (core 0).
static volatile bool replay_browser_active = false;
static volatile uint8_t replay_browser_command = 0;
enum replay_launch_t : uint8_t { REPLAY_LAUNCH_NORMAL, REPLAY_LAUNCH_RECORD, REPLAY_LAUNCH_PLAY };
static replay_launch_t replay_launch = REPLAY_LAUNCH_NORMAL;

void
__not_in_flash_func(process_kbd_report)(hid_keyboard_report_t const* report, hid_keyboard_report_t const* prev_report) {
    /* printf("HID key report modifiers %2.2X report ", report->modifier);
    for (unsigned char i: report->keycode)
        printf("%2.2X", i);
    printf("\r\n");
     */
    if (replay_browser_active) {
        if (isInReport(report, HID_KEY_R) && !isInReport(prev_report, HID_KEY_R))
            replay_browser_command = 'R';
        if (isInReport(report, HID_KEY_P) && !isInReport(prev_report, HID_KEY_P))
            replay_browser_command = 'P';
    }
    uint8_t h_code = -1;
    if ( isInReport(report, HID_KEY_0) || isInReport(report, HID_KEY_KEYPAD_0)) h_code = 0;
    else if ( isInReport(report, HID_KEY_1) || isInReport(report, HID_KEY_KEYPAD_1)) h_code = 1;
    else if ( isInReport(report, HID_KEY_2) || isInReport(report, HID_KEY_KEYPAD_2)) h_code = 2;
    else if ( isInReport(report, HID_KEY_3) || isInReport(report, HID_KEY_KEYPAD_3)) h_code = 3;
    else if ( isInReport(report, HID_KEY_4) || isInReport(report, HID_KEY_KEYPAD_4)) h_code = 4;
    else if ( isInReport(report, HID_KEY_5) || isInReport(report, HID_KEY_KEYPAD_5)) h_code = 5;
    else if ( isInReport(report, HID_KEY_6) || isInReport(report, HID_KEY_KEYPAD_6)) h_code = 6;
    else if ( isInReport(report, HID_KEY_7) || isInReport(report, HID_KEY_KEYPAD_7)) h_code = 7;
    else if ( isInReport(report, HID_KEY_8) || isInReport(report, HID_KEY_KEYPAD_8)) h_code = 8;
    else if ( isInReport(report, HID_KEY_9) || isInReport(report, HID_KEY_KEYPAD_9)) h_code = 9;
    else if ( isInReport(report, HID_KEY_A)) h_code = 10;
    else if ( isInReport(report, HID_KEY_B)) h_code = 11;
    else if ( isInReport(report, HID_KEY_C)) h_code = 12;
    else if ( isInReport(report, HID_KEY_D)) h_code = 13;
    else if ( isInReport(report, HID_KEY_E)) h_code = 14;
    else if ( isInReport(report, HID_KEY_F)) h_code = 15;
    keyboard.h_code = h_code;
    keyboard.bits.start = isInReport(report, HID_KEY_ENTER) || isInReport(report, HID_KEY_KEYPAD_ENTER);
    keyboard.bits.select = isInReport(report, HID_KEY_BACKSPACE) || isInReport(report, HID_KEY_ESCAPE) || isInReport(report, HID_KEY_KEYPAD_ADD);

    keyboard.bits.a = isInReport(report, HID_KEY_Z) || isInReport(report, HID_KEY_O) || isInReport(report, HID_KEY_KEYPAD_0);
    keyboard.bits.b = isInReport(report, HID_KEY_X) || (!replay_browser_active && isInReport(report, HID_KEY_P)) || isInReport(report, HID_KEY_KEYPAD_DECIMAL);

    bool b7 = isInReport(report, HID_KEY_KEYPAD_7);
    bool b9 = isInReport(report, HID_KEY_KEYPAD_9);
    bool b1 = isInReport(report, HID_KEY_KEYPAD_1);
    bool b3 = isInReport(report, HID_KEY_KEYPAD_3);

    keyboard.bits.up = b7 || b9 || isInReport(report, HID_KEY_ARROW_UP) || isInReport(report, HID_KEY_W) || isInReport(report, HID_KEY_KEYPAD_8);
    keyboard.bits.down = b1 || b3 || isInReport(report, HID_KEY_ARROW_DOWN) || isInReport(report, HID_KEY_S) || isInReport(report, HID_KEY_KEYPAD_2) || isInReport(report, HID_KEY_KEYPAD_5);
    keyboard.bits.left = b7 || b1 || isInReport(report, HID_KEY_ARROW_LEFT) || isInReport(report, HID_KEY_A) || isInReport(report, HID_KEY_KEYPAD_4);
    keyboard.bits.right = b9 || b3 || isInReport(report, HID_KEY_ARROW_RIGHT)  || isInReport(report, HID_KEY_D) || isInReport(report, HID_KEY_KEYPAD_6);

    altPressed = (report->modifier & 0x44u) || isInReport(report, HID_KEY_ALT_LEFT) || isInReport(report, HID_KEY_ALT_RIGHT);
    ctrlPressed = (report->modifier & 0x11u) || isInReport(report, HID_KEY_CONTROL_LEFT) || isInReport(report, HID_KEY_CONTROL_RIGHT);
    if (isInReport(report, HID_KEY_PAGE_UP) && !isInReport(prev_report, HID_KEY_PAGE_UP))
        pageUpPressed = true;
    if (isInReport(report, HID_KEY_PAGE_DOWN) && !isInReport(prev_report, HID_KEY_PAGE_DOWN))
        pageDownPressed = true;
    
    const bool reset_clocks = ctrlPressed && !altPressed && isInReport(report, HID_KEY_HOME);
    if (reset_clocks || (altPressed && ctrlPressed && isInReport(report, HID_KEY_DELETE))) {
        if (reset_clocks) {
            clocks_reset_magic = CLOCKS_RESET_MAGIC;
            __dmb();
        }
        watchdog_enable(100, true);
#if PICO_RP2350
        /* Nothing may touch PSRAM again after QMI is prepared for reset. */
        save_and_disable_interrupts();
        watara_psram_prepare_reset();
        set_sys_clock_khz(150000, false);
        vreg_set_voltage(VREG_VOLTAGE_1_10);
        sleep_ms(10);
#else
        set_sys_clock_khz(125000, false);
#endif
        watchdog_enable(10, true);
        while(true) {
            tight_loop_contents();
        }
    }
    if (ctrlPressed || altPressed) {
        uint8_t fxPressed = 0;
        if (isInReport(report, HID_KEY_F1)) fxPressed = 1;
        else if (isInReport(report, HID_KEY_F2)) fxPressed = 2;
        else if (isInReport(report, HID_KEY_F3)) fxPressed = 3;
        else if (isInReport(report, HID_KEY_F4)) fxPressed = 4;
        else if (isInReport(report, HID_KEY_F5)) fxPressed = 5;
        else if (isInReport(report, HID_KEY_F6)) fxPressed = 6;
        else if (isInReport(report, HID_KEY_F7)) fxPressed = 7;
        else if (isInReport(report, HID_KEY_F8)) fxPressed = 8;
        fxPressedV = fxPressed;
    } else {
        if (isInReport(report, HID_KEY_F6) && !isInReport(prev_report, HID_KEY_F6))
            palette_random_requested = true;
        if (isInReport(report, HID_KEY_F7) && !isInReport(prev_report, HID_KEY_F7))
            palette_random_save_requested = true;
        if (isInReport(report, HID_KEY_F8) && !isInReport(prev_report, HID_KEY_F8))
            palette_save_requested = true;
        if (isInReport(report, HID_KEY_F9) && !isInReport(prev_report, HID_KEY_F9))
            palette_default_requested = true;
        if (isInReport(report, HID_KEY_F10) && !isInReport(prev_report, HID_KEY_F10))
            filebrowser_toggle_requested = true;
    }
}

Ps2Kbd_Mrmltr ps2kbd(
    pio1,
    PS2KBD_GPIO_FIRST,
    process_kbd_report
);

static const uint8 palettes[SV_COLOR_SCHEME_COUNT][12] = {
        {   /* SV_COLOR_SCHEME_DEFAULT */
                252,  252,  252,
                168,  168,  168,
                84,   84,   84,
                0,    0,    0,
        },
        {   /* SV_COLOR_SCHEME_WATAROO */
                0x7b, 0xc7, 0x7b,
                0x52, 0xa6, 0x8c,
                0x2e, 0x62, 0x60,
                0x0d, 0x32, 0x2e,
        },
        {   /* SV_COLOR_SCHEME_BGB */
                224,  248,  208,
                136,  192,  112,
                52,   104,  86,
                8,    24,   32,
        },
        { // OCEAN SAND  
            0xD4, 0xFF, 0xF3,
            0x34, 0x9B, 0xC0,
            0xF7, 0x90, 0x36,
            0x00, 0x52, 0x52
        },
        { // AUTUMN FOREST  
            0xD4, 0xFF, 0xFD,
            0x13, 0x95, 0x66,
            0xF7, 0x90, 0x36,
            0x00, 0x52, 0x52
        },
        { // RED FOX
            0xD4, 0xFF, 0xFD,
            0xE8, 0xAE, 0x74,
            0xBD, 0x5F, 0x00,
            0x6B, 0x04, 0x00
        },
        { // MINT SAND  
            0xD4, 0xFF, 0xFD,
            0xFF, 0x80, 0x00,
            0x00, 0x99, 0x99,
            0x00, 0x52, 0x52
        },
        {   /* SV_COLOR_SCHEME_AMBER */
                252,  154,  0,
                168,  102,  0,
                84,   51,   0,
                0,    0,    0,
        },
        {   /* SV_COLOR_SCHEME_GREEN */
                50,   227,  50,
                34,   151,  34,
                17,   76,   17,
                0,    0,    0,
        },
        {   /* SV_COLOR_SCHEME_BLUE */
                0,    154,  252,
                0,    102,  168,
                0,    51,   84,
                0,    0,    0,
        },
        {   /* SV_COLOR_SCHEME_GB_DMG */
                0x57, 0x82, 0x00,
                0x31, 0x74, 0x00,
                0x00, 0x51, 0x21,
                0x00, 0x42, 0x0C,
        },
        {   /* SV_COLOR_SCHEME_GB_POCKET */
                0xA7, 0xB1, 0x9A,
                0x86, 0x92, 0x7C,
                0x53, 0x5f, 0x49,
                0x2A, 0x33, 0x25,
        },
        {   /* SV_COLOR_SCHEME_GB_LIGHT */
                0x01, 0xCB, 0xDF,
                0x01, 0xB6, 0xD5,
                0x26, 0x9B, 0xAD,
                0x00, 0x77, 0x8D,
        },
        {   /* SV_COLOR_SCHEME_BLOSSOM_PINK */
                0xF0, 0x98, 0x98,
                0xA8, 0x6A, 0x6A,
                0x60, 0x3C, 0x3C,
                0x18, 0x0F, 0x0F,
        },
        {   /* SV_COLOR_SCHEME_BUBBLES_BLUE */
                0x88, 0xD0, 0xF0,
                0x5F, 0x91, 0xA8,
                0x36, 0x53, 0x60,
                0x0D, 0x14, 0x18,
        },
        {   /* SV_COLOR_SCHEME_BUTTERCUP_GREEN */
                0xB8, 0xE0, 0x88,
                0x80, 0x9C, 0x5F,
                0x49, 0x59, 0x36,
                0x12, 0x16, 0x0D,
        },
        {   /* SV_COLOR_SCHEME_DIGIVICE */
                0x8C, 0x8C, 0x73,
                0x64, 0x64, 0x53,
                0x38, 0x38, 0x2E,
                0x00, 0x00, 0x00,
        },
        {   /* SV_COLOR_SCHEME_GAME_COM */
                0xA7, 0xBF, 0x6B,
                0x6F, 0x8F, 0x4F,
                0x0F, 0x4F, 0x2F,
                0x00, 0x00, 0x00,
        },
        {   /* SV_COLOR_SCHEME_GAMEKING */
                0x8C, 0xCE, 0x94,
                0x6B, 0x9C, 0x63,
                0x50, 0x65, 0x41,
                0x18, 0x42, 0x21,
        },
        {   /* SV_COLOR_SCHEME_GAME_MASTER */
                0x82, 0x9F, 0xA6,
                0x5A, 0x78, 0x7E,
                0x38, 0x4A, 0x50,
                0x2D, 0x2D, 0x2B,
        },
        {   /* SV_COLOR_SCHEME_GOLDEN_WILD */
                0xB9, 0x9F, 0x65,
                0x81, 0x6F, 0x46,
                0x4A, 0x3F, 0x28,
                0x12, 0x0F, 0x0A,
        },
        {   /* SV_COLOR_SCHEME_GREENSCALE */
                0x9C, 0xBE, 0x0C,
                0x6E, 0x87, 0x0A,
                0x2C, 0x62, 0x34,
                0x0C, 0x36, 0x0C,
        },
        {   /* SV_COLOR_SCHEME_HOKAGE_ORANGE */
                0xEA, 0x83, 0x52,
                0xA3, 0x5B, 0x39,
                0x5D, 0x34, 0x20,
                0x17, 0x0D, 0x08,
        },
        {   /* SV_COLOR_SCHEME_LABO_FAWN */
                0xD7, 0xAA, 0x73,
                0x96, 0x76, 0x50,
                0x56, 0x44, 0x2E,
                0x15, 0x11, 0x0B,
        },
        {   /* SV_COLOR_SCHEME_LEGENDARY_SUPER_SAIYAN */
                0xA5, 0xDB, 0x5A,
                0x73, 0x99, 0x3E,
                0x42, 0x57, 0x24,
                0x10, 0x15, 0x09,
        },
        {   /* SV_COLOR_SCHEME_MICROVISION */
                0xA0, 0xA0, 0xA0,
                0x78, 0x78, 0x78,
                0x50, 0x50, 0x50,
                0x30, 0x30, 0x30,
        },
        {   /* SV_COLOR_SCHEME_MILLION_LIVE_GOLD */
                0xCD, 0xB2, 0x61,
                0x8F, 0x7C, 0x43,
                0x52, 0x47, 0x26,
                0x14, 0x11, 0x09,
        },
        {   /* SV_COLOR_SCHEME_ODYSSEY_GOLD */
                0xC2, 0xA0, 0x00,
                0x87, 0x70, 0x00,
                0x4D, 0x40, 0x00,
                0x13, 0x10, 0x00,
        },
        {   /* SV_COLOR_SCHEME_SHINY_SKY_BLUE */
                0x8C, 0xB6, 0xDF,
                0x62, 0x7F, 0x9C,
                0x38, 0x48, 0x59,
                0x0E, 0x12, 0x16,
        },
        {   /* SV_COLOR_SCHEME_SLIME_BLUE */
                0x2F, 0x8C, 0xCC,
                0x20, 0x62, 0x8E,
                0x12, 0x38, 0x51,
                0x04, 0x0E, 0x14,
        },
        {   /* SV_COLOR_SCHEME_TI_83 */
                0x9C, 0xA6, 0x84,
                0x72, 0x7C, 0x5A,
                0x46, 0x4A, 0x35,
                0x18, 0x18, 0x10,
        },
        {   /* SV_COLOR_SCHEME_TRAVEL_WOOD */
                0xF8, 0xD8, 0xB0,
                0xA0, 0x80, 0x58,
                0x70, 0x50, 0x30,
                0x48, 0x28, 0x10,
        },
        {   /* SV_COLOR_SCHEME_VIRTUAL_BOY */
                0xE3, 0x00, 0x00,
                0x95, 0x00, 0x00,
                0x56, 0x00, 0x00,
                0x00, 0x00, 0x00,
        },
        {   /* SV_TVLINK */
                0x00, 0x00, 0x00,
                0x00, 0x48, 0x55,
                0x00, 0x91, 0xaa,
                0xff, 0xff, 0xff,
        },
};

const int base_bezel = 128;

static inline uint32_t fast1of32(uint32_t v, int i) {
///    return (uint32_t)((v / 32.0) * (i + 1)) & 0xFF;
    v -= (31 - i);
    if (v > 0xFF) v = 0;
    return v;
}

static inline void update_palette() {
    if (settings.palette == PALETTE_CUSTOM) {
        rgb0 = settings.rgb0;
        rgb1 = settings.rgb1;
        rgb2 = settings.rgb2;
        rgb3 = settings.rgb3;
    } else if (settings.palette == PALETTE_CUSTOM_PRESET) {
        rgb0 = preset_rgb0[settings.preset_rgb0];
        rgb1 = preset_rgb1_at(settings.preset_rgb1);
        rgb2 = preset_rgb2_at(settings.preset_rgb2);
        rgb3 = preset_rgb3[settings.preset_rgb3];
    } else if (settings.palette != PALETTE_CUSTOM_RANDOM) {
        const uint8_t* palette = palettes[settings.palette];
        rgb0 = RGB888(palette[0], palette[1], palette[2]);
        rgb1 = RGB888(palette[3], palette[4], palette[5]);
        rgb2 = RGB888(palette[6], palette[7], palette[8]);
        rgb3 = RGB888(palette[9], palette[10], palette[11]);
    }
    uint32_t r, g, b;
    r = rgb0 >> 16;
    g = (rgb0 >> 8) & 0xFF;
    b = rgb0 & 0xFF;
    for (int i = 0; i < 32; ++i) {
        graphics_set_palette(i, RGB888(fast1of32(r, i), fast1of32(g, i), fast1of32(b, i)));
    }
    r = rgb1 >> 16;
    g = (rgb1 >> 8) & 0xFF;
    b = rgb1 & 0xFF;
    for (int i = 0; i < 32; ++i) {
        graphics_set_palette(i + 32, RGB888(fast1of32(r, i), fast1of32(g, i), fast1of32(b, i)));
    }
    r = rgb2 >> 16;
    g = (rgb2 >> 8) & 0xFF;
    b = rgb2 & 0xFF;
    for (int i = 0; i < 32; ++i) {
        graphics_set_palette(i + 64, RGB888(fast1of32(r, i), fast1of32(g, i), fast1of32(b, i)));
    }
    r = rgb3 >> 16;
    g = (rgb3 >> 8) & 0xFF;
    b = rgb3 & 0xFF;
    for (int i = 0; i < 32; ++i) {
        graphics_set_palette(i + 96, RGB888(fast1of32(r, i), fast1of32(g, i), fast1of32(b, i)));
    }

    graphics_set_palette((base_bezel + 0), RGB888(0xff, 0xff, 0xff));
    graphics_set_palette((base_bezel + 1), RGB888(0x00, 0x00, 0x00));
    graphics_set_palette((base_bezel + 2), RGB888(0xff, 0x00, 0x00));
    graphics_set_palette((base_bezel + 3), RGB888(0xff, 0xff, 0x00));
    graphics_set_palette((base_bezel + 4), RGB888(0x00, 0xff, 0x00));
    graphics_set_palette((base_bezel + 5), RGB888(0x00, 0xff, 0xff));
    graphics_set_palette((base_bezel + 6), RGB888(0x00, 0x00, 0xff));
    graphics_set_palette((base_bezel + 7), RGB888(0xff, 0x00, 0xff));
}

uint_fast32_t frames = 0;
uint64_t start_time;

i2s_config_t i2s_config;
#define AUDIO_FREQ SV_SAMPLE_RATE

typedef struct __attribute__((__packed__)) {
    bool is_directory;
    bool is_executable;
    size_t size;
    char filename[79];
} file_item_t;

constexpr int max_files = 600;
file_item_t * fileItems = (file_item_t *)(&SCREEN[0][0]);

static bool demo_requested = false;
static bool demo_active = false;
static bool demo_advance_pending = false;
static uint64_t demo_game_started_at = 0;
static char demo_current_name[79] = { 0 };
static const uint16_t demo_seconds[] = { 15, 30, 45, 60, 120, 180, 300, 600 };
static bool demo_title_drawn = false;
static const uint64_t demo_title_time_us = 10000000ull;

static void demo_draw_title_overlay(void) {
    static unsigned last_seconds = 0xffffffffu;
    static bool last_show_title = false;

    if (!demo_active || !demo_game_started_at) {
        if (demo_title_drawn)
#if VGA || HDMI || SOFTTV
            graphics_set_overlay(nullptr, false);
#endif
        demo_title_drawn = false;
        last_seconds = 0xffffffffu;
        last_show_title = false;
        return;
    }

    const uint8_t duration_index = settings.demo_duration < count_of(demo_seconds)
                                 ? settings.demo_duration : 0;
    const uint64_t duration_us = (uint64_t)demo_seconds[duration_index] * 1000000ull;
    const uint64_t elapsed_us = time_us_64() - demo_game_started_at;
    const uint64_t remaining_us = elapsed_us < duration_us ? duration_us - elapsed_us : 0;
    const unsigned seconds = (unsigned)((remaining_us + 999999ull) / 1000000ull);
    const bool show_title = settings.demo_name && demo_current_name[0] &&
                            elapsed_us < demo_title_time_us;

    if (demo_title_drawn && seconds == last_seconds && show_title == last_show_title)
        return;

    char overlay[53];
    if (show_title) {
        char title[45];
        const char *dot = strrchr(demo_current_name, '.');
        size_t len = dot ? (size_t)(dot - demo_current_name) : strlen(demo_current_name);
        if (len > sizeof(title) - 1) len = sizeof(title) - 1;
        for (size_t i = 0; i < len; ++i)
            title[i] = demo_current_name[i] == '_' ? ' ' : demo_current_name[i];
        title[len] = '\0';
        snprintf(overlay, sizeof(overlay), "%s  %us", title, seconds);
    } else {
        snprintf(overlay, sizeof(overlay), "%us", seconds);
    }
#if VGA || HDMI || SOFTTV
    graphics_set_overlay(overlay, true);
#endif
    demo_title_drawn = true;
    last_seconds = seconds;
    last_show_title = show_title;
}


int compareFileItems(const void* a, const void* b) {
    const auto* itemA = (file_item_t *)a;
    const auto* itemB = (file_item_t *)b;
    // Directories come first
    if (itemA->is_directory && !itemB->is_directory)
        return -1;
    if (!itemA->is_directory && itemB->is_directory)
        return 1;
    // Sort files alphabetically
    return strcmp(itemA->filename, itemB->filename);
}

bool isExecutable(const char pathname[255],const char *extensions) {
    char *pathCopy = strdup(pathname);
    const char* token = strrchr(pathCopy, '.');

    if (token == nullptr) {
        return false;
    }

    token++;

    while (token != NULL) {
        if (strstr(extensions, token) != NULL) {
            free(pathCopy);
            return true;
        }
        token = strtok(NULL, ",");
    }
    free(pathCopy);
    return false;
}

static bool game_palette_linked = false;
static uint32_t game_load_generation = 0;

static void game_palette_ini_path(char *path, size_t size) {
    char base[128];
    strncpy(base, filename, sizeof(base) - 1);
    base[sizeof(base) - 1] = '\0';
    char *dot = strrchr(base, '.');
    if (dot) *dot = '\0';
    snprintf(path, size, "/.config/watara/%s.ini", base);
}

static bool game_palette_exists() {
    if (!rom_size || !filename[0]) return false;
    char path[256]; game_palette_ini_path(path, sizeof(path));
    FILINFO info; return f_stat(path, &info) == FR_OK;
}

static bool game_palette_read() {
    if (!rom_size || !filename[0]) return false;
    char path[256];
    game_palette_ini_path(path, sizeof(path));
    FIL f;
    if (FR_OK != f_open(&f, path, FA_READ)) return false;
    char buf[160] = {0}; UINT n = 0;
    FRESULT fr = f_read(&f, buf, sizeof(buf) - 1, &n);
    f_close(&f);
    if (fr != FR_OK) return false;
    unsigned a,b,c,d;
    if (4 != sscanf(buf, "[palette]\nrgb0=%x\nrgb1=%x\nrgb2=%x\nrgb3=%x", &a,&b,&c,&d)) return false;
    if (a > 0xFFFFFF || b > 0xFFFFFF || c > 0xFFFFFF || d > 0xFFFFFF) return false;
    rgb0=a; rgb1=b; rgb2=c; rgb3=d;
    settings.rgb0=rgb0; settings.rgb1=rgb1; settings.rgb2=rgb2; settings.rgb3=rgb3;
    settings.palette=PALETTE_CUSTOM;
    return true;
}

static bool game_palette_write() {
    if (!rom_size || !filename[0]) return false;
    f_mkdir("/.config"); f_mkdir("/.config/watara");
    char path[256]; game_palette_ini_path(path, sizeof(path));
    char buf[160];
    int len=snprintf(buf,sizeof(buf),"[palette]\nrgb0=%06lX\nrgb1=%06lX\nrgb2=%06lX\nrgb3=%06lX\n",
        (unsigned long)rgb0,(unsigned long)rgb1,(unsigned long)rgb2,(unsigned long)rgb3);
    FIL f; if (FR_OK != f_open(&f,path,FA_CREATE_ALWAYS|FA_WRITE)) return false;
    UINT n=0; FRESULT fr=f_write(&f,buf,len,&n); FRESULT cr=f_close(&f);
    return fr==FR_OK && n==(UINT)len && cr==FR_OK;
}

static bool game_palette_unlink() {
    if (!rom_size || !filename[0]) return false;
    char path[256]; game_palette_ini_path(path,sizeof(path));
    FRESULT fr=f_unlink(path); return fr==FR_OK || fr==FR_NO_FILE;
}

#if PICO_RP2350
/* flash_range_erase/program end with the boot-time XIP setup (QSPI clock =
 * clk_sys / PICO_FLASH_SPI_CLKDIV = clk_sys / 2) and flush the XIP cache, so
 * the first fetch back in flash code would run the flash at 189 MHz at the
 * default 378 MHz: too fast for the z0p2 flash, the board hangs while loading
 * a ROM without PSRAM. Run the write and the restore of the QMI timing set by
 * clocks_set() from RAM. */
static void __no_inline_not_in_flash_func(flash_write_sector_keep_qmi)(uint32_t offs, const uint8_t *data) {
    const uint32_t timing = qmi_hw->m[0].timing;
    const uint32_t rfmt   = qmi_hw->m[0].rfmt;
    const uint32_t rcmd   = qmi_hw->m[0].rcmd;
    flash_range_erase(offs, FLASH_SECTOR_SIZE);
    qmi_hw->m[0].timing = timing;
    qmi_hw->m[0].rfmt   = rfmt;
    qmi_hw->m[0].rcmd   = rcmd;
    __asm volatile ("dsb; isb" ::: "memory");
    flash_range_program(offs, data, FLASH_SECTOR_SIZE);
    qmi_hw->m[0].timing = timing;
    qmi_hw->m[0].rfmt   = rfmt;
    qmi_hw->m[0].rcmd   = rcmd;
    __asm volatile ("dsb; isb" ::: "memory");
}
#else
static void __no_inline_not_in_flash_func(flash_write_sector_keep_qmi)(uint32_t offs, const uint8_t *data) {
    flash_range_erase(offs, FLASH_SECTOR_SIZE);
    clocks_flash_restore();
    flash_range_program(offs, data, FLASH_SECTOR_SIZE);
    clocks_flash_restore();
}
#endif

bool filebrowser_loadfile(const char pathname[256]) {
    UINT bytes_read = 0;
    FIL file;

    constexpr int window_y = (TEXTMODE_ROWS - 5) / 2;
    constexpr int window_x = (TEXTMODE_COLS - 43) / 2;
    const auto show_load_error = [&](const char *message) {
        draw_text(message, window_x + 1, window_y + 2, 13, 1);
        sleep_ms(demo_active ? 1500 : 5000);
    };

    draw_window("Loading ROM", window_x, window_y, 43, 5);

    FILINFO fileinfo;
    if (FR_OK != f_stat(pathname, &fileinfo) || fileinfo.fsize == 0) {
        show_load_error("ERROR: ROM not found or empty!");
        return false;
    }
    const uint32_t load_size = fileinfo.fsize;
    if (16384 - 64 << 10 < fileinfo.fsize) {
        show_load_error("ERROR: ROM too large! Canceled!!");
        return false;
    }


    draw_text("Loading...", window_x + 1, window_y + 2, 10, 1);
    sleep_ms(500);


    uint32_t total_read = 0;
    bool load_ok = false;

    if (watara_psram_available() && watara_psram_size() != 0) {
        if (fileinfo.fsize > watara_psram_size()) {
            show_load_error("ERROR: ROM too large for PSRAM!");
            return false;
        }

        if (FR_OK == f_open(&file, pathname, FA_READ)) {
            rom_image_damaged = true;
            uint8_t *dst = (uint8_t *)WATARA_PSRAM_BASE;
            FRESULT read_result;
            do {
                read_result = f_read(&file, dst, 4096, &bytes_read);
                dst += bytes_read;
                total_read += bytes_read;
            }
            while (read_result == FR_OK && bytes_read != 0);
            load_ok = read_result == FR_OK && total_read == load_size;
            f_close(&file);
        }
    } else {
        if (FR_OK == f_open(&file, pathname, FA_READ)) {
            multicore_lockout_start_blocking();
            auto flash_target_offset = FLASH_TARGET_OFFSET;
            static uint8_t buffer[FLASH_SECTOR_SIZE] __aligned(4);
            FRESULT read_result;
            bool flash_verify_failed = false;

            do {
                memset(buffer, 0xff, sizeof(buffer));
                read_result = f_read(&file, buffer, sizeof(buffer), &bytes_read);
                total_read += bytes_read;

                if (read_result == FR_OK && bytes_read) {
                    const uint8_t *flash_data =
                        (const uint8_t *)(XIP_BASE + flash_target_offset);
                    if (memcmp(flash_data, buffer, sizeof(buffer)) != 0) {
                        rom_image_damaged = true;
                        const uint32_t ints = save_and_disable_interrupts();
                        flash_write_sector_keep_qmi(flash_target_offset, buffer);
                        restore_interrupts(ints);

                        if (memcmp(flash_data, buffer, sizeof(buffer)) != 0) {
                            flash_verify_failed = true;
                            break;
                        }
                    }

                    gpio_put(PICO_DEFAULT_LED_PIN, flash_target_offset >> 13 & 1);
                    flash_target_offset += FLASH_SECTOR_SIZE;
                }
            }
            while (read_result == FR_OK && bytes_read != 0);

            gpio_put(PICO_DEFAULT_LED_PIN, true);
            multicore_lockout_end_blocking();
            load_ok = !flash_verify_failed && read_result == FR_OK && total_read == load_size;
            f_close(&file);

            if (flash_verify_failed) {
                show_load_error("ERROR: Flash verify failed!");
                return false;
            }
        }
    }

    if (!load_ok) {
        show_load_error("ERROR: ROM load failed!");
        return false;
    }

    rom_image_damaged = false;
    rom_size = load_size;
    strcpy(filename, fileinfo.fname);
    ++game_load_generation;
    game_palette_linked = game_palette_exists();
    if (settings.palette == PALETTE_CUSTOM_RANDOM) {
        randomize_custom_palette();
    } else if (game_palette_linked) {
        game_palette_linked = game_palette_read();
    }

    return true;
}

static bool demo_load_next_rom(const char *after_name) {
    if (FR_OK != f_mount(&fs, "SD", 1))
        return false;

    char after[79] = { 0 };
    if (after_name && after_name[0]) {
        strncpy(after, after_name, sizeof(after) - 1);
        after[sizeof(after) - 1] = '\0';
    }

    while (true) {
        DIR dir;
        FILINFO info;
        if (FR_OK != f_opendir(&dir, HOME_DIR))
            return false;

        char best[79] = { 0 };
        while (f_readdir(&dir, &info) == FR_OK && info.fname[0] != '\0') {
            if (info.fattrib & AM_DIR)
                continue;
            if (!isExecutable(info.fname, "sv,bin"))
                continue;
            if (after[0] && strcmp(info.fname, after) <= 0)
                continue;
            if (!best[0] || strcmp(info.fname, best) < 0) {
                strncpy(best, info.fname, sizeof(best) - 1);
                best[sizeof(best) - 1] = '\0';
            }
        }
        f_closedir(&dir);

        if (!best[0])
            return false;

        char pathname[256];
        snprintf(pathname, sizeof(pathname), "%s\\%s", HOME_DIR, best);
        if (!filebrowser_loadfile(pathname)) {
            strncpy(after, best, sizeof(after) - 1);
            after[sizeof(after) - 1] = '\0';
            continue;
        }

        strncpy(demo_current_name, best, sizeof(demo_current_name) - 1);
        demo_current_name[sizeof(demo_current_name) - 1] = '\0';
        demo_title_drawn = false;
#if VGA || HDMI || SOFTTV
        graphics_set_overlay(nullptr, false);
#endif
        demo_game_started_at = time_us_64();
        return true;
    }
}

bool filebrowser(const char pathname[256], const char executables[11]) {
    browser_f10_menu = false;
    bool debounce = true;
    bool demo_debounce = false;
    char basepath[256];
    char tmp[TEXTMODE_COLS + 1];
    strcpy(basepath, pathname);
    constexpr int per_page = TEXTMODE_ROWS - 3;

    update_palette();

    DIR dir;
    FILINFO fileInfo;

    if (FR_OK != f_mount(&fs, "SD", 1)) {
        draw_text("SD Card not inserted or SD Card error!", 0, 0, 12, 0);
        while (true);
    }

    replay_browser_command = 0;
    replay_browser_active = true;
    replay_launch = REPLAY_LAUNCH_NORMAL;
    while (true) {
        memset(fileItems, 0, sizeof(file_item_t) * max_files);
        int total_files = 0;

        snprintf(tmp, TEXTMODE_COLS, "SD:\\%s", basepath);
        draw_window(tmp, 0, 0, TEXTMODE_COLS, TEXTMODE_ROWS - 1);
        memset(tmp, ' ', TEXTMODE_COLS);
        tmp[TEXTMODE_COLS] = '\0';
        draw_text(tmp, 0, 29, 0, 0);
        snprintf(tmp, sizeof tmp, "Enter Run Esc Back B Demo F10 Menu %s",
                 watara_psram_available() ? "PSRAM" : "FLASH");
        draw_text(tmp, 0, 29, 7, 0);

        if (FR_OK != f_opendir(&dir, basepath)) {
            draw_text("Failed to open directory", 1, 1, 4, 0);
            while (true);
        }

        if (strlen(basepath) > 0) {
            strcpy(fileItems[total_files].filename, "..\0");
            fileItems[total_files].is_directory = true;
            fileItems[total_files].size = 0;
            total_files++;
        }

        while (f_readdir(&dir, &fileInfo) == FR_OK &&
               fileInfo.fname[0] != '\0' &&
               total_files < max_files
        ) {
            // Set the file item properties
            fileItems[total_files].is_directory = fileInfo.fattrib & AM_DIR;
            fileItems[total_files].size = fileInfo.fsize;
            fileItems[total_files].is_executable = isExecutable(fileInfo.fname, executables);
            strncpy(fileItems[total_files].filename, fileInfo.fname, 78);
            total_files++;
        }
        f_closedir(&dir);

        qsort(fileItems, total_files, sizeof(file_item_t), compareFileItems);

        if (total_files > max_files) {
            draw_text(" Too many files!! ", TEXTMODE_COLS - 17, 0, 12, 3);
        }

        int offset = 0;
        int current_item = 0;

        while (true) {
            sleep_ms(100);

            const uint8_t replay_command = replay_browser_command;
            replay_browser_command = 0;
            if (replay_command && total_files > 0) {
                const auto item = fileItems[offset + current_item];
                if (!item.is_directory && item.is_executable) {
                    // The browser title/paths are displayed using TEXTMODE_COLS,
                    // but a full ROM path needs the complete 256-byte buffer.
                    char rom_path[256];
                    snprintf(rom_path, sizeof(rom_path), "%s\\%s", basepath, item.filename);
                    if (filebrowser_loadfile(rom_path)) {
                        replay_launch = replay_command == 'R' ? REPLAY_LAUNCH_RECORD : REPLAY_LAUNCH_PLAY;
                        replay_browser_active = false;
                        return true;
                    }
                }
            }

            if (filebrowser_toggle_requested) {
                filebrowser_toggle_requested = false;
                browser_f10_menu = true;
                replay_browser_active = false;
                return false;
            }

            if (!debounce) {
                debounce = !gamepad1.bits.start;
            }

            if (!gamepad1.bits.b)
                demo_debounce = true;
            if (demo_debounce && gamepad1.bits.b) {
                demo_requested = true;
                replay_browser_active = false;
                return false;
            }

            // ESCAPE
            if (gamepad1.bits.select) {
                replay_browser_active = false;
                return false;
            }

            if (gamepad1.bits.down) {
                if (offset + (current_item + 1) < total_files) {
                    if (current_item + 1 < per_page) {
                        current_item++;
                    }
                    else {
                        offset++;
                    }
                }
            }

            if (gamepad1.bits.up) {
                if (current_item > 0) {
                    current_item--;
                }
                else if (offset > 0) {
                    offset--;
                }
            }

            if (gamepad1.bits.right) {
                offset += per_page;
                if (offset + (current_item + 1) > total_files) {
                    offset = total_files - (current_item + 1);
                }
            }

            if (gamepad1.bits.left) {
                if (offset > per_page) {
                    offset -= per_page;
                }
                else {
                    offset = 0;
                    current_item = 0;
                }
            }

            constexpr int half_page = per_page / 2;
            if (pageDownPressed) {
                pageDownPressed = false;
                int selected = offset + current_item;
                selected += half_page;
                if (selected >= total_files) selected = total_files - 1;

                if (selected < offset + per_page) {
                    current_item = selected - offset;
                }
                else {
                    current_item = per_page - 1;
                    offset = selected - current_item;
                }
            }
            if (pageUpPressed) {
                pageUpPressed = false;
                int selected = offset + current_item;
                selected -= half_page;
                if (selected < 0) selected = 0;

                if (selected >= offset) {
                    current_item = selected - offset;
                }
                else {
                    current_item = 0;
                    offset = selected;
                }
            }

            if (debounce && gamepad1.bits.start) {
                auto file_at_cursor = fileItems[offset + current_item];

                if (file_at_cursor.is_directory) {
                    if (strcmp(file_at_cursor.filename, "..") == 0) {
                        const char* lastBackslash = strrchr(basepath, '\\');
                        if (lastBackslash != nullptr) {
                            const size_t length = lastBackslash - basepath;
                            basepath[length] = '\0';
                        }
                    }
                    else {
                        sprintf(basepath, "%s\\%s", basepath, file_at_cursor.filename);
                    }
                    debounce = false;
                    break;
                }

                if (file_at_cursor.is_executable) {
                    char fullpath[256];
                    if (snprintf(fullpath, sizeof fullpath, "%s\\%s", basepath, file_at_cursor.filename) >= (int)sizeof fullpath) {
                        debounce = false;
                        continue;
                    }
                    if (filebrowser_loadfile(fullpath)) {
                        replay_launch = REPLAY_LAUNCH_NORMAL;
                        replay_browser_active = false;
                        return true;
                    }
                    debounce = false;
                }
            }

            for (int i = 0; i < per_page; i++) {
                uint8_t color = 11;
                uint8_t bg_color = 1;

                if (offset + i < max_files) {
                    const auto item = fileItems[offset + i];


                    if (i == current_item) {
                        color = 0;
                        bg_color = 3;
                        memset(tmp, 0xCD, TEXTMODE_COLS - 2);
                        tmp[TEXTMODE_COLS - 2] = '\0';
                        draw_text(tmp, 1, per_page + 1, 11, 1);
                        snprintf(tmp, TEXTMODE_COLS - 2, " Size: %iKb, File %lu of %i ", item.size / 1024,
                                 offset + i + 1,
                                 total_files);
                        draw_text(tmp, 2, per_page + 1, 14, 3);
                    }

                    const auto len = strlen(item.filename);
                    color = item.is_directory ? 15 : color;
                    color = item.is_executable ? 10 : color;
                    //color = strstr((char *)rom_filename, item.filename) != nullptr ? 13 : color;

                    memset(tmp, ' ', TEXTMODE_COLS - 2);
                    tmp[TEXTMODE_COLS - 2] = '\0';
                    memcpy(&tmp, item.filename, len < TEXTMODE_COLS - 2 ? len : TEXTMODE_COLS - 2);
                }
                else {
                    memset(tmp, ' ', TEXTMODE_COLS - 2);
                }
                draw_text(tmp, 1, i + 1, color, bg_color);
            }
        }
    }
}

enum menu_type_e {
    NONE,
    INT,
    HEX,
    TEXT,
    ARRAY,

    SAVE,
    LOAD,
    START_DEMO,
    ROM_SELECT,
    GAME_PALETTE_LINK,
    CLOCKS,
    RETURN,
};

typedef bool (*menu_callback_t)();

typedef struct __attribute__((__packed__)) {
    const char* text;
    menu_type_e type;
    const void* value;
    menu_callback_t callback;
    uint32_t max_value;
    char value_list[45][20];
} MenuItem;


/* Replay records the input delivered to the emulated machine at each
 * emulated frame.  No per-frame allocations or wall-clock input sampling. */
static constexpr uint32_t REPLAY_MAGIC = 0x31525657u;       // WVR1
static constexpr uint32_t REPLAY_STATE_MAGIC = 0x31535657u; // WVS1
struct __attribute__((packed)) replay_header_t {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint32_t rom_size;
    uint64_t session_id;
    uint32_t total_frames;
    char rom_name[80];
};
struct __attribute__((packed)) replay_event_t {
    uint32_t frame;
    uint8_t input;
};
struct __attribute__((packed)) replay_state_t {
    uint32_t magic;
    uint64_t session_id;
    uint32_t frame;
    uint32_t file_offset;
    uint8_t input;
    uint8_t reserved[3];
};
enum replay_mode_t : uint8_t { REPLAY_OFF, REPLAY_RECORD, REPLAY_PLAY };
static replay_mode_t replay_mode = REPLAY_OFF;
static FIL replay_file;
static bool replay_file_open = false;
static uint64_t replay_session_id = 0;
static uint32_t replay_frame = 0, replay_total_frames = 0;
static uint8_t replay_input = 0, replay_last_input = 0xff;
static replay_event_t replay_next = {};
static bool replay_next_valid = false;
static uint32_t replay_osd_second = UINT32_MAX;

static void replay_path(char *out, size_t count) {
    snprintf(out, count, "/.config/watara/replay/%s.wvr", filename);
}
static bool replay_checkpoint() {
    if (!replay_file_open || replay_mode != REPLAY_RECORD) return false;
    const FSIZE_t position = f_tell(&replay_file);
    UINT written = 0;
    const bool ok = f_lseek(&replay_file, offsetof(replay_header_t, total_frames)) == FR_OK &&
                    f_write(&replay_file, &replay_frame, sizeof(replay_frame), &written) == FR_OK &&
                    written == sizeof(replay_frame) &&
                    f_lseek(&replay_file, position) == FR_OK &&
                    f_sync(&replay_file) == FR_OK;
    return ok;
}
static void replay_stop() {
    if (replay_file_open) {
        if (replay_mode == REPLAY_RECORD) replay_checkpoint();
        f_close(&replay_file);
    }
    replay_file_open = false;
    replay_mode = REPLAY_OFF;
    replay_next_valid = false;
    replay_osd_second = UINT32_MAX;
    // Demo and REC share the same title overlay, not two overlay layers.
    if (!demo_active && demo_title_drawn) {
#if VGA || HDMI || SOFTTV
        graphics_set_overlay(nullptr, false);
#endif
        demo_title_drawn = false;
    }
}
static void replay_read_next() {
    UINT read = 0;
    replay_next_valid = replay_file_open && replay_mode == REPLAY_PLAY &&
        f_read(&replay_file, &replay_next, sizeof(replay_next), &read) == FR_OK &&
        read == sizeof(replay_next);
}
static bool replay_start(bool record) {
    replay_stop();
    // The browser already mounted SD.  Never remount while a FIL is open.
    if (record) {
        f_mkdir("/.config");
        f_mkdir("/.config/watara");
        f_mkdir("/.config/watara/replay");
    }
    char path[256]; replay_path(path, sizeof(path));
    if (f_open(&replay_file, path, record ? FA_CREATE_ALWAYS | FA_WRITE : FA_READ) != FR_OK)
        return false;
    replay_file_open = true;
    replay_header_t header = {};
    UINT io = 0;
    if (record) {
        header.magic = REPLAY_MAGIC;
        header.version = 1;
        header.header_size = sizeof(header);
        header.rom_size = rom_size;
        header.session_id = time_us_64();
        strncpy(header.rom_name, filename, sizeof(header.rom_name) - 1);
        if (f_write(&replay_file, &header, sizeof(header), &io) != FR_OK || io != sizeof(header)) {
            replay_stop();
            return false;
        }
        replay_mode = REPLAY_RECORD;
        if (f_sync(&replay_file) != FR_OK) { replay_stop(); return false; }
    } else {
        if (f_read(&replay_file, &header, sizeof(header), &io) != FR_OK || io != sizeof(header) ||
            header.magic != REPLAY_MAGIC || header.version != 1 ||
            header.header_size != sizeof(header) || header.rom_size != rom_size ||
            strncmp(header.rom_name, filename, sizeof(header.rom_name)) != 0) {
            replay_stop();
            return false;
        }
        replay_mode = REPLAY_PLAY;
    }
    replay_session_id = header.session_id;
    replay_frame = 0;
    replay_total_frames = header.total_frames;
    replay_input = 0;
    replay_last_input = 0xff;
    replay_osd_second = UINT32_MAX;
    if (!record) replay_read_next();
    return true;
}
static uint8_t replay_begin_frame(uint8_t physical_input) {
    if (replay_mode == REPLAY_RECORD) {
        replay_input = physical_input;
        if (replay_input != replay_last_input) {
            const replay_event_t event = { replay_frame, replay_input };
            UINT written = 0;
            if (f_write(&replay_file, &event, sizeof(event), &written) != FR_OK ||
                written != sizeof(event)) {
                replay_stop();
                return physical_input;
            }
            replay_last_input = replay_input;
        }
    } else if (replay_mode == REPLAY_PLAY) {
        if (replay_frame >= replay_total_frames) {
            replay_stop();
            return physical_input;
        }
        while (replay_next_valid && replay_next.frame == replay_frame) {
            replay_input = replay_next.input;
            replay_read_next();
        }
        if (replay_next_valid && replay_next.frame < replay_frame) {
            replay_stop();
            return physical_input;
        }
    } else return physical_input;
    return replay_input;
}
static void replay_end_frame() {
    if (replay_mode == REPLAY_OFF) return;
    ++replay_frame;
    if (replay_mode == REPLAY_RECORD && replay_frame % 60u == 0u && !replay_checkpoint())
        replay_stop();
}
static replay_state_t replay_make_state() {
    replay_state_t state = {};
    if (replay_mode == REPLAY_RECORD && replay_file_open) {
        // Checkpoint/sync before opening the save-state file.
        if (!replay_checkpoint()) { replay_stop(); return state; }
        const FSIZE_t pos = f_tell(&replay_file);
        if (pos > UINT32_MAX) { replay_stop(); return state; }
        state.magic = REPLAY_STATE_MAGIC;
        state.session_id = replay_session_id;
        state.frame = replay_frame;
        state.file_offset = (uint32_t)pos;
        state.input = replay_input;
    }
    return state;
}
static void replay_restore_state(const replay_state_t &state) {
    if (replay_mode != REPLAY_RECORD || !replay_file_open) return;
    if (state.magic != REPLAY_STATE_MAGIC || state.session_id != replay_session_id ||
        state.file_offset < sizeof(replay_header_t) ||
        state.file_offset > f_size(&replay_file) ||
        f_lseek(&replay_file, state.file_offset) != FR_OK ||
        f_truncate(&replay_file) != FR_OK) {
        replay_stop();
        return;
    }
    replay_frame = state.frame;
    replay_input = state.input;
    replay_last_input = 0xff; // Force a new first event on the replacement branch.
    replay_osd_second = UINT32_MAX;
    if (!replay_checkpoint()) replay_stop();
}
static void replay_draw_record_overlay() {
    const uint32_t seconds = replay_frame / 60u;
    if (seconds == replay_osd_second && demo_title_drawn) return;
    replay_osd_second = seconds;
    char title[53];
    snprintf(title, sizeof(title), "REC %02lu:%02lu:%02lu",
             (unsigned long)(seconds / 3600u),
             (unsigned long)((seconds / 60u) % 60u),
             (unsigned long)(seconds % 60u));
#if VGA || HDMI || SOFTTV
    graphics_set_overlay(title, true);
#endif
    demo_title_drawn = true;
}

bool save() {
    char pathname[255];
    const size_t size = supervision_save_state_buf_size();
    auto *data = (uint8_t *)malloc(size);
    if (!data) return false;

    if (settings.save_slot > 0)
        snprintf(pathname, sizeof(pathname), "%s/%s_%d.save", SAVE_DIR, filename, settings.save_slot);
    else
        snprintf(pathname, sizeof(pathname), "%s/%s.save", SAVE_DIR, filename);

    // Make sure the save directory exists; HOME_DIR contains ROMs only.
    f_mkdir("/.config");
    f_mkdir(SAVE_DIR);

    // Flush the movie BEFORE opening the state file; never remount FatFs.
    const replay_state_t replay_state = replay_make_state();
    FIL fd;
    if (f_open(&fd, pathname, FA_CREATE_ALWAYS | FA_WRITE) != FR_OK) {
        free(data);
        return false;
    }
    supervision_save_state_buf((uint8 *)data, (uint32)size);
    UINT written = 0;
    const bool state_ok = f_write(&fd, data, size, &written) == FR_OK && written == size;
    const bool replay_ok = state_ok &&
        f_write(&fd, &replay_state, sizeof(replay_state), &written) == FR_OK &&
        written == sizeof(replay_state);
    const bool ok = state_ok && replay_ok;
    const FRESULT close_result = f_close(&fd);
    free(data);
    return ok && close_result == FR_OK;
}

bool load() {
    char pathname[255];
    const size_t size = supervision_save_state_buf_size();
    auto *data = (uint8_t *)malloc(size);
    if (!data) return false;

    if (settings.save_slot > 0)
        snprintf(pathname, sizeof(pathname), "%s/%s_%d.save", SAVE_DIR, filename, settings.save_slot);
    else
        snprintf(pathname, sizeof(pathname), "%s/%s.save", SAVE_DIR, filename);

    FIL fd;
    if (f_open(&fd, pathname, FA_READ) != FR_OK) {
        free(data);
        return false;
    }
    UINT read = 0;
    const bool ok = f_read(&fd, data, size, &read) == FR_OK && read == size;
    replay_state_t replay_state = {};
    const bool replay_state_valid = ok &&
        f_read(&fd, &replay_state, sizeof(replay_state), &read) == FR_OK &&
        read == sizeof(replay_state);
    f_close(&fd);
    if (ok) {
        supervision_load_state_buf((uint8 *)data, (uint32)size);
        if (replay_state_valid) replay_restore_state(replay_state);
        else if (replay_mode == REPLAY_RECORD) replay_stop();
    }
    free(data);
    return ok;
}

static const char* config_platform_name() {
#ifdef PICO_RP2350
    if (strcmp(PICO_BOARD, "murmulator2") == 0) return "m2p2";
    if (strcmp(PICO_BOARD, "olimex-pico-pc") == 0) return "pcp2";
    if (strcmp(PICO_BOARD, "waveshare_rp2350_pizero") == 0) return "z0p2";
    return "m1p2";
#else
    if (strcmp(PICO_BOARD, "murmulator2") == 0) return "m2p1";
    if (strcmp(PICO_BOARD, "olimex-pico-pc") == 0) return "pcp1";
    if (strcmp(PICO_BOARD, "waveshare_rp2040_pizero") == 0) return "z0p1";
    return "m1p1";
#endif
}

static const char* config_video_name() {
#if HDMI
    return "hdmi";
#elif VGA
    return "vga";
#elif SOFTTV
    return "softtv";
#elif TV
    return "tv";
#elif TFT
    return "tft";
#else
    return "unknown";
#endif
}

static void config_path(char* pathname, size_t size) {
    snprintf(pathname, size, "/.config/watara/%s/%s/emulator.cfg",
             config_platform_name(), config_video_name());
}

static void config_mkdirs() {
    char path[128];
    f_mkdir("/.config");
    f_mkdir("/.config/watara");
    snprintf(path, sizeof(path), "/.config/watara/%s", config_platform_name());
    f_mkdir(path);
    snprintf(path, sizeof(path), "/.config/watara/%s/%s",
             config_platform_name(), config_video_name());
    f_mkdir(path);
}

static bool config_read(const char* pathname) {
    FIL file;
    if (FR_OK != f_open(&file, pathname, FA_READ)) return false;

    SETTINGS loaded = settings;
    UINT bytes_read = 0;
    const FRESULT fr = f_read(&file, &loaded, sizeof(loaded), &bytes_read);
    f_close(&file);

    if (FR_OK != fr)
        return false;

    if (bytes_read == sizeof(loaded) && loaded.version == 5) {
        settings = loaded;
        return true;
    }

    if (bytes_read == sizeof(loaded) - sizeof(loaded.demo_name) && loaded.version == 4) {
        /* v4 is an exact prefix of v5. Keep the old settings and enable the
         * newly introduced Demo-name OSD by default. */
        loaded.version = 5;
        loaded.demo_name = true;
        settings = loaded;
        return true;
    }

    return false;
}

static bool config_write(const char* pathname) {
    FIL file;
    if (FR_OK != f_open(&file, pathname, FA_CREATE_ALWAYS | FA_WRITE)) return false;

    UINT bytes_written = 0;
    const FRESULT fr = f_write(&file, &settings, sizeof(settings), &bytes_written);
    const FRESULT close_fr = f_close(&file);
    return FR_OK == fr && bytes_written == sizeof(settings) && FR_OK == close_fr;
}

void load_config() {
    char pathname[256];

    if (FR_OK == f_mount(&fs, "", 1)) {
        config_mkdirs();
        config_path(pathname, sizeof(pathname));
        config_read(pathname);
    }

    rgb0 = settings.rgb0;
    rgb1 = settings.rgb1;
    rgb2 = settings.rgb2;
    rgb3 = settings.rgb3;
    if (settings.palette > PALETTE_CUSTOM_RANDOM) settings.palette = SV_COLOR_SCHEME_WATAROO;
    if (settings.preset_rgb0 >= count_of(preset_rgb0)) settings.preset_rgb0 = 0;
    if (settings.preset_rgb1 >= PRESET_RGB1_COUNT) settings.preset_rgb1 = 0;
    if (settings.preset_rgb2 >= PRESET_RGB2_COUNT) settings.preset_rgb2 = 0;
    if (settings.preset_rgb3 >= count_of(preset_rgb3)) settings.preset_rgb3 = 0;
    if (settings.ghosting > 6) settings.ghosting = 4;
    if (settings.tv_system > 1) settings.tv_system = 0;
    if (settings.demo_duration >= count_of(demo_seconds)) settings.demo_duration = 0;
    settings.demo_name = settings.demo_name ? true : false;
#if HDMI || SOFTTV
    if (settings.aspect_ratio > 2) settings.aspect_ratio = 0;
#else
    if (settings.aspect_ratio > 1) settings.aspect_ratio = 0;
#endif
#if VGA
    if (settings.gray_lines > 3) settings.gray_lines = 0;
    if (settings.gray_level > 3) settings.gray_level = 1;
#elif HDMI
    settings.gray_lines = settings.gray_lines ? 1 : 0;
    if (settings.gray_level > 3) settings.gray_level = 1;
#else
    settings.gray_lines = 0;
    settings.gray_level = 1;
#endif
    watara_gray_lines = settings.gray_lines;
    watara_gray_level = settings.gray_level;
#if SOFTTV
    tv_out_mode.tv_system = settings.tv_system ? g_TV_OUT_NTSC : g_TV_OUT_PAL;
#endif

}

void save_config() {
    char pathname[256];

    if (fs.fs_type != 0 || FR_OK == f_mount(&fs, "", 1)) {
        config_mkdirs();
        config_path(pathname, sizeof(pathname));
        config_write(pathname);
    }
}

#include "clock_menu.inc"

const MenuItem menu_items[] = {
        {"Swap AB <> BA: %s",     ARRAY, &settings.swap_ab,  nullptr, 1, {"NO ",       "YES"}},
        {},
        { "Ghosting pix: %i ", INT, &settings.ghosting, nullptr, 5 },
        { "Palette: %s ", ARRAY, &settings.palette, nullptr, PALETTE_CUSTOM_RANDOM, {
                  "DEFAULT          " // 0
                , "WATAROO          " // 1
                , "BGB              " // 2
                , "OCEAN SAND       "
                , "AUTUMN FOREST    "
                , "RED FOX          "
                , "MINT SAND        "
                , "AMBER            "
                , "GREEN            "
                , "BLUE             "
                , "GB_DMG           "
                , "GB_POCKET        "
                , "GB_LIGHT         "
                , "BLOSSOM_PINK     "
                , "BUBBLES_BLUE     "
                , "BUTTERCUP_GREEN  "
                , "DIGIVICE         "
                , "GAME_COM         "
                , "GAMEKING         "
                , "GAME_MASTER      "
                , "GOLDEN_WILD      "
                , "GREENSCALE       "
                , "HOKAGE_ORANGE    "
                , "LABO_FAWN        "
                , "SUPER_SAIYAN     "
                , "MICROVISION      "
                , "MILLION_LIVE_GOLD"
                , "ODYSSEY_GOLD     "
                , "SHINY_SKY_BLUE   "
                , "SLIME_BLUE       "
                , "TI_83            "
                , "TRAVEL_WOOD      "
                , "VIRTUAL_BOY      "
                , "TV-LINK          "
                , "CUSTOM           "
                , "CUSTOM PRESET    "
                , "CUSTOM RANDOM    "
         }},
        { "Save for this game     ", GAME_PALETTE_LINK },
        { "RGB0: %06Xh ", HEX, &rgb0, nullptr, 0xFFFFFF },
        { "RGB1: %06Xh ", HEX, &rgb1, nullptr, 0xFFFFFF },
        { "RGB2: %06Xh ", HEX, &rgb2, nullptr, 0xFFFFFF },
        { "RGB3: %06Xh ", HEX, &rgb3, nullptr, 0xFFFFFF },
#if HDMI || SOFTTV
        { "Display mode: %s", ARRAY, &settings.aspect_ratio, nullptr, 2, {"Native", "Bezel ", "4:3   "}},
#else
        { "Keep aspect ratio: %s", ARRAY, &settings.aspect_ratio, nullptr, 1, {"NO ", "YES"}},
#endif
#if VGA
        { "Gray lines: %s", ARRAY, &settings.gray_lines, nullptr, 3, {"No        ", "Vertical  ", "Horizontal", "Both      "} },
        { "Gray level: %s", ARRAY, &settings.gray_level, nullptr, 3, {"0", "1", "2", "3"} },
#elif HDMI
        { "Gray lines: %s", ARRAY, &settings.gray_lines, nullptr, 1, {"OFF", "ON "} },
        { "Gray level: %s", ARRAY, &settings.gray_level, nullptr, 3, {"0", "1", "2", "3"} },
#endif
        { "Instant ignition simulation: %s",     ARRAY, &settings.instant_ignition,  nullptr, 1, {"NO ",       "YES"}},
        { "Demo game time: %s", ARRAY, &settings.demo_duration, nullptr, 7, { "15 sec", "30 sec", "45 sec", "1 min ", "2 min ", "3 min ", "5 min ", "10 min" } },
        { "Demo name OSD: %s", ARRAY, &settings.demo_name, nullptr, 1, { "OFF", "ON " } },
#if SOFTTV
        { "" },
        { "TV system %s", ARRAY, &settings.tv_system, nullptr, 1, { "PAL ", "NTSC" } },
        { "Colors: %s", ARRAY, &settings.color_mode, nullptr, 1, { "NO ", "YES" } },
#endif
    //{ "Player 1: %s",        ARRAY, &player_1_input, 2, { "Keyboard ", "Gamepad 1", "Gamepad 2" }},
    //{ "Player 2: %s",        ARRAY, &player_2_input, 2, { "Keyboard ", "Gamepad 1", "Gamepad 2" }},
    {},
    { "Save state: %i", INT, &settings.save_slot, &save, 5 },
    { "Load state: %i", INT, &settings.save_slot, &load, 5 },
{},
    { "Clocks", CLOCKS },
    { "Start Demo", START_DEMO },
    { "Reset to ROM select", ROM_SELECT },
    { "Return to game", RETURN }
};
#define MENU_ITEMS_NUMBER (sizeof(menu_items) / sizeof (MenuItem))

static inline void clear_video_frame() {
    if (settings.aspect_ratio == 1) {
        uint8_t *screen = (uint8_t *)SCREEN;
        for (int y = 0; y < SV_H; ++y)
            memset(screen + (y + 20) * 240 + 40, 0, SV_W);
    } else {
        memset(SCREEN, 0, SV_W * SV_H);
    }
}

static void menu_draw_header() {
    memset(TEXT_BUFFER, 0, sizeof(TEXT_BUFFER));
    char footer[TEXTMODE_COLS];
    snprintf(footer, TEXTMODE_COLS, ":: %s ::", PICO_PROGRAM_NAME);
    draw_text(footer, TEXTMODE_COLS / 2 - strlen(footer) / 2, 0, 11, 1);
    snprintf(footer, TEXTMODE_COLS, ":: %s build %s %s ::", PICO_PROGRAM_VERSION_STRING, __DATE__,
             __TIME__);
    draw_text(footer, TEXTMODE_COLS / 2 - strlen(footer) / 2, TEXTMODE_ROWS - 1, 11, 1);
}

void menu(bool running = true) {
    bool exit = false;
    clear_video_frame();
    graphics_set_mode(TEXTMODE_DEFAULT);
    menu_draw_header();
    // Ignore the Start/Select chord that opened the menu.
    while (gamepad1.bits.start || gamepad1.bits.select) sleep_ms(10);
    uint current_item = 0;
    int8_t hex_digit = -1;
    bool blink = false;

    while (!exit) {
        if (filebrowser_toggle_requested) {
            filebrowser_toggle_requested = false;
            break;
        }
        blink = !blink;
        bool hex_edit_mode = false;
        int8_t h_code = keyboard.h_code;
        for (int i = 0; i < MENU_ITEMS_NUMBER; i++) {
            uint8_t y = i + (TEXTMODE_ROWS - MENU_ITEMS_NUMBER >> 1);
            uint8_t x = TEXTMODE_COLS / 2 - 10;
            uint8_t color = 0xFF;
            uint8_t bg_color = 0x00;
            if (current_item == i) {
                color = 0x01;
                bg_color = 0xFF;
            }
            int pal = settings.palette;
            const MenuItem* item = &menu_items[i];
            if (i == current_item) {
                switch (item->type) {
                    case HEX:
                        if (settings.palette == PALETTE_CUSTOM_PRESET) {
                            uint8_t *idx = nullptr; uint8_t max = 0;
                            if (item->value == &rgb0) { idx=&settings.preset_rgb0; max=count_of(preset_rgb0); }
                            else if (item->value == &rgb1) { idx=&settings.preset_rgb1; max=PRESET_RGB1_COUNT; }
                            else if (item->value == &rgb2) { idx=&settings.preset_rgb2; max=PRESET_RGB2_COUNT; }
                            else if (item->value == &rgb3) { idx=&settings.preset_rgb3; max=count_of(preset_rgb3); }
                            if (idx) {
                                if (gamepad1.bits.right) *idx = (*idx + 1) % max;
                                if (gamepad1.bits.left) *idx = (*idx + max - 1) % max;
                                update_palette();
                            }
                        } else if (item->max_value != 0 && settings.palette == PALETTE_CUSTOM) {
                            uint32_t* value = (uint32_t *)item->value;
                            if (h_code >= 0) {
                                if (hex_digit < 0) hex_digit = 0;
                                uint32_t vc = *value;
                                vc &= ~(0xF << (5 - hex_digit) * 4);
                                vc |= ((uint32_t)h_code << (5 - hex_digit) * 4);
                                if (vc < item->max_value) *value = vc;
                                if (++hex_digit == 6) {
                                    h_code = -1;
                                    hex_digit = -1;
                                    keyboard.h_code = -1;
                                    current_item++;
                                }
                                settings.rgb0 = rgb0;
                                settings.rgb1 = rgb1;
                                settings.rgb2 = rgb2;
                                settings.rgb3 = rgb3;
                                update_palette();
                                sleep_ms(125);
                                break;
                            }
                            if (gamepad1.bits.right && hex_digit == 5) {
                                hex_digit = -1;
                            } else if (gamepad1.bits.right && hex_digit < 6) {
                                hex_digit++;
                            }
                            if (h_code != 0xA) { // W/A for 'A' pressed
                                if (gamepad1.bits.left && hex_digit == -1) {
                                    hex_digit = 5;
                                } else if (gamepad1.bits.left && hex_digit >= 0) {
                                    hex_digit--;
                                }
                            }
                            if (gamepad1.bits.up && hex_digit >= 0 && hex_digit <= 5) {
                                uint32_t vc = *value + (1 << (5 - hex_digit) * 4);
                                if (vc < item->max_value) *value = vc;
                            }
                            if (gamepad1.bits.down && hex_digit >= 0 && hex_digit <= 5) {
                                uint32_t vc = *value - (1 << (5 - hex_digit) * 4);
                                if (vc < item->max_value) *value = vc;
                            }
                        }
                        break;
                    case INT:
                    case ARRAY:
                        if (item->max_value != 0) {
                            auto* value = (uint8_t *)item->value;
                            if (gamepad1.bits.right && *value < item->max_value) (*value)++;
                            if (gamepad1.bits.left && *value > 0) (*value)--;
                        }
                        break;
                    case GAME_PALETTE_LINK:
                        if (running && gamepad1.bits.start && rom_size) {
                            if (game_palette_linked) {
                                if (game_palette_unlink()) game_palette_linked = false;
                            } else {
                                if (game_palette_write()) game_palette_linked = true;
                            }
                        }
                        break;
                    case CLOCKS:
                        if (gamepad1.bits.start || gamepad1.bits.a) {
                            clocks_menu();
                            menu_draw_header();
                            while (gamepad1.bits.start || gamepad1.bits.a ||
                                   gamepad1.bits.b || gamepad1.bits.select)
                                sleep_ms(10);
                        }
                        break;
                    case RETURN:
                        if (gamepad1.bits.start)
                            exit = true;
                        break;

                    case START_DEMO:
                        if (gamepad1.bits.start) {
                            demo_requested = true;
                            exit = true;
                        }
                        break;

                    case ROM_SELECT:
                        if (gamepad1.bits.start) {
                            reboot = true;
                            exit = true;
                        }
                        break;
                    default:
                        break;
                }

                if (nullptr != item->callback && gamepad1.bits.start &&
                    (running || item->value != &settings.save_slot)) {
                    exit = item->callback();
                }
            }
            if (pal != settings.palette) {
                if (settings.palette == PALETTE_CUSTOM_RANDOM) randomize_custom_palette();
                update_palette();
            }
            static char result[TEXTMODE_COLS];
            switch (item->type) {
                case HEX:
                    if (settings.palette == PALETTE_CUSTOM_PRESET) {
                        uint8_t idx = 0, total = 1;
                        if (item->value == &rgb0) { idx=settings.preset_rgb0; total=count_of(preset_rgb0); }
                        else if (item->value == &rgb1) { idx=settings.preset_rgb1; total=PRESET_RGB1_COUNT; }
                        else if (item->value == &rgb2) { idx=settings.preset_rgb2; total=PRESET_RGB2_COUNT; }
                        else if (item->value == &rgb3) { idx=settings.preset_rgb3; total=count_of(preset_rgb3); }
                        snprintf(result, TEXTMODE_COLS, "RGB%d: <%06lXh> %u/%u",
                                 item->value == &rgb0 ? 0 : item->value == &rgb1 ? 1 : item->value == &rgb2 ? 2 : 3,
                                 (unsigned long)*(uint32_t*)item->value, idx + 1, total);
                    } else {
                        snprintf(result, TEXTMODE_COLS, item->text, *(uint32_t*)item->value);
                    }
                    if (i == current_item && hex_digit >= 0 && hex_digit < 6) {
                        hex_edit_mode = true;
                        if (blink) {
                            result[hex_digit+6] = ' ';
                        }
                    }
                    break;
                case INT:
                    snprintf(result, TEXTMODE_COLS, item->text, *(uint8_t *)item->value);
                    break;
                case ARRAY:
                    snprintf(result, TEXTMODE_COLS, item->text, item->value_list[*(uint8_t *)item->value]);
                    break;
                case TEXT:
                    snprintf(result, TEXTMODE_COLS, item->text, item->value);
                    break;
                case CLOCKS:
                    // Pad the line to overwrite the previous clock values.
                    snprintf(result, TEXTMODE_COLS, "Clocks: %u MHz, flash %lu MHz  ", (unsigned)clocks_now.cpu,
                             (unsigned long)((clocks_flash_hz() + MHZ / 2) / MHZ));
                    break;
                case GAME_PALETTE_LINK:
                    if (!running || !rom_size) snprintf(result, TEXTMODE_COLS, "Save for this game [N/A]");
                    else snprintf(result, TEXTMODE_COLS, "%s", game_palette_linked ? "Unlink game ini file  " : "Save for this game     ");
                    break;
                case NONE:
                    color = 6;
                default:
                    snprintf(result, TEXTMODE_COLS, "%s", item->text);
            }
            draw_text(result, x, y, color, bg_color);
            if (item->type == ARRAY && item->value == &settings.palette) {
                for (uint8_t p = 0; p < 4; ++p) draw_palette_preview(TEXTMODE_COLS - 8 + p * 2, y, p, 2);
            } else if (item->type == HEX) {
                uint8_t p = item->value == &rgb0 ? 0 : item->value == &rgb1 ? 1 : item->value == &rgb2 ? 2 : 3;
                draw_palette_preview(TEXTMODE_COLS - 3, y, p, 3);
            }
        }

        if (gamepad1.bits.b || (gamepad1.bits.select && !gamepad1.bits.start))
            exit = true;

        if (gamepad1.bits.down && hex_digit < 0) {
            current_item = (current_item + 1) % MENU_ITEMS_NUMBER;
            if (menu_items[current_item].type == NONE)
                current_item++;
        }
        if (gamepad1.bits.up && hex_digit < 0) {
            current_item = (current_item - 1 + MENU_ITEMS_NUMBER) % MENU_ITEMS_NUMBER;
            if (menu_items[current_item].type == NONE)
                current_item--;
        }

        sleep_ms(125);
    }

    clear_video_frame();

#if VGA || HDMI
    watara_gray_lines = settings.gray_lines;
    watara_gray_level = settings.gray_level;
#endif
#if SOFTTV
    tv_out_mode.tv_system = settings.tv_system ? g_TV_OUT_NTSC : g_TV_OUT_PAL;
    tv_out_mode.color_index = settings.color_mode ? 1.0f : 0.0f;
#endif
#if HDMI || SOFTTV
    if (settings.aspect_ratio == 2) {
        graphics_set_buffer((uint8_t *)SCREEN, SV_W, SV_H);
        graphics_set_offset(0, 0);
        graphics_set_mode(GRAPHICSMODE_3X3);
    } else
#endif
    if (settings.aspect_ratio == 1) {
        graphics_set_offset(40, 20);
        graphics_set_buffer((uint8_t *)SCREEN, 240, 200);
#if VGA
        graphics_set_mode(GRAPHICSMODE_ASPECT);
#else
        graphics_set_mode(GRAPHICSMODE_DEFAULT);
#endif
    } else {
        graphics_set_buffer((uint8_t *)SCREEN, SV_W, SV_H);
#if VGA
        graphics_set_offset(0, 0);
#else
        graphics_set_offset(80, 40);
#endif
        graphics_set_mode(GRAPHICSMODE_DEFAULT);
    }
    if (settings.palette == PALETTE_CUSTOM) {
        settings.rgb0 = rgb0;
        settings.rgb1 = rgb1;
        settings.rgb2 = rgb2;
        settings.rgb3 = rgb3;
    }
    save_config();
}

static void handle_palette_hotkeys() {
    if (palette_random_requested) {
        palette_random_requested = false;
        settings.palette = PALETTE_CUSTOM_RANDOM;
        randomize_custom_palette();
        update_palette();
    }
    if (palette_random_save_requested) {
        palette_random_save_requested = false;
        settings.palette = PALETTE_CUSTOM_RANDOM;
        randomize_custom_palette();
        update_palette();
        save_config();
    }
    if (palette_save_requested) {
        palette_save_requested = false;
        if (game_palette_write()) game_palette_linked = true;
    }
    if (palette_default_requested) {
        palette_default_requested = false;
        settings.palette = SV_COLOR_SCHEME_DEFAULT;
        update_palette();
    }
}

/* Renderer loop on Pico's second core */
void __time_critical_func(render_core)() {
    multicore_lockout_victim_init();

    tuh_init(BOARD_TUH_RHPORT);
    ps2kbd.init_gpio();
    nespad_begin(clock_get_hz(clk_sys) / 1000, NES_GPIO_CLK, NES_GPIO_DATA, NES_GPIO_LAT);

    graphics_init();

    const auto buffer = (uint8_t *)SCREEN;
    graphics_set_buffer(buffer, 240, 200);
    graphics_set_textbuffer(TEXT_BUFFER);
    graphics_set_bgcolor(0x000000);
#if VGA
    graphics_set_offset(0, 0);
#else
    graphics_set_offset(40, 20);
#endif
    graphics_set_flashmode(false, false);
    sem_acquire_blocking(&vga_start_semaphore);
    gamepad1_update();
    render_ready = true;

    // 60 FPS loop
    #define frame_tick (16666)
    uint64_t tick = time_us_64();
    uint64_t last_frame_tick = tick;

    while (true) {

        if (tick >= last_frame_tick + frame_tick) {
#ifdef TFT
            refresh_lcd();
#endif
            ps2kbd.tick();
            gamepad1_update();
            // Core 0 latches the effective (physical or replay) input each frame.

            last_frame_tick = tick;
        }

        tick = time_us_64();

        tuh_task();
        // hid_app_task();
        tight_loop_contents();
    }

    __unreachable();
}

int frame, frame_cnt = 0;
int frame_timer_start = 0;

static int audio_buffer[AUDIO_FREQ / 60] = { 0 };
static uint8_t buffer[AUDIO_BUFFER_SIZE] = { 0 };

int __time_critical_func(main)() {
    const bool clocks_reset = clocks_reset_magic == CLOCKS_RESET_MAGIC;
    clocks_reset_magic = 0;
    if (!clocks_set(clocks_default.cpu, clocks_default.flash, clocks_default.voltage))
        clocks_now.cpu = (uint16_t)(clock_get_hz(clk_sys) / MHZ);
#if PICO_RP2350
    if (watara_psram_init() && watara_psram_size() != 0)
        rom = WATARA_PSRAM_BASE;
#endif

    sem_init(&vga_start_semaphore, 0, 1);
    multicore_launch_core1(render_core);
    sem_release(&vga_start_semaphore);
    while (!render_ready) tight_loop_contents();


    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);

    for (int i = 0; i < 6; i++) {
        sleep_ms(33);
        gpio_put(PICO_DEFAULT_LED_PIN, true);
        sleep_ms(33);
        gpio_put(PICO_DEFAULT_LED_PIN, false);
    }

    load_config();

    i2s_config = i2s_get_default_config();
    i2s_config.sample_freq = AUDIO_FREQ;
    i2s_config.dma_trans_count = AUDIO_FREQ / 60;
    i2s_volume(&i2s_config, 0);
    i2s_init(&i2s_config);
    if (clocks_reset || gamepad1.bits.select) {
        clocks_save_config();
        while (gamepad1.bits.select) sleep_ms(10);
    } else {
        clock_settings_t saved;
        if (clocks_load_config(saved) && !(saved == clocks_now))
            clocks_apply(saved);
    }

    supervision_init();
    update_palette();

    bool need_browser = true;
    bool rom_loaded = false;
    bool direct_browser_loaded_game = false;
    while (true) {
        if (need_browser) {
            i2s_pause(&i2s_config);
            graphics_set_mode(TEXTMODE_DEFAULT);
            // The file browser is always a manual/non-demo state.  Keep all
            // demo flags clear while it owns the UI so Demo cannot survive
            // an unrelated exit from the emulator loop.
            demo_active = false;
            demo_requested = false;
            demo_advance_pending = false;
            const bool rom_selected = filebrowser(HOME_DIR, "sv,bin");
            if (browser_f10_menu) {
                browser_f10_menu = false;
                menu(false);
                reboot = false;
                if (!demo_requested) continue;
            }

            if (demo_requested) {
                demo_requested = false;
                demo_active = true;
                demo_current_name[0] = '\0';
                if (!demo_load_next_rom(nullptr)) {
                    demo_active = false;
                    continue;
                }
                rom_loaded = true;
            } else {
                demo_active = false;
                if (rom_selected)
                    rom_loaded = true;
            }
            if (rom_image_damaged) rom_loaded = false;
            if (!rom_loaded) continue;
            need_browser = false;
        }

        if (rom_loaded) {
            if (supervision_load((uint8_t *)rom, rom_size) ) {
                update_palette();
            }
            if (replay_launch == REPLAY_LAUNCH_RECORD) replay_start(true);
            else if (replay_launch == REPLAY_LAUNCH_PLAY) replay_start(false);
            else replay_stop();
            replay_launch = REPLAY_LAUNCH_NORMAL;

#if SOFTTV
        tv_out_mode.tv_system = settings.tv_system ? g_TV_OUT_NTSC : g_TV_OUT_PAL;
        tv_out_mode.color_index = settings.color_mode ? 1.0f : 0.0f;
#endif
#if HDMI || SOFTTV
        if (settings.aspect_ratio == 2) {
            graphics_set_buffer((uint8_t *)SCREEN, SV_W, SV_H);
            graphics_set_offset(0, 0);
            graphics_set_mode(GRAPHICSMODE_3X3);
        } else
#endif
        if (settings.aspect_ratio == 1) {
            graphics_set_offset(40, 20);
            graphics_set_buffer((uint8_t *)SCREEN, 240, 200);
#if VGA
            graphics_set_mode(GRAPHICSMODE_ASPECT);
#else
            graphics_set_mode(GRAPHICSMODE_DEFAULT);
#endif
            uint8_t* screen = (uint8_t*)SCREEN;
            for (int i = 0; i < sizeof(bezel); ++i) {
                screen[i] = bezel[i] + base_bezel;
            }
        } else {
            graphics_set_buffer((uint8_t *)SCREEN, SV_W, SV_H);
#if VGA
            graphics_set_offset(0, 0);
#else
            graphics_set_offset(80, 40);
#endif
            graphics_set_mode(GRAPHICSMODE_DEFAULT);
        }

            start_time = time_us_64();
        }

        while (true) {
            handle_palette_hotkeys();

            if (rom_loaded && filebrowser_toggle_requested) {
                filebrowser_toggle_requested = false;
                const uint32_t previous_load_generation = game_load_generation;
                const bool resume_demo = demo_active;
                const uint64_t browser_entered_at = time_us_64();

                // The browser is a neutral state.  Do not leave the active Demo
                // state live while it is allowed to load a manually selected ROM.
                // If F10 merely closes the browser, restore the saved Demo state
                // below and compensate its timer for the time spent in the browser.
                demo_active = false;
                demo_requested = false;

                replay_stop(); // Browser remounts the SD card.
                i2s_pause(&i2s_config);
                graphics_set_mode(TEXTMODE_DEFAULT);
                filebrowser(HOME_DIR, "sv,bin");

                if (demo_requested) {
                    demo_requested = false;
                    demo_active = true;
                    demo_current_name[0] = '\0';
                    if (demo_load_next_rom(nullptr)) {
                        direct_browser_loaded_game = true;
                        clear_video_frame();
                        break;
                    }
                    demo_active = false;
                }

                if (rom_image_damaged) {
                    rom_loaded = false;
                    demo_active = demo_requested = demo_advance_pending = false;
                    break;
                }

                if (game_load_generation != previous_load_generation) {
                    demo_active = false;
                    demo_requested = false;
#if VGA || HDMI || SOFTTV
                    graphics_set_overlay(nullptr, false);
#endif
                    demo_advance_pending = false;
                    demo_game_started_at = 0;
                    demo_title_drawn = false;
                    direct_browser_loaded_game = true;
                    clear_video_frame();
                    break;
                }

                // F10 in the browser opens settings before resuming.
                if (browser_f10_menu) {
                    browser_f10_menu = false;
                    menu();
                    if (reboot) {
                        watchdog_enable(10, true);
                        while (true) tight_loop_contents();
                    }
                    if (demo_requested) break;
                }
                // Resume the old game and compensate its Demo timer.
                if (resume_demo) {
                    demo_active = true;
                    if (demo_game_started_at)
                        demo_game_started_at += time_us_64() - browser_entered_at;
                }

#if SOFTTV
                tv_out_mode.tv_system = settings.tv_system ? g_TV_OUT_NTSC : g_TV_OUT_PAL;
                tv_out_mode.color_index = settings.color_mode ? 1.0f : 0.0f;
#endif
#if HDMI || SOFTTV
                if (settings.aspect_ratio == 2) {
                    graphics_set_buffer((uint8_t *)SCREEN, SV_W, SV_H);
                    graphics_set_offset(0, 0);
                    graphics_set_mode(GRAPHICSMODE_3X3);
                } else
#endif
                if (settings.aspect_ratio == 1) {
                    graphics_set_offset(40, 20);
                    graphics_set_buffer((uint8_t *)SCREEN, 240, 200);
#if VGA
                    graphics_set_mode(GRAPHICSMODE_ASPECT);
#else
                    graphics_set_mode(GRAPHICSMODE_DEFAULT);
#endif
                    uint8_t* screen = (uint8_t*)SCREEN;
                    for (int i = 0; i < sizeof(bezel); ++i)
                        screen[i] = bezel[i] + base_bezel;
                } else {
                    graphics_set_buffer((uint8_t *)SCREEN, SV_W, SV_H);
#if VGA
                    graphics_set_offset(0, 0);
#else
                    graphics_set_offset(80, 40);
#endif
                    graphics_set_mode(GRAPHICSMODE_DEFAULT);
                }
            }

            static uint8_t last_quick_slot = 0;
            const uint8_t quick_slot = fxPressedV;
            if (!quick_slot) last_quick_slot = 0;
            else if (rom_loaded && quick_slot != last_quick_slot) {
                last_quick_slot = quick_slot;
                if (demo_active) {
                    demo_active = false;
                    demo_requested = false;
                    demo_advance_pending = false;
                    demo_game_started_at = 0;
                    demo_title_drawn = false;
                }
                settings.save_slot = quick_slot;
                if (altPressed) load();
                else if (ctrlPressed) save();
            }
            if (rom_loaded) {
                const uint8_t live_input = gamepad1.state;
                supervision_set_input(replay_begin_frame(live_input));
                if (settings.aspect_ratio == 1) {
                    uint32_t sw_w = 240;
                    supervision_exec_ex((uint8_t *) SCREEN + sw_w * 20 + 40, sw_w, 0, settings.ghosting);
                } else {
                    supervision_exec_ex((uint8_t *) SCREEN, SV_W, 0, settings.ghosting);
                }
                replay_end_frame();
                if (replay_mode == REPLAY_RECORD) replay_draw_record_overlay();
                else demo_draw_title_overlay();
            }
            // for(int x = 0; x <64; x++) graphics_set_palette(x, RGB888(bitmap.pal.color[x][0], bitmap.pal.color[x][1], bitmap.pal.color[x][2]));

            if (gamepad1.bits.start && gamepad1.bits.select) {
                i2s_pause(&i2s_config);
                menu();
                if (reboot) { /// не работало нормально, видимо ресурсы где-то текут, пара ребутов и в даун, сделал, чтобы весь чип перегружало
                    watchdog_enable(10, true);
                    while(true) {
                        tight_loop_contents();
                    }
                }
                if (rom_loaded && settings.aspect_ratio == 1) {
                    uint8_t* screen = (uint8_t*)SCREEN;
                    for (int i = 0; i < sizeof(bezel); ++i) {
                        screen[i] = bezel[i] + base_bezel;
                    }
                }
                if (demo_requested) {
                    clear_video_frame();
                    break;
                }
                if (!rom_loaded) {
                    need_browser = true;
                    break;
                }
            }

            if (rom_loaded && demo_active) {
                const uint8_t duration_index = settings.demo_duration < count_of(demo_seconds)
                                             ? settings.demo_duration : 0;
                const uint64_t duration_us = (uint64_t)demo_seconds[duration_index] * 1000000ull;
                if (time_us_64() - demo_game_started_at >= duration_us) {
                    demo_advance_pending = true;
                    clear_video_frame();
                    break;
                }
            }

            if (rom_loaded) {
                frame++;
                if (limit_fps) {

                    frame_cnt++;
                    if (frame_cnt == 6) {
                        while (time_us_64() - frame_timer_start < 16666 * 6);  // 60 Hz
                        frame_timer_start = time_us_64();
                        frame_cnt = 0;
                    }
                }
                tight_loop_contents();
                sound_stream_update(buffer, AUDIO_BUFFER_SIZE);
                // process audio
                auto * ptr = (unsigned short *)audio_buffer;
                for (unsigned char i : buffer)
                    *ptr++ = i << (8 + 1);

                i2s_dma_write(&i2s_config, (const int16_t *) audio_buffer);
            } else {
                tight_loop_contents();
            }
        }

        i2s_pause(&i2s_config);
        replay_stop();
        if (rom_loaded) {
            supervision_reset();
            update_palette();
            rom_loaded = false;
        }

        if (direct_browser_loaded_game) {
            direct_browser_loaded_game = false;
            rom_loaded = true;
            need_browser = false;
            continue;
        }

        if (demo_requested) {
            demo_requested = false;
            demo_active = true;
            demo_current_name[0] = '\0';
            if (demo_load_next_rom(nullptr)) {
                rom_loaded = true;
                continue;
            }
            demo_active = false;
        } else if (demo_active && demo_advance_pending) {
            demo_advance_pending = false;
            if (demo_load_next_rom(demo_current_name)) {
                rom_loaded = true;
                continue;
            }
            demo_active = false;
        }

        // Reaching the browser is not a normal Demo ROM-to-ROM transition:
        // those paths continue above.  Drop every Demo state bit before the
        // next browser iteration.
        demo_active = false;
        demo_requested = false;
        demo_advance_pending = false;
        need_browser = true;
    }
    __unreachable();
}
