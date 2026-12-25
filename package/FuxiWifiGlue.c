// SPDX-License-Identifier: BSD-2-Clause-Patent
// fuxi glue for the sheng WiFi board code (WifiNet.cpp): sheng's BootUiTraceProbe.c provides these two thread reports, this tree's
// does not. They only feed WifiNet's diagnostics rows: "not found" (non-zero) and an empty CPU report keep those rows quiet.
#include <stdint.h>
int boot_kthread_report(const char *name, char *out, unsigned size) {
    (void)name;
    if (out && size) out[0] = 0;
    return 1;
}
unsigned boot_cpu_kick(char *out, unsigned size) {
    if (out && size) out[0] = 0;
    return 0;
}
