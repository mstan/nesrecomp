/*
 * hw_apu.c - NESRecomp's 2A03 outside the CPU: the APU (frame counter, length
 * counters, DMC, the four tone channels and the mixer), the two DMAs that
 * pause the CPU (sprite DMA from $4014, sample DMA for the DMC) and the
 * controller ports.
 *
 * What the CPU can observe here - $4015, the IRQ line, when DMAs take cycles
 * and what they read, the controller shift registers - is cycle accurate and
 * checked against the oracle. The APU is clocked once per CPU cycle, and
 * alternates between "get" and "put" cycles (the two halves of an APU
 * cycle); the delays of $4015 and $4017 writes and of DMA starts depend on
 * which half the write lands in (AccuracyCoin "APU Register Activation",
 * "DMA" pages; timings as measured with AccuracyCoin/TriCNES).
 *
 * The tone generators (pulse duty and sweep, envelopes, triangle linear
 * counter, noise LFSR) are not visible to the CPU and are synthesized from
 * the nesdev wiki descriptions only when audio output is enabled.
 */
#include "hw_internal.h"

#include "cyc_core.h"
#include "cyc_apu_voice.h"
#include "cyc_trace.h"
#include "cyc_ring.h"
#include "cyc_path_report.h"
#include "hw.h"

#include <float.h>
#include <fenv.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Build-only oracle for the native channel-output service. */
#ifndef NESRECOMP_APU_LEVEL_REFERENCE
#define NESRECOMP_APU_LEVEL_REFERENCE 0
#endif
#ifndef NESRECOMP_APU_DMC_REFERENCE
#define NESRECOMP_APU_DMC_REFERENCE 0
#endif

enum { CH_PULSE1, CH_PULSE2, CH_TRIANGLE, CH_NOISE };

typedef struct {
    uint8_t count;
    uint8_t halt;          /* halt bit as of the previous APU clock */
    uint8_t reload;        /* a length write waiting for this cycle's clock */
    uint8_t reload_value;
    uint8_t enabled;       /* $4015 */
} LengthCounter;

typedef struct {
    uint8_t  start, divider, decay;
} Envelope;

typedef struct {
    uint16_t period, timer;
    uint8_t  step;
    Envelope env;
    uint8_t  sweep_divider, sweep_reload;
} Pulse;

typedef struct {
    /* Frame counter. */
    uint8_t  put;                  /* this CPU cycle is an APU put cycle */
    uint8_t  five_step, irq_inhibit;
    uint8_t  reset_delay;          /* cycles until the $4017 write resets it; bit 7 = idle */
    uint16_t counter;
    uint8_t  quarter, half;
    uint8_t  frame_irq, frame_irq_clear;
    uint8_t  frame_irq_out;        /* the frame interrupt on the IRQ output (apu_sample_irq) */

    LengthCounter len[4];
    uint8_t  reg[16];              /* $4000-$400F as last written */

    /* DMC. */
    uint8_t  dmc_irq_enable, dmc_loop, dmc_irq;
    uint16_t dmc_rate, dmc_timer;
    uint8_t  dmc_level;
    uint16_t dmc_sample_addr, dmc_sample_len, dmc_bytes, dmc_addr;
    uint8_t  dmc_buffer, dmc_bits, dmc_silent;
    uint8_t  dmc_have_buffer, dmc_shifter, dmc_out_silent; /* the output unit (audio) */
    uint8_t  dmc_playing;          /* $4015 bit 4 as the DMC acts on it */
    uint8_t  dmc_enable;           /* $4015 bit 4 as written */
    uint8_t  dmc_enable_delay;     /* cycles until dmc_playing follows dmc_enable */
    uint8_t  dmc_start_delay;      /* cycles until a $4015 write's DMA */
    uint8_t  dmc_dma_cooldown;
    uint8_t  implicit_abort, implicit_abort_armed;

    /* DMAs. */
    uint8_t  dmc_dma, dmc_dma_halt;
    uint8_t  oam_dma, oam_dma_first, oam_dma_halt, oam_dma_aligned;
    uint8_t  oam_dma_page, oam_dma_index, oam_dma_value;

    /* Controller ports. */
    uint8_t  strobe, strobed;
    uint8_t  shift[2], shift_delay[2], buttons[2];

    /* Tone generators (audio only). */
    Pulse    pulse[2];
    uint16_t tri_period, tri_timer;
    uint8_t  tri_step, tri_linear, tri_linear_reload, tri_out;
    uint16_t noise_period, noise_timer, noise_lfsr;
    Envelope noise_env;
} HwApu;

static HwApu apu;
uint64_t apu_native_event_spans, apu_native_event_cycles;
/* The timestamped operation schedules the emulated waveform model; it does
 * not replace synthesis. This host-work counter is never serialized. */
static uint64_t synthesis_samples;
uint64_t cyc_audio_synthesis_samples(void) { return synthesis_samples; }

#if NESRECOMP_APU_OPERATION
unsigned apu_operation_pending, apu_operation_deadline = 1;
bool apu_operation_active;
static bool operation_running;
static bool operation_eligible;
/* Why the operation is not engaged; host-only, never serialized. */
static const char *operation_decline = "not_powered";
#define APU_SYNC() apu_operation_sync()
#else
#define APU_SYNC() ((void)0)
#endif

static const uint8_t length_table[32] = {
    10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14,
    12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30,
};
static const uint16_t dmc_rate_table[16] = {
    428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54,
};
static const uint16_t dmc_rate_table_pal[16] = {
    398, 354, 316, 298, 276, 236, 210, 198, 176, 148, 132, 118, 98, 78, 66, 50,
};
static const uint16_t noise_period_table_pal[16] = {
    4, 8, 14, 30, 60, 88, 118, 148, 188, 236, 354, 472, 708, 944, 1890, 3778,
};
static const uint16_t noise_period_table[16] = {
    4, 8, 16, 32, 64, 96, 128, 160, 202, 254, 380, 508, 762, 1016, 2034, 4068,
};

/* ------------------------------------------------------------------------- */
/* Audio                                                                     */
/* ------------------------------------------------------------------------- */

#define AUDIO_RING 32768u
/* Clean-room band-limited step synthesis. The kernel is an ideal Nyquist
 * low-pass (a sinc) truncated by a four-term Blackman-Harris window. Thirty-two
 * samples on either side of a transition keep the rejection band well below the
 * audible range; 256 tabulated phases plus linear interpolation give sub-sample
 * transition placement without evaluating trigonometric functions at run time. */
#define AUDIO_BAND_HALF 32
#define AUDIO_BAND_PHASES 256
#define AUDIO_BAND_TAPS (2 * AUDIO_BAND_HALF + 1)
#define AUDIO_BAND_RING 256u /* power of two, comfortably longer than 2*HALF */
typedef struct {
    bool     on;
    int      console;              /* CYC_CONSOLE_NES or CYC_CONSOLE_FAMICOM, while on */
    CycAudioSynthesis synthesis;
    double   cycles_per_sample, phase;
    double   acc;
    uint32_t count;
    struct {
        uint64_t cycles, next_sample;
        double previous_level, value;
        double delta[AUDIO_BAND_RING];
    } band;
    double   hp90_prev_in, hp90_prev_out, hp440_prev_in, hp440_prev_out, lp_out;
    double   hp90_a, hp440_a, lp_a;
    double   hp37_prev_in, hp37_prev_out, hp37_a;
    int16_t  ring[AUDIO_RING];
    uint32_t head, tail;
    float    pulse_mix[31], tnd_mix[203];
    /* Derived host work, not machine state. State pointer access invalidates
     * it before any serializer/snapshot may replace the channel state. */
    double   base_level;
    uint8_t  level_dirty, level_dmc;
    /* Host policy bits (CYC_AUDIO_UNOBSERVED_*): nobody hears this output, so
     * the console output stage (sampler, filters, PCM ring: the AOUT
     * continuation, outside simulation digests) does no work. Tone
     * generators, lengths, sweeps, envelopes, IRQs and DMC keep running:
     * they are machine state and are hashed for netplay. */
    unsigned unobserved;
} ApuAudio;
static ApuAudio audio;
static bool voice_busy;
static uint64_t unobserved_output_cycles, unobserved_spans;

static double audio_band_kernel[(AUDIO_BAND_PHASES + 1) * AUDIO_BAND_TAPS];
static bool audio_band_kernel_ready;
static CycAudioSynthesis synthesis_request = CYC_AUDIO_SYNTH_LEGACY;

/* Current-build presentation state. Configuration and derived mixer/filter
 * coefficients stay with the running host; only its continuation is restored. */
typedef struct {
    uint32_t schema, enabled, console, count, head, tail;
    double cycles_per_sample, phase, acc;
    double hp90_prev_in, hp90_prev_out, hp440_prev_in, hp440_prev_out, lp_out;
    double hp37_prev_in, hp37_prev_out;
    int16_t ring[AUDIO_RING];
    uint32_t synthesis;
    uint64_t band_cycles, band_next_sample;
    double band_previous_level, band_value, band_delta[AUDIO_BAND_RING];
} ApuOutputState;

size_t apu_output_save(void *out, size_t capacity)
{
    if (!out || capacity < sizeof(ApuOutputState)) return sizeof(ApuOutputState);
    APU_SYNC();
    ApuOutputState s = {0};
    s.schema = 2;
    s.enabled = audio.on;
    s.console = (uint32_t)audio.console;
    s.cycles_per_sample = audio.cycles_per_sample;
    s.phase = audio.phase; s.acc = audio.acc; s.count = audio.count;
    s.head = audio.head; s.tail = audio.tail;
    s.hp90_prev_in = audio.hp90_prev_in; s.hp90_prev_out = audio.hp90_prev_out;
    s.hp440_prev_in = audio.hp440_prev_in; s.hp440_prev_out = audio.hp440_prev_out;
    s.lp_out = audio.lp_out;
    s.hp37_prev_in = audio.hp37_prev_in; s.hp37_prev_out = audio.hp37_prev_out;
    memcpy(s.ring, audio.ring, sizeof(s.ring));
    s.synthesis = (uint32_t)audio.synthesis;
    s.band_cycles = audio.band.cycles; s.band_next_sample = audio.band.next_sample;
    s.band_previous_level = audio.band.previous_level; s.band_value = audio.band.value;
    memcpy(s.band_delta, audio.band.delta, sizeof(s.band_delta));
    memcpy(out, &s, sizeof(s));
    return sizeof(s);
}

