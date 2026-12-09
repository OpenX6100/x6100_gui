#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "../../ports/app_ports.h"

#ifdef __cplusplus
extern "C" {
#endif

int  cat_lan_init(const app_ports_t *ports);
void cat_lan_destruct(void);

// The radio's front PTT key pressed or released (UI thread). Pressed: a modem
// TX keyed from the network is withdrawn, so the operator there takes over,
// and while it is held the network can't key. (The hand microphone's PTT
// goes to the BASE directly and doesn't come here.)
void cat_lan_local_ptt(bool pressed);

#ifdef __cplusplus
}
#endif