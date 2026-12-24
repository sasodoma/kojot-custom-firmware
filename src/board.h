/*
 * Board selection. The Makefile passes -DBOARD_F29 or -DBOARD_F28; each
 * board header describes pins, clocks, flash layout and RAM budget, and
 * names the chip layer (src/chip/<chip>/) that goes with it.
 */
#ifndef BOARD_H
#define BOARD_H

#if defined(BOARD_F28)
#include "board/f28.h"
#elif defined(BOARD_F29) || defined(HOST_TEST)
#include "board/f29.h"
#else
#error "build with -DBOARD_F29 or -DBOARD_F28 (make BOARD=f29 / make BOARD=f28)"
#endif

#ifdef RAM_BUILD    /* RAM test image: code and data share the 64 KB SRAM */
#define BOARD_FEC_NRX       3
#define BOARD_FEC_NTX       1
#define BOARD_TCP_NCONN     2
#define BOARD_TCP_BUF       1536
#define BOARD_NVLANS        16
#endif

/* RAM trimming knobs: boards with little RAM override these */
#ifndef BOARD_FEC_NRX
#define BOARD_FEC_NRX       6
#endif
#ifndef BOARD_FEC_NTX
#define BOARD_FEC_NTX       2
#endif
#ifndef BOARD_NVLANS
#define BOARD_NVLANS        64
#endif
/* per connection: request body, then response header + body; must hold
 * the settings with every VLAN in use */
#ifndef BOARD_TCP_BUF
#define BOARD_TCP_BUF       4096
#endif
#ifndef BOARD_TCP_NCONN
#define BOARD_TCP_NCONN     6
#endif

#endif
