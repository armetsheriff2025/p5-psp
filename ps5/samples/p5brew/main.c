#include <stdint.h>

typedef struct SceCtrlData {
    uint32_t TimeStamp;
    uint32_t Buttons;
    uint8_t Lx;
    uint8_t Ly;
    uint8_t Rsrv[6];
} SceCtrlData;

typedef struct PspModuleInfo {
    uint16_t modattribute;
    uint8_t modversion[2];
    char modname[28];
    uint32_t gp_value;
    uint32_t ent_top;
    uint32_t ent_end;
    uint32_t stub_top;
    uint32_t stub_end;
} PspModuleInfo;

typedef struct PspLibStub {
    const char* name;
    uint16_t version;
    uint16_t flags;
    uint8_t size_words;
    uint8_t num_vars;
    uint16_t num_funcs;
    const uint32_t* nid_table;
    const void* func_table;
} PspLibStub;

#define PSP_CTRL_SELECT   0x000001u
#define PSP_CTRL_START    0x000008u
#define PSP_CTRL_UP       0x000010u
#define PSP_CTRL_RIGHT    0x000020u
#define PSP_CTRL_DOWN     0x000040u
#define PSP_CTRL_LEFT     0x000080u
#define PSP_CTRL_LTRIGGER 0x000100u
#define PSP_CTRL_RTRIGGER 0x000200u
#define PSP_CTRL_TRIANGLE 0x001000u
#define PSP_CTRL_CIRCLE   0x002000u
#define PSP_CTRL_CROSS    0x004000u
#define PSP_CTRL_SQUARE   0x008000u

void sceDisplaySetMode(int mode, int width, int height);
void sceDisplaySetFrameBuf(void* topaddr, int bufferwidth, int pixelformat, int sync);
void sceDisplayWaitVblankStart(void);
void sceCtrlSetSamplingCycle(int cycle);
void sceCtrlSetSamplingMode(int mode);
int sceCtrlReadBufferPositive(SceCtrlData* pad_data, int count);
void sceKernelExitGame(void);
int sceAudioChReserve(int channel, int samplecount, int format);
int sceAudioSetChannelDataLen(int channel, int samplecount);
int sceAudioOutputPannedBlocking(int channel, int leftvol, int rightvol, void* buf);
int sceAudioChRelease(int channel);

static const char g_name_display[] = "sceDisplay";
static const char g_name_ctrl[] = "sceCtrl";
static const char g_name_loadexec[] = "LoadExecForUser";
static const char g_name_audio[] = "sceAudio";

static const uint32_t g_nids_display[3] = {
    0x0E20F177u,  // sceDisplaySetMode
    0x289D82FEu,  // sceDisplaySetFrameBuf
    0x984C27E7u,  // sceDisplayWaitVblankStart
};

static const uint32_t g_nids_ctrl[3] = {
    0x6A2774F3u,  // sceCtrlSetSamplingCycle
    0x1F4011E6u,  // sceCtrlSetSamplingMode
    0x1F803938u,  // sceCtrlReadBufferPositive
};

static const uint32_t g_nids_loadexec[1] = {
    0x05572A5Fu,  // sceKernelExitGame
};

static const uint32_t g_nids_audio[4] = {
    0x5EC81C55u,  // sceAudioChReserve
    0xCB2E439Eu,  // sceAudioSetChannelDataLen
    0x13F592BCu,  // sceAudioOutputPannedBlocking
    0x6FC46853u,  // sceAudioChRelease
};

__attribute__((section(".lib.stub.display"), used))
static const PspLibStub g_stub_display = {
    g_name_display, 0x0011u, 0x4001u, 5u, 0u, 3u, g_nids_display, (const void*)sceDisplaySetMode
};

__attribute__((section(".lib.stub.ctrl"), used))
static const PspLibStub g_stub_ctrl = {
    g_name_ctrl, 0x0011u, 0x4001u, 5u, 0u, 3u, g_nids_ctrl, (const void*)sceCtrlSetSamplingCycle
};

__attribute__((section(".lib.stub.loadexec"), used))
static const PspLibStub g_stub_loadexec = {
    g_name_loadexec, 0x0011u, 0x4001u, 5u, 0u, 1u, g_nids_loadexec, (const void*)sceKernelExitGame
};

__attribute__((section(".lib.stub.audio"), used))
static const PspLibStub g_stub_audio = {
    g_name_audio, 0x0011u, 0x4001u, 5u, 0u, 4u, g_nids_audio, (const void*)sceAudioChReserve
};

