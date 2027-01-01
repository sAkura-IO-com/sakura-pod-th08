/**
 * @file power_service.c
 * @brief Hold-awake bookkeeping for the standalone TH08 firmware.
 *
 * In SakuraPod this module also drove screen-off timers and PM locks; the
 * standalone build keeps the screen on for the whole session instead.  The
 * hold flag is still tracked so callers (dm_session) keep their structure.
 */
#include "core/utils/power_service.h"

static bool s_hold_awake = false;

void power_service_set_hold_awake(bool hold)
{
    s_hold_awake = hold;
}

bool power_service_is_hold_awake(void)
{
    return s_hold_awake;
}
