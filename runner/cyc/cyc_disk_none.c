/* Unavailable disk extension for cartridge-only hosts. */
#include <string.h>
#include "cyc_core.h"
#include "hw_fds.h"
#include "cyc_fds_bios.h"
#include "cyc_disk_action.h"
#include "hw_internal.h"

void cyc_fds_default_options(CycFdsOptions *o) { memset(o, 0, sizeof(*o)); o->boot_side = -1; }
bool cyc_is_fds(void) { return false; }
unsigned cyc_fds_side_count(void) { return 0; }
int cyc_fds_side(void) { return -1; }
bool cyc_fds_eject(void) { return false; }
bool cyc_fds_insert(unsigned side) { return false; }
const uint8_t * cyc_fds_side_stream(unsigned side, uint32_t *len) { *len = 0; return NULL; }
const uint8_t * cyc_fds_side_base(unsigned side, uint32_t *len) { *len = 0; return NULL; }
bool cyc_fds_set_side_stream(unsigned side, const uint8_t *bytes, uint32_t len) { return false; }
uint32_t cyc_fds_disk_writes(void) { return 0; }
uint64_t cyc_fds_disk_generation(void) { return 0; }
bool cyc_fds_motor_on(void) { return false; }
bool cyc_fds_writing(void) { return false; }
void cyc_fds_hle_configure(const CycFdsHle *hle) {  }
bool cyc_fds_hle_loading(void) { return false; }
void cyc_fds_hle_status(CycFdsHleStatus *out) { memset(out, 0, sizeof(*out)); }
size_t cyc_fds_audio_state(uint8_t *out) { return 0; }
void fds_power_on(void) {  }
void fds_cpu_write(uint16_t addr, uint8_t value) {  }
bool fds_cpu_read(uint16_t addr, uint8_t *value) { return false; }
void fds_cpu_clock(void) {  }
bool fds_irq(void) { return false; }
bool cyc_fds_load_media(const uint8_t *image, size_t size, const CycFdsOptions *options) { return false; }
/* Replay listens for host disk changes; without a drive none occur. */
void (*cyc_fds_change_hook)(char action, unsigned side);
/* Native intervals: without a RAM Adapter, board 20 is never loaded, so it
 * declines and its counters stay zero. An interval run still clocks the
 * machine's per-cycle work (after_cycle) in order, as the provider does. */
uint64_t fds_native_quiet_cycles, fds_native_event_cycles;
uint64_t fds_native_refusals[FDS_NATIVE_REFUSALS];
const char *fds_native_decline(void) { return "no_disk_system_provider_in_this_build"; }
unsigned fds_native_deadline(void) { return 0; }
void fds_native_run(unsigned cycles, void (*after_cycle)(void))
{
    uint64_t start = hw.cycles;
    for (unsigned i = 0; i < cycles; ++i) {
        hw.cycles = start + i + 1;
        if (after_cycle) after_cycle();
    }
    hw.cycles = start;
}
uint64_t fds_state_hash(uint64_t acc) { return 0; }
void fds_audio_set_profile(CycFdsProfile profile) {  }
void fds_audio_power_on(void) {  }
void fds_audio_write(uint16_t addr, uint8_t value) {  }
bool fds_audio_read(uint16_t addr, uint8_t *value) { return false; }
void fds_audio_clock(void) {  }
double fds_audio_level(void) { return 0; }
void fds_audio_frame_end(void) {  }
void fds_audio_state_dump(void *file) {  }
uint64_t fds_media_hash(uint64_t h) { return 0; }
void fds_state_dump(void *file) {  }
bool fds_drive_eject(unsigned source) { return false; }
bool fds_drive_insert(unsigned side, unsigned source) { return false; }
void fds_hle_power_on(void) {  }
void fds_hle_snoop(uint16_t addr) {  }
void fds_hle_status_read(void) {  }
void fds_hle_data(void) {  }
void fds_hle_transfer(void) {  }
void fds_hle_rewind(void) {  }
void fds_hle_ready(void) {  }
void fds_hle_host_disk_change(void) {  }
void fds_hle_frame_end(void) {  }
uint64_t fds_hle_state_hash(uint64_t acc) { return 0; }
void    * fds_hle_state_ptr(size_t *size) { static unsigned char empty; *size = 0; return &empty; }
size_t fds_media_snapshot_size(void) { return 0; }
void fds_media_snapshot(void *buf) {  }
void fds_media_restore(const void *buf) {  }
size_t fds_media_serialize(uint8_t *buf, size_t cap) { return 0; }
bool fds_media_deserialize(const uint8_t *buf, size_t len, bool apply) { return false; }
uint32_t cyc_fds_bios_expected(const char *path, uint32_t compiled_crc, uint32_t *size) { return 0; }
CycFdsBiosStatus cyc_fds_bios_check(const char *path, uint32_t compiled_crc, bool want_data, CycFdsBiosResult *r) { memset(r, 0, sizeof(*r)); r->status = CYC_FDS_BIOS_MISSING; return CYC_FDS_BIOS_MISSING; }
CycFdsBiosStatus cyc_fds_bios_locate(const CycFdsBiosLookup *in, bool want_data, CycFdsBiosResult *r) { memset(r, 0, sizeof(*r)); r->status = CYC_FDS_BIOS_MISSING; return CYC_FDS_BIOS_MISSING; }
bool cyc_fds_image_file(const char *path) { return false; }
void cyc_disk_action_init(CycDiskAction *a, const CycDiskDrive *drive) { memset(a, 0, sizeof(*a)); a->target = a->last_side = -1; }
CycDiskPress cyc_disk_action_press(CycDiskAction *a, uint64_t now_ms, long frame) { return 0; }
bool cyc_disk_action_frame(CycDiskAction *a, uint64_t now_ms, long frame) { return false; }
CycDiskPress cyc_disk_action_choose(CycDiskAction *a, uint64_t now_ms, long frame, unsigned side) { return 0; }
void cyc_disk_action_cancel(CycDiskAction *a) {  }
bool cyc_disk_action_toast(const CycDiskAction *a, uint64_t now_ms, CycDiskToast *out) { memset(out, 0, sizeof(*out)); return false; }
void cyc_disk_toast_text(const CycDiskToast *t, const char *action, char *title, size_t title_len, char *body,
                         size_t body_len) { if (title_len) title[0] = 0; if (body_len) body[0] = 0; }
void cyc_disk_side_name(char *out, size_t n, int side) { if (n) out[0] = 0; }
