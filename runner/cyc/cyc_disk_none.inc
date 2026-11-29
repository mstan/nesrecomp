/* Cartridge-only persistence adapter: disk operations are unavailable. */
static struct { unsigned saves; const char *path; } fds_save;
static const char *fds_default_save_path(const char *image) { return NULL; }
static bool fds_save_open(const char *path, const char *import_ips, const char *export_ips,
                         const uint8_t *image, size_t size, const CycFdsOptions *opt) { return false; }
static bool fds_save_flush(unsigned reason) { return true; }
static void fds_save_powered_on(void) {}
static void fds_save_frame(long frame) {}
void cyc_host_frame_done(long frame) {}
void cyc_host_disk_ejected(void) {}
const char *cyc_host_disk_save_status(void) { return ""; }