bool apu_output_load(const void *data, size_t size, bool apply)
{
    if (!data || size != sizeof(ApuOutputState)) return false;
    ApuOutputState s;
    memcpy(&s, data, sizeof(s));
    if (s.schema != 2 || s.enabled > 1 || s.synthesis > CYC_AUDIO_SYNTH_BAND_LIMITED ||
        (s.console != CYC_CONSOLE_NES && s.console != CYC_CONSOLE_FAMICOM && (s.enabled || s.console)) ||
        !isfinite(s.cycles_per_sample) ||
        s.cycles_per_sample < 0 || (s.enabled && s.cycles_per_sample < 1) ||
        !isfinite(s.phase) || s.phase < 0 ||
        (s.cycles_per_sample ? s.phase >= s.cycles_per_sample : s.phase != 0) ||
        !isfinite(s.acc) || fabs(s.acc) > (s.count + 1.0) * 1e6 || s.count > ceil(s.cycles_per_sample) ||
        s.head >= AUDIO_RING || s.tail >= AUDIO_RING ||
        !isfinite(s.hp90_prev_in) || !isfinite(s.hp90_prev_out) ||
        !isfinite(s.hp440_prev_in) || !isfinite(s.hp440_prev_out) || !isfinite(s.lp_out) ||
        !isfinite(s.hp37_prev_in) || !isfinite(s.hp37_prev_out) ||
        fabs(s.hp90_prev_in) > 1e6 || fabs(s.hp90_prev_out) > 1e6 ||
        fabs(s.hp440_prev_in) > 1e6 || fabs(s.hp440_prev_out) > 1e6 || fabs(s.lp_out) > 1e6 ||
        fabs(s.hp37_prev_in) > 1e6 || fabs(s.hp37_prev_out) > 1e6 ||
        !isfinite(s.band_previous_level) || !isfinite(s.band_value) ||
        fabs(s.band_previous_level) > 1e6 || fabs(s.band_value) > 1e6) return false;
    for (unsigned i = 0; i < AUDIO_BAND_RING; ++i)
        if (!isfinite(s.band_delta[i]) || fabs(s.band_delta[i]) > 1e6) return false;
    if (audio.on && s.enabled && s.cycles_per_sample != audio.cycles_per_sample) return false;
    if (!apply) return true;
    APU_SYNC();
    /* A headless QA state can be handed to an audible host, and an audible
     * state can be loaded with output disabled. Keep the host configuration;
     * an unclocked/differently configured sampler has no PCM to continue. */
    if (s.enabled != (uint32_t)audio.on || s.cycles_per_sample != audio.cycles_per_sample ||
        s.synthesis != (uint32_t)audio.synthesis) {
        audio.phase = audio.acc = 0; audio.count = 0;
        audio.head = audio.tail = 0;
        audio.hp90_prev_in = audio.hp90_prev_out = 0;
        audio.hp440_prev_in = audio.hp440_prev_out = audio.lp_out = 0;
        audio.hp37_prev_in = audio.hp37_prev_out = 0;
        memset(audio.ring, 0, sizeof(audio.ring));
        memset(&audio.band, 0, sizeof(audio.band));
        audio.level_dirty = 1;
        return true;
    }
    audio.phase = s.phase; audio.acc = s.acc; audio.count = s.count;
    audio.head = s.head; audio.tail = s.tail;
    audio.hp90_prev_in = s.hp90_prev_in; audio.hp90_prev_out = s.hp90_prev_out;
    audio.hp440_prev_in = s.hp440_prev_in; audio.hp440_prev_out = s.hp440_prev_out;
    audio.lp_out = s.lp_out;
    audio.hp37_prev_in = s.hp37_prev_in; audio.hp37_prev_out = s.hp37_prev_out;
    memcpy(audio.ring, s.ring, sizeof(s.ring));
    audio.band.cycles = s.band_cycles; audio.band.next_sample = s.band_next_sample;
    audio.band.previous_level = s.band_previous_level; audio.band.value = s.band_value;
    memcpy(audio.band.delta, s.band_delta, sizeof(s.band_delta));
    audio.level_dirty = 1;
    return true;
}

static int console_request = CYC_CONSOLE_DEFAULT;

int apu_console(void)
{
    if (console_request != CYC_CONSOLE_DEFAULT) return console_request;
    return hw_cart_famicom_only() ? CYC_CONSOLE_FAMICOM : CYC_CONSOLE_NES;
}

void apu_set_console(int console)
{
    APU_SYNC();
    console_request = console;
    if (audio.on) audio.console = apu_console();
}

void apu_set_audio_synthesis(CycAudioSynthesis synthesis)
{
    synthesis_request = synthesis == CYC_AUDIO_SYNTH_BAND_LIMITED
        ? CYC_AUDIO_SYNTH_BAND_LIMITED : CYC_AUDIO_SYNTH_LEGACY;
}

CycAudioSynthesis apu_audio_synthesis(void)
{
    return audio.on ? audio.synthesis : synthesis_request;
}

/*
 * The console's analog output stage, after the mixer (which includes the
 * cartridge's audio: on the Famicom the 2A03's audio leaves on cartridge pin
 * 46 and returns, mixed with the cartridge's, on pin 45, ahead of this stage).
 * Each stage is a first-order RC section discretized at the output rate,
 * a = RC / (RC + dt) for a high-pass, dt / (RC + dt) for a low-pass.
 *
 *   NES      two high-pass filters (90 Hz, 440 Hz) and a 14 kHz low-pass
 *            (nesdev wiki, APU Mixer: blargg's measurements of a front-loader's
 *            RCA output, matched to its 150 ohm / 10 uF output coupling and the
 *            47 kohm / 220 pF around the inverter amplifier by lidnariq).
 *   FAMICOM  one 37 Hz high-pass (nesdev wiki, APU Mixer: "The Famicom
 *            hardware instead ONLY specifies a first-order high-pass filter at
 *            37 Hz, followed by the unknown (and varying) properties of the RF
 *            modulator and demodulator"). The model stops where the NES model
 *            does, at the console's audio output: the RF modulator, the TV's
 *            demodulator and its FM de-emphasis (a ~2.1 kHz first-order
 *            low-pass when the modulator has no pre-emphasis) are receiver
 *            properties, as the TV behind the NES's RCA jack is. Judgment call,
 *            not oracle-verified (Mesen applies no output stage at all).
 *
 * The FDS RAM Adapter's ~2 kHz low-pass is not part of either: it filters only
 * the 2C33's sound before the adapter mixes it with the 2A03's (hw_fds_audio.c,
 * the hardware profile).
 */
static void audio_stage_setup(int sample_rate)
{
    double dt = 1.0 / sample_rate;
    double rc90 = 1.0 / (2 * 3.14159265358979 * 90), rc440 = 1.0 / (2 * 3.14159265358979 * 440),
           rc14k = 1.0 / (2 * 3.14159265358979 * 14000), rc37 = 1.0 / (2 * 3.14159265358979 * 37);
    audio.hp90_a = rc90 / (rc90 + dt);
    audio.hp440_a = rc440 / (rc440 + dt);
    audio.lp_a = dt / (rc14k + dt);
    audio.hp37_a = rc37 / (rc37 + dt);
}

static void audio_band_kernel_init(void)
{
    if (audio_band_kernel_ready) return;
    const double pi = 3.14159265358979323846;
    for (int p = 0; p <= AUDIO_BAND_PHASES; p++) {
        double *row = audio_band_kernel + p * AUDIO_BAND_TAPS;
        double fraction = (double)p / AUDIO_BAND_PHASES;
        double sum = 0;
        for (int k = 0; k < AUDIO_BAND_TAPS; k++) {
            double x = k - AUDIO_BAND_HALF - fraction;
            double ax = fabs(x);
            double h = 0;
            if (ax < AUDIO_BAND_HALF) {
                double sinc = ax < 1e-12 ? 1.0 : sin(pi * x) / (pi * x);
                /* Four-term Blackman-Harris, shifted onto [-HALF, HALF]. */
                double window = 0.35875
                    + 0.48829 * cos(pi * x / AUDIO_BAND_HALF)
                    + 0.14128 * cos(2 * pi * x / AUDIO_BAND_HALF)
                    + 0.01168 * cos(3 * pi * x / AUDIO_BAND_HALF);
                h = sinc * window;
            }
            row[k] = h;
            sum += h;
        }
        /* Every phase interpolates two unit-DC rows, so integration cannot
         * accumulate a phase-dependent DC error. */
        for (int k = 0; k < AUDIO_BAND_TAPS; k++) row[k] /= sum;
    }
    audio_band_kernel_ready = true;
}

static void audio_band_reset(void)
{
    audio_band_kernel_init();
    audio.band.cycles = 0;
    audio.band.next_sample = 0;
    audio.band.previous_level = 0;
    audio.band.value = 0;
    memset(audio.band.delta, 0, sizeof(audio.band.delta));
}

void apu_audio_enable(bool on, int sample_rate)
{
    APU_SYNC();
    audio.level_dirty = 1;
    audio.on = on && sample_rate > 0;
    if (!audio.on) return;
    const double cpu_rate = cyc_cpu_hz();
    audio.cycles_per_sample = cpu_rate / sample_rate;
    audio.phase = audio.acc = 0;
    audio.count = 0;
    audio.synthesis = synthesis_request;
    if (audio.synthesis == CYC_AUDIO_SYNTH_BAND_LIMITED) audio_band_reset();
    audio.console = apu_console();
    audio_stage_setup(sample_rate);
    for (int i = 0; i < 31; i++) audio.pulse_mix[i] = i ? (float)(95.52 / (8128.0 / i + 100)) : 0;
    for (int i = 0; i < 203; i++) audio.tnd_mix[i] = i ? (float)(163.67 / (24329.0 / i + 100)) : 0;
}

size_t apu_audio_read(int16_t *out, size_t max)
{
    APU_SYNC();
    size_t n = 0;
    while (n < max && audio.tail != audio.head) {
        out[n++] = audio.ring[audio.tail];
        audio.tail = (audio.tail + 1) % AUDIO_RING;
    }
    return n;
}

