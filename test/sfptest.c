/* src/sfp.c against a simulated module (fakesfp.c) */
#include <stdio.h>
#include <string.h>
#include "sfp.h"
#include "sys.h"
#include "fakesfp.h"

static int bad;
static uint32_t now, us;
void udelay(uint32_t n) { us += n; }

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    bad += !ok;
}

static uint32_t longest;
static void run(int ms)
{
    while (ms--) {
        us = 0;
        sfp_poll(++now);
        if (us > longest)
            longest = us;
    }
}

int main(void)
{
    fake_present = 0;
    sfp_init();
    run(10000);
    check(!sfp.present && !sfp.has_dd && !fake_reads, "empty cage or no cage: nothing shown");
    check(sfp_lines() == 3, "both lines left high");

    fake_module(0);
    fake_present = 1;
    run(3500);
    check(sfp.present && sfp.has_dd, "module found within 3.5 s");
    check(!memcmp(sfp.id, fake_a0, SFP_ID_LEN) && !memcmp(sfp.dd, fake_a2, SFP_DD_LEN), "all bytes right");
    fake_a2[104] = 0; fake_a2[105] = 3;
    run(2200);
    check(sfp.dd[104] == 0 && sfp.dd[105] == 3, "live values follow within 2.2 s");

    fake_present = 0;
    run(400);
    check(!sfp.present || !sfp.has_dd, "values gone 0.4 s after pulling the module");
    run(3000);
    check(!sfp.present && !sfp.has_dd, "module gone");

    fake_module(1);
    fake_present = 1;
    run(3500);
    check(sfp.present && !sfp.has_dd && !memcmp(sfp.id, fake_a0, SFP_ID_LEN), "copper module: identity only");

    fake_module(0);                       /* swapped faster than anyone looks */
    run(5000);
    check(sfp.has_dd && !memcmp(sfp.id, fake_a0, SFP_ID_LEN) && !memcmp(sfp.dd, fake_a2, SFP_DD_LEN), "swapped module");

    fake_hang = 5;                        /* left in the middle of a read */
    run(3000);
    check(sfp.present && sfp.has_dd && !fake_hang, "module holding SDA low is clocked free");

    fake_a0[92] |= 4;
    run(3000);
    check(sfp.present && !sfp.has_dd, "module that needs an address change: identity only");

    fake_sda_low = 1;
    run(3000);
    check(!sfp.present, "SDA shorted to ground: no module");
    fake_sda_low = 0; fake_scl_low = 1;
    run(3000);
    check(!sfp.present, "SCL shorted to ground: no module");
    fake_scl_low = 0;
    fake_a0[92] = 0x68;
    run(5000);
    check(sfp.present && sfp.has_dd, "back after the short");

    memset(fake_a0, 0xFF, sizeof(fake_a0));
    run(5000);
    check(!sfp.present, "empty memory (all FF) is not a module");
    check(!fake_driven_high, "lines never driven high");
    printf("     longest call: %u us of waiting\n", longest);
    check(longest < 4000, "main loop never held up for long");
    return bad != 0;
}
