/* A simulated SFP module on the two I2C pins, see fakesfp.c */
#ifndef FAKESFP_H
#define FAKESFP_H
#include <stdint.h>
extern uint8_t fake_a0[256], fake_a2[256];
extern int fake_present;          /* 0 = nothing plugged in */
extern int fake_sda_low, fake_scl_low;   /* line shorted */
extern int fake_hang;             /* module cut off in a read: holds SDA low for so many clocks */
extern unsigned fake_driven_high; /* must stay 0: both lines are open drain */
extern unsigned fake_reads;       /* bytes read so far */
void fake_module(int copper);
#endif