static void audio_emit(double level)
{
    ++synthesis_samples;
    /* Both models run on every sample, so switching between them (at once,
     * cyc_set_console) continues from the signal's history, not a stale one. */
    double hp = audio.hp90_a * (audio.hp90_prev_out + level - audio.hp90_prev_in);
    audio.hp90_prev_in = level;
    audio.hp90_prev_out = hp;
    double hp2 = audio.hp440_a * (audio.hp440_prev_out + hp - audio.hp440_prev_in);
    audio.hp440_prev_in = hp;
    audio.hp440_prev_out = hp2;
    audio.lp_out += audio.lp_a * (hp2 - audio.lp_out);
    double fam = audio.hp37_a * (audio.hp37_prev_out + level - audio.hp37_prev_in);
    audio.hp37_prev_in = level;
    audio.hp37_prev_out = fam;
    double s = (audio.console == CYC_CONSOLE_FAMICOM ? fam : audio.lp_out) * 30000.0;
    if (s > 32767) s = 32767;
    if (s < -32768) s = -32768;
    uint32_t next = (audio.head + 1) % AUDIO_RING;
    if (next == audio.tail) audio.tail = (audio.tail + 1) % AUDIO_RING; /* overrun: drop the oldest */
    audio.ring[audio.head] = (int16_t)s;
    audio.head = next;
}

void apu_debug_emit(double level) { APU_SYNC(); audio_emit(level); }

void cyc_audio_output_unobserved(unsigned source, bool unobserved)
{
    unsigned next = unobserved ? (audio.unobserved | source) : (audio.unobserved & ~source);
    if (next == audio.unobserved) return;
    /* Pending operation clocks belong to the previous policy. */
    APU_SYNC();
    if (!audio.unobserved) ++unobserved_spans;
    audio.unobserved = next;
    /* The sampler restarts on a sample boundary rather than averaging the
     * frozen partial sample with audible output. Filters keep their history. */
    if (!next) { audio.phase = 0; audio.acc = 0; audio.count = 0; }
}

static void audio_band_flush(double position)
{
    while ((double)(audio.band.next_sample + AUDIO_BAND_HALF) <= position) {
        size_t slot = audio.band.next_sample & (AUDIO_BAND_RING - 1);
        audio.band.value += audio.band.delta[slot];
        audio.band.delta[slot] = 0;
        audio_emit(audio.band.value);
        audio.band.next_sample++;
    }
}

static void audio_band_cycle(double level)
{
    double position = audio.band.cycles / audio.cycles_per_sample;
    double change = level - audio.band.previous_level;
    if (change != 0) {
        double whole = floor(position);
        int64_t base = (int64_t)whole;
        double phase = (position - whole) * AUDIO_BAND_PHASES;
        int p = (int)phase;
        double blend = phase - p;
        if (p >= AUDIO_BAND_PHASES) { p = AUDIO_BAND_PHASES - 1; blend = 1; }
        const double *row0 = audio_band_kernel + p * AUDIO_BAND_TAPS;
        const double *row1 = row0 + AUDIO_BAND_TAPS;
        int64_t first = base - AUDIO_BAND_HALF;
        for (int k = 0; k < AUDIO_BAND_TAPS; k++) {
            int64_t n = first + k;
            if (n < 0) continue; /* the pre-enable half of a startup edge */
            double coefficient = row0[k] + (row1[k] - row0[k]) * blend;
            audio.band.delta[(uint64_t)n & (AUDIO_BAND_RING - 1)] += change * coefficient;
        }
    }
    audio.band.previous_level = level;

    /* A sample is ready only after every transition inside the kernel's right
     * half has arrived. This is a fixed HALF-sample synthesis delay, not a
     * dependence on the host's read size or wall clock. */
    audio_band_flush(position);
    audio.band.cycles++;
}

/* A run of cycles whose level does not change. There is no transition to
 * integrate, so the kernel contributes nothing and only the samples the span
 * made ready need emitting — which is exactly what the per-cycle path would
 * have done, at a quarter of the calls. The APU's constant-output fast path
 * advances the output clock without ever reaching audio_output_cycle, so
 * without this the band-limited synthesizer would stall for the whole span. */
static void audio_band_advance(unsigned cycles)
{
    if (cycles == 0) return;
    /* audio_band_cycle reads the position BEFORE incrementing the cycle
     * counter, so the span's last examined position is cycles-1, not cycles. */
    double position = (double)(audio.band.cycles + cycles - 1) / audio.cycles_per_sample;
    audio.band.cycles += cycles;
    audio_band_flush(position);
}

static void audio_output_cycle(double level)
{
    if (audio.synthesis == CYC_AUDIO_SYNTH_BAND_LIMITED) {
        audio_band_cycle(level);
        return;
    }
    audio.acc += level;
    audio.count++;
    audio.phase += 1.0;
    if (audio.phase >= audio.cycles_per_sample) {
        audio.phase -= audio.cycles_per_sample;
        audio_emit(audio.acc / audio.count);
        audio.acc = 0;
        audio.count = 0;
    }
}

void apu_debug_synthesis_level(double level)
{
    if (audio.on) audio_output_cycle(level);
}

/* The sweep's target period. Pulse 1 negates by ones' complement, pulse 2 by
 * two's complement; a negated target below 0 never mutes the channel. */
static int sweep_target(int ch)
{
    const Pulse *p = &apu.pulse[ch];
    uint8_t r = apu.reg[1 + 4 * ch];
    int change = p->period >> (r & 7);
    if (r & 0x08) {
        int target = p->period - change - (ch == 0 ? 1 : 0);
        return target < 0 ? 0 : target;
    }
    return p->period + change;
}

static inline uint8_t envelope_volume(const Envelope *e, uint8_t reg)
{
    return (reg & 0x10) ? (reg & 15) : e->decay;
}

static void clock_envelope(Envelope *e, uint8_t reg)
{
    if (e->start) {
        e->start = 0;
        e->decay = 15;
        e->divider = reg & 15;
    } else if (e->divider == 0) {
        e->divider = reg & 15;
        if (e->decay) e->decay--;
        else if (reg & 0x20) e->decay = 15;
    } else {
        e->divider--;
    }
}

static void audio_quarter_frame(void)
{
    audio.level_dirty = 1;
    clock_envelope(&apu.pulse[0].env, apu.reg[0]);
    clock_envelope(&apu.pulse[1].env, apu.reg[4]);
    clock_envelope(&apu.noise_env, apu.reg[12]);
    if (apu.tri_linear_reload) apu.tri_linear = apu.reg[8] & 0x7F;
    else if (apu.tri_linear) apu.tri_linear--;
    if (!(apu.reg[8] & 0x80)) apu.tri_linear_reload = 0;
}

static void audio_half_frame(void)
{
    audio.level_dirty = 1;
    for (int ch = 0; ch < 2; ch++) {
        Pulse *p = &apu.pulse[ch];
        uint8_t r = apu.reg[1 + 4 * ch];
        int target = sweep_target(ch);
        if (p->sweep_divider == 0 && (r & 0x80) && (r & 7) && p->period >= 8 && target <= 0x7FF)
            p->period = (uint16_t)target;
        if (p->sweep_divider == 0 || p->sweep_reload) {
            p->sweep_divider = (r >> 4) & 7;
            p->sweep_reload = 0;
        } else {
            p->sweep_divider--;
        }
    }
}

/* Host policy, not machine state: channels (bit 0 pulse 1, 1 pulse 2, 2 triangle, 3 noise, 4 DMC) whose output is
 * silenced in the audio stream.  The APU keeps running (registers, counters, IRQs, hashes are unchanged); only the
 * mix drops them, so a mod can give a channel to a sound it plays itself and hand it back cleanly. */
static uint8_t audio_mute_mask;
void apu_set_audio_mute(uint8_t mask)
{
    APU_SYNC();
    mask &= 0x1F;
    if (mask != audio_mute_mask) audio.level_dirty = 1;
    audio_mute_mask = mask;
}

void apu_channel_levels(uint8_t out[5])
{
    APU_SYNC();
    /* The duty waveforms in output order from the step a $4003/$4007 write
     * resets to; bit 7 - step set = high (nesdev wiki, APU Pulse). */
    static const uint8_t duty[4] = {0x40, 0x60, 0x78, 0x9F};
    for (int ch = 0; ch < 2; ch++) {
        const Pulse *p = &apu.pulse[ch];
        uint8_t r = apu.reg[4 * ch];
        bool high = (duty[r >> 6] >> (7 - p->step)) & 1;
        out[ch] = (uint8_t)((high && apu.len[ch].count && p->period >= 8 && sweep_target(ch) <= 0x7FF)
                                ? envelope_volume(&p->env, r) : 0);
    }
    out[2] = apu.tri_out;
    out[3] = (uint8_t)((apu.len[CH_NOISE].count && !(apu.noise_lfsr & 1)) ? envelope_volume(&apu.noise_env, apu.reg[12]) : 0);
    out[4] = apu.dmc_level;
    for (int i = 0; i < 5; i++)
        if (audio_mute_mask >> i & 1) out[i] = 0;
}

bool apu_irq_output(void) { APU_SYNC(); return (apu.frame_irq_out | apu.dmc_irq) != 0; }

uint16_t apu_noise_lfsr(void) { APU_SYNC(); return apu.noise_lfsr; }

void apu_debug_set_dmc_timer(uint16_t cycles)
{
    APU_SYNC(); apu.dmc_timer = cycles;
#if NESRECOMP_APU_OPERATION
    apu_operation_deadline = 1;
#endif
}

void apu_debug_set_noise(uint16_t lfsr, uint16_t timer)
{
    APU_SYNC();
    audio.level_dirty = 1;
    apu.noise_lfsr = lfsr;
    apu.noise_timer = timer;
}

void apu_debug_dmc(ApuDmcView *v)
{
    APU_SYNC();
    v->addr = apu.dmc_addr;
    v->bytes = apu.dmc_bytes;
    v->timer = apu.dmc_timer;
    v->buffer = apu.dmc_buffer;
    v->have_buffer = apu.dmc_have_buffer;
    v->shifter = apu.dmc_shifter;
    v->bits = apu.dmc_bits;
    v->out_silent = apu.dmc_out_silent;
    v->playing = apu.dmc_playing;
    v->enable = apu.dmc_enable;
    v->dma = apu.dmc_dma;
}