extern const PspLibStub __stub_top;
extern const PspLibStub __stub_end;

__attribute__((section(".rodata.sceModuleInfo"), used))
const PspModuleInfo module_info = {
    0x0000u, {1u, 0u}, "P5BrewNeonPong", 0u, 0u, 0u,
    0u, 0u  // Patched by build_p5brew.py to _gp, __stub_top, __stub_end
};

// Stub trampolines patched at runtime by PspHleKernel/ElfLoader:
__asm__(
    ".text\n"
    ".set noreorder\n"
    ".globl sceDisplaySetMode\n"
    ".globl sceDisplaySetFrameBuf\n"
    ".globl sceDisplayWaitVblankStart\n"
    ".globl sceCtrlSetSamplingCycle\n"
    ".globl sceCtrlSetSamplingMode\n"
    ".globl sceCtrlReadBufferPositive\n"
    ".globl sceKernelExitGame\n"
    ".globl sceAudioChReserve\n"
    ".globl sceAudioSetChannelDataLen\n"
    ".globl sceAudioOutputPannedBlocking\n"
    ".globl sceAudioChRelease\n"
    "sceDisplaySetMode:            jr $ra; nop\n"
    "sceDisplaySetFrameBuf:        jr $ra; nop\n"
    "sceDisplayWaitVblankStart:    jr $ra; nop\n"
    "sceCtrlSetSamplingCycle:      jr $ra; nop\n"
    "sceCtrlSetSamplingMode:       jr $ra; nop\n"
    "sceCtrlReadBufferPositive:    jr $ra; nop\n"
    "sceKernelExitGame:            jr $ra; nop\n"
    "sceAudioChReserve:            jr $ra; nop\n"
    "sceAudioSetChannelDataLen:    jr $ra; nop\n"
    "sceAudioOutputPannedBlocking: jr $ra; nop\n"
    "sceAudioChRelease:            jr $ra; nop\n"
);

// Compact 2-voice integer chiptune synth (44.1 kHz stereo S16, zero floats/divisions).
typedef struct SynthVoice {
    uint32_t phase;
    uint32_t step;
    int32_t env;      // 0..256
    int32_t pan_l;    // 0..256
    int32_t pan_r;    // 0..256
    uint32_t remain;  // samples remaining
} SynthVoice;

static int16_t g_pcm[768 * 2];
static SynthVoice g_voices[2];
static int g_next_voice = 0;

// 32-bit phase increments at 44100 Hz: step = freq * 97391
#define STEP_C4  25516442u   // 262 Hz (AI score)
#define STEP_E4  32139030u   // 330 Hz (wall tick)
#define STEP_A4  42852040u   // 440 Hz (AI paddle)
#define STEP_C5  50935493u   // 523 Hz (player paddle / chime 1)
#define STEP_E5  64180669u   // 659 Hz (chime 2 / player score)
#define STEP_G5  76354544u   // 784 Hz (chime 3)
#define STEP_C6 101870986u   // 1046 Hz (theme switch)

static void trigger_sfx(uint32_t step, uint32_t samples, int32_t pan_l, int32_t pan_r) {
    SynthVoice* v = &g_voices[g_next_voice];
    g_next_voice ^= 1;
    v->phase = 0u;
    v->step = step;
    v->env = 256;
    v->pan_l = pan_l;
    v->pan_r = pan_r;
    v->remain = samples;
}

static void render_audio_chunk(int count) {
    SynthVoice* v0 = &g_voices[0];
    SynthVoice* v1 = &g_voices[1];
    for (int i = 0; i < count; ++i) {
        int32_t mix_l = 0;
        int32_t mix_r = 0;

        if (v0->remain > 0u) {
            uint32_t p = v0->phase >> 17;  // 0..32767
            int32_t tri = (p < 16384u) ? ((int32_t)p - 8192) : (24576 - (int32_t)p);
            int32_t sq = (v0->phase & 0x80000000u) ? 2048 : -2048;
            int32_t s = ((tri + sq) * v0->env) >> 8;
            mix_l += (s * v0->pan_l) >> 8;
            mix_r += (s * v0->pan_r) >> 8;
            v0->phase += v0->step;
            --v0->remain;
            if ((v0->remain & 31u) == 0u && v0->env > 1) {
                v0->env = (v0->env * 250) >> 8;
            }
        }
        if (v1->remain > 0u) {
            uint32_t p = v1->phase >> 17;
            int32_t tri = (p < 16384u) ? ((int32_t)p - 8192) : (24576 - (int32_t)p);
            int32_t sq = (v1->phase & 0x80000000u) ? 2048 : -2048;
            int32_t s = ((tri + sq) * v1->env) >> 8;
            mix_l += (s * v1->pan_l) >> 8;
            mix_r += (s * v1->pan_r) >> 8;
            v1->phase += v1->step;
            --v1->remain;
            if ((v1->remain & 31u) == 0u && v1->env > 1) {
                v1->env = (v1->env * 250) >> 8;
            }
        }

        if (mix_l > 30000) mix_l = 30000;
        else if (mix_l < -30000) mix_l = -30000;
        if (mix_r > 30000) mix_r = 30000;
        else if (mix_r < -30000) mix_r = -30000;

        g_pcm[i * 2 + 0] = (int16_t)mix_l;
        g_pcm[i * 2 + 1] = (int16_t)mix_r;
    }
}

