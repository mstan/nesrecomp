/* Mesen enhanced audio, shared by trusted native game hooks and HD hosts.
 * Ogg streams are decoded on the simulation thread into the machine's
 * output clock. No extra device, fully decoded music copy, or guest CPU runs.
 * The imported pack owns the files. No source audio is included in releases. */
#pragma once
#include <stddef.h>
#include <stdint.h>

void hdpack_audio_reset(void);
int hdpack_audio_define(int music, unsigned album, unsigned track,
                        const char *directory, const char *filename);
int hdpack_audio_available(int music, unsigned album, unsigned track);
int hdpack_audio_current_music(void); /* album*256+track, or -1 */
int hdpack_audio_validate_sources(void);
void hdpack_audio_write(unsigned reg, uint8_t value);
uint8_t hdpack_audio_read(unsigned reg);
/* A pack's own cartridge image drives the registers over the CPU bus: writes at
 * $4100-$4106 and reads at $4100-$4104, or with the pack's option
 * alternateRegisterRange writes at $3002-$3062 and reads at $4018-$4019. A pack
 * without an image leaves them unconnected, as on the console. */
extern int hdpack_audio_connected;
void hdpack_audio_alternate_registers(int alternate);
void hdpack_audio_connect(void);
/* The $4100-$4106 register an access reaches, or 0. */
unsigned hdpack_audio_register(unsigned address, int write);
/* A defined track is stereo, once the sources are validated: worth two channels. */
int hdpack_audio_stereo(void);
/* Adds the voices to `count` frames of one channel or two interleaved ones. */
void hdpack_audio_mix(int16_t *samples, size_t count, unsigned channels, unsigned sample_rate);
int hdpack_audio_active(void); /* a voice is open and would consume samples */
/* Pointer-free, current-build state. Load opens/seeks every staged voice before
 * replacing the current set; an unavailable source leaves playback intact. */
size_t hdpack_audio_state_size(void);
int hdpack_audio_state_save(uint8_t *out, size_t size);
int hdpack_audio_state_validate(const uint8_t *data, size_t size);
int hdpack_audio_state_load(const uint8_t *data, size_t size);