static void audio_cycle(void)
{
    /* Timers: the pulse channels' count APU cycles, the others CPU cycles. */
    if (!apu.put) {
        for (int ch = 0; ch < 2; ch++) {
            Pulse *p = &apu.pulse[ch];
            if (p->timer == 0) {
                p->timer = p->period;
                p->step = (p->step + 1) & 7;
                if (apu.len[ch].count && p->period >= 8) audio.level_dirty = 1;
            } else {
                p->timer--;
            }
        }
    }
    if (apu.noise_timer == 0) {
        if (apu.len[CH_NOISE].count) audio.level_dirty = 1;
        apu.noise_timer = (uint16_t)(apu.noise_period - 1);
        unsigned tap = (apu.reg[14] & 0x80) ? 6 : 1;
        unsigned fb = (apu.noise_lfsr ^ (apu.noise_lfsr >> tap)) & 1;
        apu.noise_lfsr = (uint16_t)((apu.noise_lfsr >> 1) | (fb << 14));
    } else {
        apu.noise_timer--;
    }
    if (apu.tri_timer == 0) {
        apu.tri_timer = apu.tri_period;
        if (apu.len[CH_TRIANGLE].count && apu.tri_linear) apu.tri_step = (apu.tri_step + 1) & 31;
    } else {
        apu.tri_timer--;
    }
    /* Periods 0 and 1 step at ultrasonic rates that the output stages filter
     * to a constant; hold the last level rather than alias it. */
    if (apu.tri_period >= 2) {
        uint8_t next = (uint8_t)(apu.tri_step < 16 ? 15 - apu.tri_step : apu.tri_step - 16);
        if (next != apu.tri_out) audio.level_dirty = 1;
        apu.tri_out = next;
    }

#if NESRECOMP_APU_LEVEL_REFERENCE
    uint8_t out[5];
    apu_channel_levels(out);
    double level = audio.pulse_mix[out[0] + out[1]] + audio.tnd_mix[3 * out[2] + 2 * out[3] + out[4]];
#else
    if (audio.level_dirty || audio.level_dmc != apu.dmc_level) {
        uint8_t out[5];
        apu_channel_levels(out);
        audio.base_level = audio.pulse_mix[out[0] + out[1]] + audio.tnd_mix[3 * out[2] + 2 * out[3] + out[4]];
        audio.level_dirty = 0;
        audio.level_dmc = apu.dmc_level;
    }
    double level = audio.base_level;
#ifdef NESRECOMP_APU_VERIFY_LEVELS
    uint8_t expected[5];
    apu_channel_levels(expected);
    double reference = audio.pulse_mix[expected[0] + expected[1]] +
        audio.tnd_mix[3 * expected[2] + 2 * expected[3] + expected[4]];
    if (level != reference) {
        fprintf(stderr, "native APU level differs at cycle %llu\n", (unsigned long long)hw.cycles);
        abort();
    }
#endif
#endif

    if (!voice_busy) level += hw_cart_audio_level();
    if (audio.unobserved) { ++unobserved_output_cycles; return; }
    audio_output_cycle(level);
}

/* ------------------------------------------------------------------------- */
/* Registers                                                                 */
/* ------------------------------------------------------------------------- */

static void dmc_restart(void)
{
    apu.dmc_addr = apu.dmc_sample_addr;
    apu.dmc_bytes = apu.dmc_sample_len;
}

static void length_write(int ch, uint8_t value)
{
    if (apu.len[ch].enabled) {
        apu.len[ch].reload_value = length_table[value >> 3];
        apu.len[ch].reload = 1;
    }
}

void apu_write(uint16_t addr, uint8_t value)
{
    /* A write is a timestamped segment boundary. Commit the preceding signal
     * before changing any register; the next clock sees this exact write. */
    APU_SYNC();
#if NESRECOMP_APU_OPERATION
    apu_operation_deadline = 1;
#endif
    audio.level_dirty = 1;
    if (addr <= 0x400F) apu.reg[addr & 15] = value;
    switch (addr) {
    case 0x4002:
    case 0x4006: {
        Pulse *p = &apu.pulse[(addr - 0x4002) / 4];
        p->period = (uint16_t)((p->period & 0x700) | value);
        break;
    }
    case 0x4001:
    case 0x4005:
        apu.pulse[(addr - 0x4001) / 4].sweep_reload = 1;
        break;
    case 0x4003:
    case 0x4007: {
        int ch = (addr - 0x4003) / 4;
        Pulse *p = &apu.pulse[ch];
        length_write(ch, value);
        p->period = (uint16_t)((p->period & 0xFF) | ((value & 7) << 8));
        p->step = 0;
        p->env.start = 1;
        break;
    }
    case 0x4008:
        break;
    case 0x400A:
        apu.tri_period = (uint16_t)((apu.tri_period & 0x700) | value);
        break;
    case 0x400B:
        length_write(CH_TRIANGLE, value);
        apu.tri_period = (uint16_t)((apu.tri_period & 0xFF) | ((value & 7) << 8));
        apu.tri_linear_reload = 1;
        break;
    case 0x400E:
        apu.noise_period = (hw_pal() ? noise_period_table_pal : noise_period_table)[value & 15];
        break;
    case 0x400F:
        length_write(CH_NOISE, value);
        apu.noise_env.start = 1;
        break;
    case 0x4010:
        apu.dmc_irq_enable = (value & 0x80) != 0;
        apu.dmc_loop = (value & 0x40) != 0;
        apu.dmc_rate = (hw_pal() ? dmc_rate_table_pal : dmc_rate_table)[value & 15];
        if (!apu.dmc_irq_enable) apu.dmc_irq = 0;
        break;
    case 0x4011:
        apu.dmc_level = value & 0x7F;
        break;
    case 0x4012:
        apu.dmc_sample_addr = (uint16_t)(0xC000 | (value << 6));
        break;
    case 0x4013:
        apu.dmc_sample_len = (uint16_t)((value << 4) | 1);
        break;
    case 0x4014:
        apu.oam_dma = 1;
        apu.oam_dma_first = 1;
        apu.oam_dma_index = 0;
        apu.oam_dma_page = value;
        break;
    case 0x4015:
        apu.dmc_enable = (value & 0x10) != 0;
        for (int ch = 0; ch < 4; ch++) {
            apu.len[ch].enabled = (value >> ch) & 1;
            if (!apu.len[ch].enabled) apu.len[ch].count = 0;
        }
        /* The DMC acts on bit 4 1.5 or 2 APU cycles later. */
        apu.dmc_enable_delay = apu.put ? 3 : 4;
        if (apu.dmc_enable && apu.dmc_bytes == 0) {
            dmc_restart();
            if (apu.dmc_silent) apu.dmc_start_delay = 2;
        }
        apu.dmc_irq = 0;
        /* Explicit abort: disabling on the cycle a sample DMA is about to
         * start lets that DMA run, and the disable lands later. */
        if (!apu.dmc_enable &&
            ((apu.dmc_timer == 2 && !apu.put) || (apu.dmc_timer == apu.dmc_rate && apu.put)))
            apu.dmc_enable_delay = apu.put ? 5 : 6;
        /* Implicit abort: enabling just before the output unit needs a new
         * byte schedules a one-cycle DMA that is cancelled again. */
        if (apu.dmc_enable && ((apu.dmc_timer == 10 && !apu.put) || (apu.dmc_timer == 8 && apu.put)))
            apu.implicit_abort_armed = 1;
        break;
    case 0x4016:
        apu.strobe = value & 1;
        if (!apu.strobe) apu.strobed = 0;
        break;
    case 0x4017:
        apu.five_step = (value & 0x80) != 0;
        apu.irq_inhibit = (value & 0x40) != 0;
        if (apu.five_step) apu.half = apu.quarter = 1;
        if (apu.irq_inhibit) apu.frame_irq = apu.frame_irq_out = 0;
        apu.reset_delay = apu.put ? 3 : 4;
        break;
    default:
        break;
    }
}

uint8_t apu_read_status(void)
{
    APU_SYNC();
#if NESRECOMP_APU_OPERATION
    apu_operation_deadline = 1;
#endif
    uint8_t v = hw.internal_bus & 0x20;
    v |= apu.dmc_irq ? 0x80 : 0;
    v |= apu.frame_irq ? 0x40 : 0;
    /* Bit 4 follows the write immediately even though the DMC stops later. */
    v |= (apu.dmc_bytes != 0 && apu.dmc_enable) ? 0x10 : 0;
    for (int ch = 0; ch < 4; ch++) v |= apu.len[ch].count ? (1 << ch) : 0;
    hw.internal_bus = v;
    apu.frame_irq_clear = 1;
    return v;
}

uint8_t apu_read_controller(int port)
{
    APU_SYNC();
    uint8_t bit = (apu.shift[port] & 0x80) ? 1 : 0;
    /* The shift happens on the next APU cycles; a second consecutive read
     * postpones it. */
    apu.shift_delay[port] = 2;
    apu.strobed = 0;
    return bit;
}

bool hw_oam_dma_active(void) { return apu.oam_dma != 0; }

void hw_set_controller(int port, uint8_t buttons)
{
    APU_SYNC();
    apu.buttons[port & 1] = buttons;
}

/* ------------------------------------------------------------------------- */
/* Clock                                                                     */
/* ------------------------------------------------------------------------- */

static void clock_length_counters(void)
{
    audio.level_dirty = 1;
    if (apu.half) {
        for (int ch = 0; ch < 4; ch++) {
            LengthCounter *l = &apu.len[ch];
            /* A length write on a half-frame clock only takes if the counter
             * was already 0. */
            if (l->reload && l->count == 0) l->count = l->reload_value;
            else l->reload = 0;
            if (!l->enabled) l->count = 0;
            if (l->count && !l->halt && !l->reload) l->count--;
        }
    } else {
        for (int ch = 0; ch < 4; ch++) {
            LengthCounter *l = &apu.len[ch];
            if (l->reload) l->count = l->reload_value;
            l->reload = 0;
        }
    }
}

