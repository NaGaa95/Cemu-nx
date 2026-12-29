// a file on the sd card that is only left behind if the console froze while
// something was done with usb:hs or a drive for the first time (usb_hs2.h).
// usb drives are off for one start then, or it would freeze at every start.

#include "usb_hs2.h"

#include <stdio.h>

static Mutex g_mutex;
static u32 g_count;

void usbHs2SetGuard(bool active) {
    mutexLock(&g_mutex);
    if (active ? !g_count++ : !--g_count) {
        if (active) {
            FILE* file = fopen(USBHS2_GUARD_FILE, "wb");
            if (file) {
                fclose(file);
            }
        } else {
            remove(USBHS2_GUARD_FILE);
        }
        fsdevCommitDevice("sdmc");
    }
    mutexUnlock(&g_mutex);
}

bool usbHs2TakeGuard(void) {
    return !remove(USBHS2_GUARD_FILE);
}
