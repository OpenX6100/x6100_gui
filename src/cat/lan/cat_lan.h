#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "../../ports/app_ports.h"

#ifdef __cplusplus
extern "C" {
#endif

int  cat_lan_init(const app_ports_t *ports);
void cat_lan_destruct(void);

// The radio's PTT key was pressed (UI thread): a PTT keyed from the network
// is released, so the operator at the radio can always take over.
void cat_lan_local_ptt(void);

#ifdef __cplusplus
}
#endif