static uint64_t hr_apu_calls, hr_apu_iv_cycles, hr_audio_cycles;
static void apu_cycle_run(void)
{
    if (apu.strobe | apu.shift_delay[0] | apu.shift_delay[1]) {
        for (int port = 0; port < 2; port++) {
            if (apu.strobe) apu.shift_delay[port] = 0;
            else if (apu.shift_delay[port] && --apu.shift_delay[port] == 0)
                apu.shift[port] = (uint8_t)(apu.shift[port] << 1 | 1);
        }
    }

    if (!apu.put) {
        if (apu.strobe) {
            if (!apu.strobed) {
                apu.strobed = 1;
                apu.shift[0] = apu.buttons[0];
                apu.shift[1] = apu.buttons[1];
            }
        } else {
            apu.strobed = 0;
        }

        apu.dmc_timer -= 2;
        if (apu.dmc_timer == 0) {
            apu.dmc_timer = apu.dmc_rate;
            if (!apu.dmc_out_silent) {
                if (apu.dmc_shifter & 1) {
                    if (apu.dmc_level <= 125) apu.dmc_level += 2;
                } else if (apu.dmc_level >= 2) {
                    apu.dmc_level -= 2;
                }
            }
            apu.dmc_shifter >>= 1;
            if (--apu.dmc_bits == 0) {
                /* Output cycle ends. The output unit takes the sample buffer
                 * if a DMA has filled it, and is silent otherwise. */
                apu.dmc_bits = 8;
                apu.dmc_out_silent = !apu.dmc_have_buffer;
                if (apu.dmc_have_buffer) {
                    apu.dmc_shifter = apu.dmc_buffer;
                    apu.dmc_have_buffer = 0;
                }
                /* When the next DMA is scheduled (measured timing; dmc_silent
                 * is this model's view of an empty buffer for $4015). */
                if (apu.dmc_bytes > 0 || apu.implicit_abort_armed) {
                    if (!apu.dmc_dma && apu.dmc_dma_cooldown != 2) {
                        apu.dmc_dma = 1;
                        apu.dmc_dma_halt = 1;
                    }
                    if (apu.implicit_abort_armed) {
                        apu.implicit_abort = 1;
                        apu.implicit_abort_armed = 0;
                    }
                    apu.dmc_silent = 0;
                } else {
                    apu.dmc_silent = 1;
                }
            }
        }
        if (apu.dmc_dma_cooldown > 0) apu.dmc_dma_cooldown -= 2;
    } else {
        if (apu.frame_irq_clear) apu.frame_irq_clear = apu.frame_irq = apu.frame_irq_out = 0;
        if (apu.dmc_start_delay > 0 && --apu.dmc_start_delay == 0 && !apu.dmc_dma) {
            apu.dmc_dma = 1;
            apu.dmc_dma_halt = 1;
            apu.dmc_silent = 0;
        }
    }
    if (apu.dmc_enable_delay > 0 && --apu.dmc_enable_delay == 0) {
        apu.dmc_playing = apu.dmc_enable;
        if (!apu.dmc_playing) apu.dmc_bytes = 0;
    }

    /* Frame counter. A $4017 write resets it 3-4 cycles later. */
    if (!(apu.reset_delay & 0x80)) {
        apu.reset_delay--;
        if (apu.reset_delay & 0x80) apu.counter = 0;
    }
    apu.counter++;
    /* 2A07 frame sequencer, not a rescaled NTSC APU. Values follow the
     * PAL frame-counter measurements (NESdev APU Frame Counter). */
    unsigned counter = apu.counter;
    if (hw_pal()) {
        switch (counter) {
        case 8313: counter = 7457; break;
        case 16627: counter = 14913; break;
        case 24939: counter = 22371; break;
        case 33252: counter = 29828; break;
        case 33253: counter = 29829; break;
        case 33254: counter = 29830; break;
        case 41565: counter = 37281; break;
        case 41566: counter = 37282; break;
        default: counter = 0; break;
        }
    }
    switch (counter) {
    case 7457: apu.quarter = 1; break;
    case 14913: apu.quarter = apu.half = 1; break;
    case 22371: apu.quarter = 1; break;
    default:
        if (apu.five_step) {
            if (counter == 37281) apu.quarter = apu.half = 1;
            else if (counter == 37282) apu.counter = 0;
        } else if (counter == 29828) {
            apu.frame_irq = 1;
        } else if (counter == 29829) {
            apu.quarter = apu.half = 1;
            apu.frame_irq = 1;
            if (!apu.irq_inhibit) apu.frame_irq_out = 1;
        } else if (counter == 29830) {
            /* The flag is visible for these cycles even with IRQs inhibited. */
            apu.frame_irq = !apu.irq_inhibit;
            if (!apu.irq_inhibit) apu.frame_irq_out = 1;
            apu.counter = 0;
        }
        break;
    }

    if (apu.quarter) {
        apu.quarter = 0;
        if (audio.on) audio_quarter_frame();
    }
    if (apu.half && audio.on) audio_half_frame();
    if (apu.half | apu.len[0].reload | apu.len[1].reload | apu.len[2].reload | apu.len[3].reload)
        clock_length_counters();
    apu.half = 0;

    apu.len[CH_PULSE1].halt = (apu.reg[0] & 0x20) != 0;
    apu.len[CH_PULSE2].halt = (apu.reg[4] & 0x20) != 0;
    apu.len[CH_TRIANGLE].halt = (apu.reg[8] & 0x80) != 0;
    apu.len[CH_NOISE].halt = (apu.reg[12] & 0x20) != 0;

    if (audio.on) audio_cycle();
    apu.put = !apu.put;
}

/* The IRQ output is the frame interrupt OR the DMC interrupt, so acknowledging
 * one leaves the other asserted (nesdev wiki, APU). The frame interrupt reaches
 * it a sample after its $4015 flag is set (flag at 29828, IRQ from 29829 as
 * measured) and leaves it with the flag; the DMC flag drives it directly.
 *
 * /IRQ is one open-drain line shared with the cartridge, so a mapper's
 * interrupt (MMC3's scanline counter) is wired in parallel: a handler that
 * acknowledges the APU still sees the line held by the cartridge. */
/* Direct clocks retain the public single-step contract. Whole-run executors
 * below account their known duration less the existing constant-span total,
 * instead of repeating host instrumentation in every internal step. */
void apu_cycle(void)
{
    HR_COUNT(++hr_apu_calls; if (audio.on) ++hr_audio_cycles);
    apu_cycle_run();
}

/* A settled four-step frame IRQ stays asserted until a CPU register access.
 * Such accesses flush the cursor. Pending clears/resets and every DMA source
 * remain excluded; this does not predict a new interrupt or suppress one.
 * DMC output bytes are excluded too, so no DMC deadline is needed here. */
bool apu_native_masked_irq_ready(void)
{
#if NESRECOMP_APU_OPERATION
    /* The deferred operation holds no CPU-visible change before its
     * deadline: bring it current when one is due, then judge the settled
     * frame IRQ exactly as the per-cycle executor's state is judged. */
    if (apu_operation_active && apu_operation_pending >= apu_operation_deadline)
        apu_operation_sync();
#endif
    return apu.frame_irq && apu.frame_irq_out && !apu.irq_inhibit && !apu.five_step &&
           !apu.frame_irq_clear && (apu.reset_delay & 0x80) &&
           !(apu.oam_dma | apu.dmc_dma | apu.dmc_bytes | apu.dmc_irq |
             apu.dmc_enable_delay | apu.dmc_start_delay |
             apu.implicit_abort | apu.implicit_abort_armed);
}

static bool native_ready(uint8_t oam_dma)
{
#if NESRECOMP_APU_OPERATION
    if (apu_operation_active && apu_operation_pending >= apu_operation_deadline)
        apu_operation_sync();
#endif
    /* No memory transfer may be requested during an independent run. The
     * DMC output unit can keep shifting its already-owned bytes normally.
     * The frame sequencer may clock envelopes/lengths, but cannot raise IRQ. */
    return !(oam_dma | apu.dmc_dma |
#if NESRECOMP_APU_DMC_REFERENCE
             apu.dmc_bytes |
#endif
             apu.dmc_enable_delay | apu.dmc_start_delay |
             apu.implicit_abort | apu.implicit_abort_armed |
             apu.frame_irq_out | apu.dmc_irq) &&
           (apu.irq_inhibit || (apu.five_step && !apu.frame_irq));
}

bool apu_native_interval_ready(void) { return native_ready(apu.oam_dma); }
/* The sprite DMA itself is the interval's owner (hw_machine.c); every other
 * condition, including a pending or requested sample DMA, still refuses. */
bool apu_native_transfer_ready(void) { return native_ready(0); }

/* The output shifter can run independently until it consumes its byte and
 * asks the memory reader for another. Leave the request cycle itself, all
 * DMA steals, delayed enables/aborts and IRQ publication on the coupled clock.
 * put is the phase of the next APU clock; only get clocks subtract two. */
unsigned apu_native_interval_limit(unsigned limit)
{
#if NESRECOMP_APU_OPERATION
    if (apu_operation_active) {
        /* Preserve the existing independent CPU cursor's boundaries. Local
         * service events (e.g. a reset delay or a cleared status flag) can be
         * consumed inside that interval; only a real DMA request bounds it.
         * The byte deadline decreases linearly across deferred bit events. */
        if (apu.dmc_bytes && !(apu.dmc_timer & 1)) {
            if (!apu.dmc_bits) return 0;
            unsigned timer = apu.dmc_timer ? apu.dmc_timer : 65536u;
            unsigned before = timer - 2u + apu.put +
                (unsigned)(apu.dmc_bits - 1u) * apu.dmc_rate;
            if (before <= apu_operation_pending) return 0;
            before -= apu_operation_pending;
            if (before < limit) limit = before;
        }
        return limit;
    }
#endif
#if !NESRECOMP_APU_DMC_REFERENCE
    if (apu.dmc_bytes && !(apu.dmc_timer & 1)) {
        if (!apu.dmc_bits) return 0;
        unsigned timer = apu.dmc_timer ? apu.dmc_timer : 65536u;
        unsigned before_request = timer - 2u + apu.put +
            (unsigned)(apu.dmc_bits - 1u) * apu.dmc_rate;
        if (before_request < limit) limit = before_request;
    }
#endif
    return limit;
}

#if !NESRECOMP_APU_LEVEL_REFERENCE || NESRECOMP_APU_OPERATION
/* Advance a periodic countdown without walking its non-event clocks. A zero
 * countdown expires on the next clock and reloads period, exactly as above. */
static unsigned advance_timer(uint16_t *timer, unsigned period, unsigned clocks)
{
    if (clocks <= *timer) { *timer = (uint16_t)(*timer - clocks); return 0; }
    unsigned after = clocks - *timer - 1;
    *timer = (uint16_t)(period - after % (period + 1));
    return 1 + after / (period + 1);
}

