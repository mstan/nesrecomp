/* cyc_host_extras_host_free.c - cyc_host_extras() for host-free programs:
 * the machine tests built from NESRECOMP_CYC_SCHEDULER_SOURCES (cyc.cmake),
 * which link the scheduler and hook sites without a game host. They never
 * carry a game's own extras, so this is the one strong definition: no game
 * extras (NULL), the same contract as cyc_host_extras_none.c, without its
 * weak/alternate-name fallback that MinGW does not reliably resolve. */
#include "cyc_host_extras.h"

const CycHostExtras *cyc_host_extras(void) { return NULL; }