static inline uint32_t abgr(uint8_t r, uint8_t g, uint8_t b) {
    return 0xFF000000u | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;
}

static void fill_rect(volatile uint32_t* vram, int x, int y, int w, int h, uint32_t color) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > 480) w = 480 - x;
    if (y + h > 272) h = 272 - y;
    for (int r = 0; r < h; ++r) {
        volatile uint32_t* row = vram + (y + r) * 512 + x;
        for (int c = 0; c < w; ++c) {
            row[c] = color;
        }
    }
}

static const uint8_t kDigitRows[10][5] = {
    {7, 5, 5, 5, 7},  // 0
    {2, 6, 2, 2, 7},  // 1
    {7, 1, 7, 4, 7},  // 2
    {7, 1, 7, 1, 7},  // 3
    {5, 5, 7, 1, 1},  // 4
    {7, 4, 7, 1, 7},  // 5
    {7, 4, 7, 5, 7},  // 6
    {7, 1, 1, 2, 2},  // 7
    {7, 5, 7, 5, 7},  // 8
    {7, 5, 7, 1, 7},  // 9
};

static void draw_digit(volatile uint32_t* vram, int x, int y, int d, int scale, uint32_t color) {
    if (d < 0 || d > 9) return;
    for (int r = 0; r < 5; ++r) {
        uint8_t bits = kDigitRows[d][r];
        for (int c = 0; c < 3; ++c) {
            if (bits & (1u << (2 - c))) {
                fill_rect(vram, x + c * scale, y + r * scale, scale, scale, color);
            }
        }
    }
}

static void draw_number(volatile uint32_t* vram, int x, int y, int num, int scale, uint32_t color) {
    if (num >= 10) {
        draw_digit(vram, x, y, (num / 10) % 10, scale, color);
        x += 4 * scale;
    }
    draw_digit(vram, x, y, num % 10, scale, color);
}