static unsigned constant_output_limit(unsigned limit)
{
#if NESRECOMP_APU_OPERATION
    /* The older interval caller already excluded these coupled side effects.
     * A timestamped operation must explicitly retain their event clocks. */
    if (operation_running && (apu.strobe || apu.dmc_enable_delay || apu.dmc_start_delay ||
        apu.implicit_abort || apu.implicit_abort_armed)) return 0;
#endif
    if (audio.level_dirty || audio.level_dmc != apu.dmc_level ||
        apu.strobed || apu.shift_delay[0] || apu.shift_delay[1] ||
        apu.frame_irq_clear || !(apu.reset_delay & 0x80) ||
        apu.quarter || apu.half || apu.dmc_dma_cooldown ||
        apu.len[0].reload || apu.len[1].reload || apu.len[2].reload || apu.len[3].reload)
        return 0;
    /* Every sequencer event retains the ordinary event-cycle implementation,
     * including raw IRQ-flag changes when IRQ output is inhibited. */
    static const unsigned frame_events[] = { 7457, 14913, 22371, 29828, 29829, 29830 };
    unsigned terminal = apu.five_step ? 37282 : 29830;
    if (apu.counter >= terminal) return 0;
    unsigned next = terminal;
    for (unsigned i = 0; i < (apu.five_step ? 3u : 6u); ++i)
        if (frame_events[i] > apu.counter) { next = frame_events[i]; break; }
    if (apu.five_step && next == terminal && apu.counter < 37281) next = 37281;
    unsigned n = next - apu.counter - 1;
    if (n < limit) limit = n;
    /* DMC's output unit still runs after its DMA has stopped. An odd debug
     * countdown cannot reach zero under subtract2; zero wraps to65536. */
    if (!(apu.dmc_timer & 1)) {
        n = (apu.dmc_timer ? apu.dmc_timer : 65536u) - 2 + apu.put;
        if (n < limit) limit = n;
    }
    for (unsigned ch = 0; ch < 2; ++ch) {
        const Pulse *p = &apu.pulse[ch];
        if (apu.len[ch].count && p->period >= 8 && sweep_target((int)ch) <= 0x7ff) {
            n = 2u * p->timer + apu.put;
            if (n < limit) limit = n;
        }
    }
    if (apu.tri_period >= 2) {
        uint8_t level = (uint8_t)(apu.tri_step < 16 ? 15 - apu.tri_step : apu.tri_step - 16);
        if (level != apu.tri_out) return 0;
        if (apu.len[CH_TRIANGLE].count && apu.tri_linear && apu.tri_timer < limit)
            limit = apu.tri_timer;
    }
    if (apu.len[CH_NOISE].count && apu.noise_timer < limit) limit = apu.noise_timer;
    /* Stop conservatively before sampling. The remaining loop keeps each
     * acc+=level and phase+=1.0 operation in the original scalar order. */
    /* A whole operation emits its samples itself. The original native-span
     * service continues to leave sample boundaries to its scalar executor. */
#if NESRECOMP_APU_OPERATION
    if (operation_running) return limit;
#endif
    if (audio.unobserved) return limit;
    double room = audio.cycles_per_sample - audio.phase;
    if (!(room >= 2.0) || room > 2147483647.0) return 0;
    n = (unsigned)room - 1;
    return n < limit ? n : limit;
}

static void constant_output_run(unsigned cycles)
{
    unsigned gets = (cycles + 1u - apu.put) / 2u;
    for (unsigned ch = 0; ch < 2; ++ch) {
        Pulse *p = &apu.pulse[ch];
        unsigned steps = advance_timer(&p->timer, p->period, gets);
        p->step = (uint8_t)((p->step + steps) & 7);
    }
    unsigned steps = advance_timer(&apu.tri_timer, apu.tri_period, cycles);
    if (apu.len[CH_TRIANGLE].count && apu.tri_linear)
        apu.tri_step = (uint8_t)((apu.tri_step + steps) & 31);
    unsigned noise = advance_timer(&apu.noise_timer, (uint16_t)(apu.noise_period - 1u), cycles);
    unsigned tap = (apu.reg[14] & 0x80) ? 6 : 1;
    while (noise--) {
        unsigned feedback = (apu.noise_lfsr ^ (apu.noise_lfsr >> tap)) & 1;
        apu.noise_lfsr = (uint16_t)((apu.noise_lfsr >> 1) | (feedback << 14));
    }
    apu.dmc_timer = (uint16_t)(apu.dmc_timer - 2u * gets);
    apu.counter = (uint16_t)(apu.counter + cycles);
    apu.len[CH_PULSE1].halt = (apu.reg[0] & 0x20) != 0;
    apu.len[CH_PULSE2].halt = (apu.reg[4] & 0x20) != 0;
    apu.len[CH_TRIANGLE].halt = (apu.reg[8] & 0x80) != 0;
    apu.len[CH_NOISE].halt = (apu.reg[12] & 0x20) != 0;
    if (audio.unobserved) {
        unobserved_output_cycles += cycles;
    } else if (audio.synthesis == CYC_AUDIO_SYNTH_BAND_LIMITED) {
        audio_band_advance(cycles);
    } else {
#if NESRECOMP_APU_OPERATION && FLT_RADIX == 2 && FLT_MANT_DIG == 24 && DBL_MANT_DIG == 53
    /* On these non-expansion boards mixer values are binary32 (or exact sums
     * of two binary32 values), multiples of 2^-31 and below 2. At most 2^21
     * clocks fit in a sample, so their binary64 sum/product remains exact.
     * Phase advances only as far as the next sample; integer clock additions
     * have the same rounding as the original sequence of +1 operations. */
    if (operation_running && audio.cycles_per_sample >= 1.0 &&
        audio.cycles_per_sample <= 2097152.0) {
        unsigned left = cycles;
        while (left) {
            unsigned n = left;
            double room = audio.cycles_per_sample - audio.phase;
            if (room < n) {
                if (room <= 1.0) n = 1;
                else { n = (unsigned)room; if ((double)n < room) ++n; }
            }
            audio.acc += audio.base_level * n;
            audio.count += n;
            audio.phase += n;
            if (audio.phase >= audio.cycles_per_sample) {
                audio.phase -= audio.cycles_per_sample;
                audio_emit(audio.acc / audio.count);
                audio.acc = 0;
                audio.count = 0;
            }
            left -= n;
        }
    } else
#endif
    {
    for (unsigned i = 0; i < cycles; ++i) {
        audio.acc += audio.base_level;
        audio.phase += 1.0;
#if NESRECOMP_APU_OPERATION
        if (operation_running) {
            ++audio.count;
            if (audio.phase >= audio.cycles_per_sample) {
                audio.phase -= audio.cycles_per_sample;
                audio_emit(audio.acc / audio.count);
                audio.acc = 0;
                audio.count = 0;
            }
        }
#endif
    }
#if NESRECOMP_APU_OPERATION
    if (!operation_running)
#endif
    audio.count += cycles;
    }
    }
    apu.put ^= cycles & 1;
    ++apu_native_event_spans;
    apu_native_event_cycles += cycles;
}
#endif

#if NESRECOMP_APU_OPERATION
/* Only CPU-visible events bound clock debt. Tone and envelope events are
 * consumed inside the producer and do not dispatch through the machine. */
static unsigned operation_observation_deadline(void)
{
    if (apu.oam_dma || apu.dmc_dma || apu.dmc_enable_delay || apu.dmc_start_delay ||
        apu.implicit_abort || apu.implicit_abort_armed || apu.frame_irq_clear ||
        !(apu.reset_delay & 0x80) || apu.dmc_dma_cooldown)
        return 1;
    unsigned deadline = 32768;
    if (!apu.five_step && !apu.irq_inhibit) {
        unsigned next = apu.counter < 29828 ? 29828 :
            apu.counter < 29829 ? 29829 : 29830;
        deadline = next > apu.counter ? next - apu.counter : 1;
    }
    if (apu.dmc_bytes && !(apu.dmc_timer & 1)) {
        unsigned timer = apu.dmc_timer ? apu.dmc_timer : 65536u;
        unsigned request = apu.dmc_bits ? timer - 2u + apu.put +
            (unsigned)(apu.dmc_bits - 1u) * apu.dmc_rate + 1u : 1u;
        if (request < deadline) deadline = request;
    }
    return deadline;
}

void apu_operation_sync(void)
{
    if (operation_running || !apu_operation_pending) return;
    unsigned cycles = apu_operation_pending;
#if NESRECOMP_HEADROOM_COUNTERS
    unsigned hr_cycles = cycles;
    uint64_t hr_skipped = apu_native_event_cycles;
#endif
    apu_operation_pending = 0;
    operation_running = true;
    while (cycles) {
        /* Timers/countdowns advance arithmetically between actual events.
         * Retaining the scalar event clock preserves delayed register writes,
         * length races, DMC shifter handoff and frame-sequencer ordering. */
        unsigned n = audio.on ? constant_output_limit(cycles) : 0;
        if (n) { constant_output_run(n); cycles -= n; }
        else { apu_cycle_run(); --cycles; }
    }
    HR_COUNT(uint64_t steps = hr_cycles - (apu_native_event_cycles - hr_skipped);
        hr_apu_calls += steps; if (audio.on) hr_audio_cycles += steps);
    operation_running = false;
    apu_operation_deadline = operation_observation_deadline();
}
#endif

void apu_native_interval_run(unsigned cycles)
{
    HR_COUNT(hr_apu_iv_cycles += cycles);
#if NESRECOMP_APU_OPERATION
    if (apu_operation_active) {
        apu_operation_pending += cycles;
        if (apu_operation_pending >= apu_operation_deadline) apu_operation_sync();
        return;
    }
#endif
#if NESRECOMP_HEADROOM_COUNTERS
    unsigned hr_cycles = cycles;
    uint64_t hr_skipped = apu_native_event_cycles;
#endif
#if !NESRECOMP_APU_LEVEL_REFERENCE
    /* The machine proved no DMA/IRQ deadline; a board clocked per CPU cycle
     * (expansion audio) never reaches here (hw_native_interval_run). Dense
     * audible timers and short runs keep the simpler executor. */
    if (cycles >= 8 && audio.on && !apu.strobe && !hw_cart.watch_cpu && !hw_cart.clock_late &&
        !(apu.len[CH_TRIANGLE].count && apu.tri_linear && apu.tri_period >= 2 && apu.tri_period < 8) &&
        !(apu.len[CH_NOISE].count && apu.noise_period < 8)) {
        while (cycles >= 4) {
            unsigned n = constant_output_limit(cycles);
            if (n >= 4) { constant_output_run(n); cycles -= n; }
            else { apu_cycle_run(); --cycles; }
        }
    }
#endif
    while (cycles--) apu_cycle_run();
    HR_COUNT(uint64_t steps = hr_cycles - (apu_native_event_cycles - hr_skipped);
        hr_apu_calls += steps; if (audio.on) hr_audio_cycles += steps);
}

void apu_sample_irq(void)
{
#if NESRECOMP_APU_OPERATION
    if (apu_operation_active && apu_operation_pending >= apu_operation_deadline)
        apu_operation_sync();
#endif
    bool cart = hw_cart_irq();
    uint8_t line = (uint8_t)(apu.frame_irq_out | apu.dmc_irq | (uint8_t)cart);
    if (line && !hw.irq_line)
        cyc_ring_push(CYC_EV_IRQ_EDGE, (uint16_t)((apu.frame_irq_out ? 1 : 0) | (apu.dmc_irq ? 2 : 0) | (cart ? 4 : 0)),
                      (uint32_t)ppu.scanline << 16 | ppu.dot);
    hw.irq_line = line;
    if (apu.frame_irq && !apu.irq_inhibit) apu.frame_irq_out = 1;
}