__attribute__((section(".text.startup")))
int _start(int arglen, char* argp) {
    (void)arglen;
    (void)argp;

    sceDisplaySetMode(0, 480, 272);
    sceCtrlSetSamplingCycle(0);
    sceCtrlSetSamplingMode(1);
    int audio_ch = sceAudioChReserve(-1, 768, 0);

    volatile uint32_t* buffers[2] = {
        (volatile uint32_t*)0x04000000u,
        (volatile uint32_t*)0x04088000u,
    };
    int page = 0;
    sceDisplaySetFrameBuf((void*)buffers[0], 512, 3, 1);

    int p1_y = 112;
    int p2_y = 112;
    const int paddle_h = 48;
    const int paddle_w = 10;

    int ball_x = 240;
    int ball_y = 136;
    int vx = 4;
    int vy = 3;
    int p1_score = 0;
    int p2_score = 0;
    int theme = 0;
    uint32_t prev_btn = 0u;
    uint32_t frame_num = 0u;

    for (;;) {
        // 3-note startup arpeggio chime (C5 -> E5 -> G5) so live PS5 audio is immediately audible.
        if (frame_num == 0u) trigger_sfx(STEP_C5, 5000u, 220, 120);
        else if (frame_num == 7u) trigger_sfx(STEP_E5, 5000u, 180, 180);
        else if (frame_num == 14u) trigger_sfx(STEP_G5, 7000u, 120, 240);

        SceCtrlData pad;
        sceCtrlReadBufferPositive(&pad, 1);

        if (pad.Buttons & PSP_CTRL_START) {
            if (audio_ch >= 0) {
                sceAudioChRelease(audio_ch);
            }
            sceKernelExitGame();
        }
        if ((pad.Buttons & PSP_CTRL_SQUARE) && !(prev_btn & PSP_CTRL_SQUARE)) {
            theme = (theme + 1) % 3;
            trigger_sfx(STEP_C6, 3000u, 200, 200);
        }
        prev_btn = pad.Buttons;

        if (pad.Buttons & PSP_CTRL_UP) p1_y -= 5;
        if (pad.Buttons & PSP_CTRL_DOWN) p1_y += 5;
        if (pad.Ly < 100) p1_y -= 5;
        if (pad.Ly > 156) p1_y += 5;
        if (p1_y < 14) p1_y = 14;
        if (p1_y + paddle_h > 258) p1_y = 258 - paddle_h;

        // AI paddle tracks ball
        int ai_center = p2_y + paddle_h / 2;
        if (ai_center < ball_y - 3) p2_y += 3;
        else if (ai_center > ball_y + 3) p2_y -= 3;
        if (p2_y < 14) p2_y = 14;
        if (p2_y + paddle_h > 258) p2_y = 258 - paddle_h;

        int speed_mul = (pad.Buttons & PSP_CTRL_CROSS) ? 2 : 1;
        ball_x += vx * speed_mul;
        ball_y += vy * speed_mul;

        if (ball_y <= 14) {
            ball_y = 14;
            vy = -vy;
            trigger_sfx(STEP_E4, 2000u, 160, 160);
        }
        if (ball_y + 8 >= 258) {
            ball_y = 250;
            vy = -vy;
            trigger_sfx(STEP_E4, 2000u, 160, 160);
        }

        if (vx < 0 && ball_x <= 28 && ball_x >= 16 &&
            ball_y + 8 >= p1_y && ball_y <= p1_y + paddle_h) {
            ball_x = 29;
            vx = -vx;
            trigger_sfx(STEP_C5, 3400u, 250, 90);
        }
        if (vx > 0 && ball_x + 8 >= 452 && ball_x <= 464 &&
            ball_y + 8 >= p2_y && ball_y <= p2_y + paddle_h) {
            ball_x = 443;
            vx = -vx;
            trigger_sfx(STEP_A4, 3400u, 90, 250);
        }

        if (ball_x < 0) {
            ++p2_score;
            ball_x = 236; ball_y = 132; vx = 4; vy = 3;
            trigger_sfx(STEP_C4, 9500u, 200, 200);
        } else if (ball_x > 480) {
            ++p1_score;
            ball_x = 236; ball_y = 132; vx = -4; vy = -3;
            trigger_sfx(STEP_E5, 4500u, 220, 140);
            trigger_sfx(STEP_G5, 7500u, 140, 220);
        }

        volatile uint32_t* fb = buffers[page];
        const uint32_t bg = theme == 0 ? abgr(10, 18, 36) : (theme == 1 ? abgr(28, 10, 34) : abgr(16, 26, 18));
        const uint32_t fg = theme == 0 ? abgr(58, 185, 255) : (theme == 1 ? abgr(255, 85, 200) : abgr(250, 205, 65));
        const uint32_t white = abgr(240, 248, 255);
        const uint32_t green = abgr(66, 224, 140);

        fill_rect(fb, 0, 0, 480, 272, bg);
        fill_rect(fb, 0, 8, 480, 4, fg);
        fill_rect(fb, 0, 260, 480, 4, fg);
        for (int y = 20; y < 252; y += 16) {
            fill_rect(fb, 238, y, 4, 8, fg);
        }

        draw_number(fb, 180, 24, p1_score, 4, green);
        draw_number(fb, 280, 24, p2_score, 4, white);

        fill_rect(fb, 18, p1_y, paddle_w, paddle_h, green);
        fill_rect(fb, 452, p2_y, paddle_w, paddle_h, fg);
        fill_rect(fb, ball_x, ball_y, 8, 8, white);

        if (audio_ch >= 0) {
            // Alternate 768 and 704 samples (both multiples of 64) -> avg 736 samples/60Hz (~44.16 kHz).
            const int n_samples = (frame_num & 1u) ? 704 : 768;
            render_audio_chunk(n_samples);
            sceAudioSetChannelDataLen(audio_ch, n_samples);
            sceAudioOutputPannedBlocking(audio_ch, 0x8000, 0x8000, g_pcm);
        }

        sceDisplayWaitVblankStart();
        sceDisplaySetFrameBuf((void*)fb, 512, 3, 1);
        page ^= 1;
        ++frame_num;
    }
    return 0;
}