/* ------------------------------------------------------------------------- */
/* DMAs                                                                      */
/* ------------------------------------------------------------------------- */

bool dma_wants_cycle(void)
{
    return hw.cpu_reading && ((apu.dmc_dma && (apu.dmc_playing || apu.implicit_abort)) || apu.oam_dma);
}

/* A cycle in which a DMA holds the CPU without a transfer of its own: the
 * CPU's pending read stays on the bus and is repeated. */
static void dma_halt(void)
{
    if (cyc_trace_enabled) cyc_trace_dma(true);
    hw_bus_read(hw.cpu_addr);
}

static void oam_dma_get(void)
{
    apu.oam_dma_aligned = 1;
    apu.oam_dma_value = hw_bus_read((uint16_t)(apu.oam_dma_page << 8 | apu.oam_dma_index));
}

static void oam_dma_put(void)
{
    if (!apu.oam_dma_aligned) {
        dma_halt();
        return;
    }
    hw_bus_write(0x2004, apu.oam_dma_value);
    if (++apu.oam_dma_index == 0) {
        apu.oam_dma = 0;
        apu.oam_dma_aligned = 0;
    }
}

static void dmc_dma_get_value(uint8_t value)
{
    apu.dmc_buffer = value;
    apu.dmc_have_buffer = 1;
    if (++apu.dmc_addr == 0) apu.dmc_addr = 0x8000;
    if (apu.dmc_bytes > 0) apu.dmc_bytes--;
    if (apu.dmc_bytes == 0) {
        if (!apu.dmc_loop) {
            apu.dmc_playing = 0;
            if (apu.dmc_irq_enable) apu.dmc_irq = 1;
        } else {
            dmc_restart();
        }
    }
    apu.dmc_dma = 0;
    apu.oam_dma_aligned = 0;
    apu.dmc_dma_cooldown = 2;
}
static void dmc_dma_get(void) {dmc_dma_get_value(hw_bus_read(apu.dmc_addr));}

/* A DMA cycle. Put cycles write (the sprite DMA's $2004 store) or wait; get
 * cycles read. With both DMAs pending, the sprite DMA has the put cycles
 * and the sample DMA the get cycles; a halted DMA yields to the other. */
void dma_cycle(void)
{
    APU_SYNC();
    if (cyc_trace_enabled) cyc_trace_dma(false);
    /* Extra blank lines freeze the audio clock, including apu.put. The DMA
     * bus still alternates with CPU cycles: a frozen put half otherwise holds
     * a pending sample (or OAM) transfer until the entire budget expires. */
    bool put = hw_extra_timing.active ? (hw.cycles & 1u) != 0 : apu.put != 0;
    if (apu.oam_dma && apu.oam_dma_first) {
        apu.oam_dma_first = 0;
        if (!put) apu.oam_dma_halt = 1;
    }
    bool dmc = apu.dmc_dma, oam = apu.oam_dma;
    if (put) {
        if (dmc && oam) {
            if (apu.dmc_dma_halt && apu.oam_dma_halt) dma_halt();
            else if (apu.oam_dma_halt) dma_halt(); /* the sample DMA's put cycle */
            else oam_dma_put();
        } else if (dmc) {
            dma_halt();
        } else if (apu.oam_dma_halt) {
            dma_halt();
        } else {
            oam_dma_put();
        }
    } else {
        if (dmc && oam) {
            if (apu.dmc_dma_halt && apu.oam_dma_halt) dma_halt();
            else if (apu.dmc_dma_halt) oam_dma_get();
            else dmc_dma_get();
        } else if (dmc) {
            if (apu.dmc_dma_halt) dma_halt();
            else dmc_dma_get();
        } else if (apu.oam_dma_halt) {
            dma_halt();
        } else {
            oam_dma_get();
        }
        apu.dmc_dma_halt = 0;
        apu.oam_dma_halt = 0;
    }
}

/* In its steady phase a sprite DMA alternates a get (page:index) and a put
 * ($2004) on the APU's put phase alone. With no sample DMA pending, that
 * schedule is fixed, so the machine runs a stretch of it as one operation:
 * this plans the stores, hw_machine.c advances the devices in one interval.
 * The start and every sample-DMA collision stay on dma_cycle. */
unsigned apu_oam_transfer_status(uint8_t *page)
{
    APU_SYNC();
    *page = apu.oam_dma_page;
    if (!apu.oam_dma) return APU_OAM_NONE;
    if (apu.dmc_dma) return APU_OAM_DMC;
    /* Unaligned after the first get only follows a sample fetch. */
    if (apu.oam_dma_first || apu.oam_dma_halt || !apu.oam_dma_aligned)
        return apu.oam_dma_index ? APU_OAM_DMC : APU_OAM_START;
    return APU_OAM_STEADY;
}

unsigned apu_oam_transfer_run(unsigned cycles, const uint8_t *ram, uint8_t *stores, unsigned *count,
                              unsigned *first, uint8_t *bus, bool *read)
{
    APU_SYNC();
    bool put = apu.put != 0;
    unsigned j = 0, n = 0;
    *first = 0;
    while (j < cycles) {
        bool store = put ^ (j & 1u);
        ++j;
        if (store) {
            if (!n) *first = j;
            *bus = stores[n++] = apu.oam_dma_value;
            *read = false;
            if (++apu.oam_dma_index == 0) {
                apu.oam_dma = 0;
                apu.oam_dma_aligned = 0;
                break;
            }
        } else {
            *bus = apu.oam_dma_value = ram[(apu.oam_dma_page << 8 | apu.oam_dma_index) & 0x7FFu];
            *read = true;
        }
    }
    *count = n;
    return j;
}

void dma_end_of_cycle(void)
{
    /* The implicit abort's DMA only runs on the cycle right after it is
     * scheduled; a write cycle there cancels it. */
    if (apu.dmc_dma && apu.implicit_abort) apu.implicit_abort = 0;
}

/* ------------------------------------------------------------------------- */
/* Power-on, state                                                           */
/* ------------------------------------------------------------------------- */

void *apu_state_ptr(size_t *size)
{
    APU_SYNC();
#if NESRECOMP_APU_OPERATION
    /* The caller may replace the state through this pointer. Recompute its
     * deadline on the first clock, rather than carrying a pre-load schedule. */
    apu_operation_deadline = 1;
#endif
    audio.level_dirty = 1;
    *size = sizeof(apu);
    return &apu;
}

static void apu_reset_channels(void) {
    audio.level_dirty = 1;
    memset(&apu, 0, sizeof(apu));
    apu.put = 1;
    apu.reset_delay = 0xFF;
    apu.dmc_rate = hw_pal() ? dmc_rate_table_pal[0] : 428;
    apu.dmc_timer = 1022;
    apu.dmc_sample_addr = apu.dmc_addr = 0xC000;
    apu.dmc_sample_len = 1;
    apu.dmc_bits = 8;
    apu.dmc_silent = 1;
    apu.dmc_out_silent = 1;
    apu.noise_lfsr = 1;
    apu.noise_period = noise_period_table[0];
    apu.tri_out = 15;
}
void apu_power_on(void)
{
    /* A new machine must not inherit the previous match's queued PCM,
     * sampler or analog filter history. Hosts enable their selected output
     * rate after power-on, just as they do in a fresh process. The user's
     * console/synthesis requests remain separate bootstrap settings, and the
     * host's unobserved-output policy bits are host state, not machine state. */
    unsigned unobserved = audio.unobserved;
    memset(&audio, 0, sizeof(audio));
    audio.unobserved = unobserved;
#if NESRECOMP_APU_OPERATION
    apu_operation_pending = 0;
    apu_operation_deadline = 1;
    operation_running = false;
    operation_eligible = false;
#if FLT_RADIX == 2 && FLT_MANT_DIG == 24 && DBL_MANT_DIG == 53 && FLT_EVAL_METHOD == 0
    operation_decline = NESRECOMP_APU_LEVEL_REFERENCE ? "level_reference" :
        fegetround() != FE_TONEAREST ? "rounding_mode" :
        hw_pal() ? "region" :
        (hw_cart.watch_cpu || hw_cart.clock_late) ? "board" :
        NULL;
    operation_eligible = operation_decline == NULL;
#else
    operation_decline = "float_format";
#endif
    apu_operation_active = operation_eligible;
#endif
    apu_native_event_spans = apu_native_event_cycles = 0;
    apu_reset_channels();
}

/* Bootstrap policy, not serialized machine state. Both executors materialize
 * the same APU image; clock debt must be drained before changing ownership.
 * Eligibility is sampled at power-on and the session fixes this selection
 * before admitting frame0, never in the middle of a match. */
bool cyc_apu_operation_available(void)
{
#if NESRECOMP_APU_OPERATION
    return operation_eligible;
#else
    return false;
#endif
}
bool cyc_apu_operation_select(bool native)
{
    if (native && !cyc_apu_operation_available()) return false;
    APU_SYNC();
#if NESRECOMP_APU_OPERATION
    apu_operation_active = native;
    apu_operation_deadline = 1;
#endif
    return true;
}

#define APU_FIELD(f) {#f, offsetof(HwApu, f), sizeof(((HwApu *)0)->f)}
static const struct {
    const char *name;
    size_t      offset, size;
} apu_fields[] = {
    APU_FIELD(put), APU_FIELD(five_step), APU_FIELD(irq_inhibit), APU_FIELD(reset_delay), APU_FIELD(counter),
    APU_FIELD(quarter), APU_FIELD(half), APU_FIELD(frame_irq), APU_FIELD(frame_irq_clear), APU_FIELD(frame_irq_out),
    APU_FIELD(len), APU_FIELD(reg), APU_FIELD(dmc_irq_enable), APU_FIELD(dmc_loop), APU_FIELD(dmc_irq),
    APU_FIELD(dmc_rate), APU_FIELD(dmc_timer), APU_FIELD(dmc_level), APU_FIELD(dmc_sample_addr),
    APU_FIELD(dmc_sample_len), APU_FIELD(dmc_bytes), APU_FIELD(dmc_addr), APU_FIELD(dmc_buffer),
    APU_FIELD(dmc_shifter), APU_FIELD(dmc_have_buffer), APU_FIELD(dmc_out_silent), APU_FIELD(dmc_bits), APU_FIELD(dmc_silent), APU_FIELD(dmc_playing),
    APU_FIELD(dmc_enable), APU_FIELD(dmc_enable_delay), APU_FIELD(dmc_start_delay), APU_FIELD(dmc_dma_cooldown),
    APU_FIELD(implicit_abort), APU_FIELD(implicit_abort_armed), APU_FIELD(dmc_dma), APU_FIELD(dmc_dma_halt),
    APU_FIELD(oam_dma), APU_FIELD(oam_dma_first), APU_FIELD(oam_dma_halt), APU_FIELD(oam_dma_aligned),
    APU_FIELD(oam_dma_page), APU_FIELD(oam_dma_index), APU_FIELD(oam_dma_value), APU_FIELD(strobe),
    APU_FIELD(strobed), APU_FIELD(shift), APU_FIELD(shift_delay), APU_FIELD(buttons),
};

uint64_t apu_state_hash(uint64_t h)
{
    APU_SYNC();
    uint64_t acc = 0;
    for (size_t k = 0; k < sizeof(apu_fields) / sizeof(apu_fields[0]); k++) {
        const uint8_t *b = (const uint8_t *)&apu + apu_fields[k].offset;
        for (size_t i = 0; i < apu_fields[k].size; i++) acc = acc * 131 + b[i];
    }
    return h ^ (acc + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2));
}

void apu_state_dump(void *file)
{
    APU_SYNC();
    FILE *f = (FILE *)file;
    for (size_t k = 0; k < sizeof(apu_fields) / sizeof(apu_fields[0]); k++) {
        const uint8_t *b = (const uint8_t *)&apu + apu_fields[k].offset;
        fprintf(f, "apu.%s", apu_fields[k].name);
        for (size_t i = 0; i < apu_fields[k].size; i++) fprintf(f, "%s%02X", i % 32 ? "" : " ", b[i]);
        fputc('\n', f);
    }
}

#if NESRECOMP_HEADROOM_COUNTERS
unsigned hr_apu_block_reason(void)
{
    if (apu.oam_dma) return 1;
    if (apu.dmc_dma |
#if NESRECOMP_APU_DMC_REFERENCE
        apu.dmc_bytes |
#endif
        apu.dmc_enable_delay | apu.dmc_start_delay |
        apu.implicit_abort | apu.implicit_abort_armed | apu.dmc_irq) return 2;
    if (apu.frame_irq_out || !(apu.irq_inhibit || (apu.five_step && !apu.frame_irq))) return 3;
    return 4u;
}

void hr_apu_print(void)
{
    hr_print("HR_apu apu_cycle_calls=%llu interval_cycles=%llu constant_skipped_cycles=%llu constant_spans=%llu audio_on_cycles=%llu irq_inhibit=%u five_step=%u dmc_playing=%u\n",
           (unsigned long long)hr_apu_calls, (unsigned long long)hr_apu_iv_cycles,
           (unsigned long long)apu_native_event_cycles, (unsigned long long)apu_native_event_spans,
           (unsigned long long)hr_audio_cycles, (unsigned)apu.irq_inhibit, (unsigned)apu.five_step, (unsigned)apu.dmc_playing);
#if NESRECOMP_APU_OPERATION
    hr_print("HR_apu_operation built=1 eligible=%u active=%u decline=%s board=%u\n",
             (unsigned)operation_eligible, (unsigned)apu_operation_active,
             operation_eligible ? (apu_operation_active ? "none" : "session_policy") : operation_decline,
             (unsigned)hw_cart.mapper);
#else
    hr_print("HR_apu_operation built=0 eligible=0 active=0 decline=reference_build board=%u\n",
             (unsigned)hw_cart.mapper);
#endif
    hr_print("HR_unobserved audio_output_cycles=%llu spans=%llu now=%u picture=produced\n",
             (unsigned long long)unobserved_output_cycles, (unsigned long long)unobserved_spans, audio.unobserved);
}
#endif

/* Audio-only contexts use the same 2A03 and sampler, never the master clock.
 * The engine owns one emulation thread; calls cannot nest or run in an
 * isolated CPU scope. Keep the large output buffer off the C stack. */
struct CycApuVoice {
    HwApu state;
    ApuAudio output;
    unsigned rate;
    uint8_t mute;
    CycApuSampleRead read;
    void *read_ctx;
};
static struct {
    HwApu state;
    ApuAudio output;
    uint8_t mute;
#if NESRECOMP_APU_OPERATION
    unsigned pending,deadline;
    bool active,running;
#endif
} voice_backup;
typedef struct {
    uint32_t schema,rate,mute;
    HwApu state;
    ApuOutputState output;
} ApuVoiceImage;

static bool voice_enter(CycApuVoice *v) {
    if(!v||voice_busy||hw_isolated)return false;
    APU_SYNC();
    voice_backup.state=apu;voice_backup.output=audio;voice_backup.mute=audio_mute_mask;
#if NESRECOMP_APU_OPERATION
    voice_backup.pending=apu_operation_pending;voice_backup.deadline=apu_operation_deadline;
    voice_backup.active=apu_operation_active;voice_backup.running=operation_running;
    apu_operation_active=false;apu_operation_pending=0;operation_running=false;
#endif
    apu=v->state;audio=v->output;audio_mute_mask=v->mute;voice_busy=true;
    return true;
}
static void voice_leave(CycApuVoice *v) {
    v->state=apu;v->output=audio;v->mute=audio_mute_mask;
    apu=voice_backup.state;audio=voice_backup.output;audio_mute_mask=voice_backup.mute;
#if NESRECOMP_APU_OPERATION
    apu_operation_pending=voice_backup.pending;apu_operation_deadline=voice_backup.deadline;
    apu_operation_active=voice_backup.active;operation_running=voice_backup.running;
#endif
    voice_busy=false;
}
CycApuVoice *cyc_apu_voice_new(unsigned rate,CycApuSampleRead read,void *ctx) {
    if(!rate||rate>384000||voice_busy||hw_isolated)return NULL;
    CycApuVoice *v=(CycApuVoice *)calloc(1,sizeof *v);if(!v)return NULL;
    v->rate=rate;v->read=read;v->read_ctx=ctx;
    if(!voice_enter(v)){free(v);return NULL;}
    apu_reset_channels();apu_audio_enable(true,(int)rate);
    voice_leave(v);return v;
}
void cyc_apu_voice_free(CycApuVoice *v) {if(!voice_busy)free(v);}
bool cyc_apu_voice_run(CycApuVoice *v,const CycApuWrite *writes,size_t count,
                       unsigned cycles,uint8_t channels) {
    if(!v||(!writes&&count)||count>512||!cycles||cycles>65536)return false;
    for(size_t i=0;i<count;i++) {
        unsigned a=writes[i].addr;
        if(writes[i].cycle>cycles||(i&&writes[i].cycle<writes[i-1].cycle)||
           a<0x4000||a>0x4017||a==0x4014||a==0x4016)return false;
    }
    if(!voice_enter(v))return false;
    apu_set_audio_mute((uint8_t)(~channels&31));
    size_t event=0;
    for(unsigned cycle=0;cycle<=cycles;cycle++) {
        while(event<count&&writes[event].cycle==cycle) {
            apu_write(writes[event].addr,writes[event].value);++event;
        }
        if(cycle==cycles)break;
        apu_cycle_run();
        /* An audio fetch services the same DMC output/buffer state. It never
         * repeats a CPU read, steals guest time or touches the live bus. */
        if(apu.dmc_dma&&(apu.dmc_playing||apu.implicit_abort)&&!apu.put) {
            if(apu.dmc_dma_halt)apu.dmc_dma_halt=0;
            else dmc_dma_get_value(v->read?v->read(v->read_ctx,apu.dmc_addr):0);
        }
        dma_end_of_cycle();
    }
    voice_leave(v);return true;
}
size_t cyc_apu_voice_read(CycApuVoice *v,int16_t *samples,size_t count) {
    if(!samples||!voice_enter(v))return 0;
    size_t n=apu_audio_read(samples,count);voice_leave(v);return n;
}
size_t cyc_apu_voice_state_size(void) {return sizeof(ApuVoiceImage);}
bool cyc_apu_voice_state_get(CycApuVoice *v,void *out,size_t size) {
    if(!out||size!=sizeof(ApuVoiceImage)||!voice_enter(v))return false;
    ApuVoiceImage image;memset(&image,0,sizeof image);
    image.schema=1;image.rate=v->rate;image.mute=audio_mute_mask;image.state=apu;
    apu_output_save(&image.output,sizeof image.output);
    voice_leave(v);memcpy(out,&image,sizeof image);return true;
}
static bool voice_image_valid(CycApuVoice *v,const ApuVoiceImage *s) {
    if(!v||s->schema!=1||s->rate!=v->rate||s->mute>31)return false;
    const HwApu *a=&s->state;
    if(a->put>1||a->five_step>1||a->irq_inhibit>1||a->counter>41566||
       !a->dmc_bits||a->dmc_bits>8||a->dmc_level>127||a->dmc_timer>1022||
       !a->dmc_timer||(a->dmc_timer&1)||a->dmc_rate<2||a->dmc_rate>1022||(a->dmc_rate&1)||
       a->dmc_bytes>4081||a->dmc_addr<0x8000||a->dmc_sample_addr<0xc000||a->dmc_sample_len>4081||
       a->tri_step>31||a->tri_out>15||a->tri_period>2047||a->tri_timer>2047||
       a->noise_lfsr>32767||a->noise_period>4068||a->noise_timer>4068||a->noise_env.decay>15||
       a->oam_dma||a->strobe||a->shift_delay[0]||a->shift_delay[1])return false;
    for(unsigned i=0;i<2;i++)if(a->pulse[i].step>7||a->pulse[i].period>2047||
        a->pulse[i].timer>2047||a->pulse[i].env.decay>15||a->pulse[i].sweep_divider>7)return false;
    if(s->output.enabled!=1||s->output.cycles_per_sample!=cyc_cpu_hz()/v->rate)return false;
    if(!voice_enter(v))return false;
    bool ok=apu_output_load(&s->output,sizeof s->output,false);voice_leave(v);return ok;
}
bool cyc_apu_voice_state_valid(CycApuVoice *v,const void *data,size_t size) {
    if(!data||size!=sizeof(ApuVoiceImage))return false;
    ApuVoiceImage image;memcpy(&image,data,sizeof image);return voice_image_valid(v,&image);
}
bool cyc_apu_voice_state_set(CycApuVoice *v,const void *data,size_t size) {
    if(!data||size!=sizeof(ApuVoiceImage))return false;
    ApuVoiceImage image;memcpy(&image,data,sizeof image);
    if(!voice_image_valid(v,&image)||!voice_enter(v))return false;
    apu=image.state;audio_mute_mask=(uint8_t)image.mute;
    bool ok=apu_output_load(&image.output,sizeof image.output,true);voice_leave(v);return ok;
}
