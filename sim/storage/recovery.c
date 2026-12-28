/* Host-only reproduction using the upstream RAM flash and log implementation. */
#include <assert.h>
#include <stdio.h>
#define FSIZE (8u << 20)
#include "sim.h"

int main(void) {
    for (int bad = 4; bad <= 5; ++bad) {
        memset(fl, 0xff, sizeof fl);
        lp0_log_t log;
        lp0_log_record_t record = {0}, saved;
        assert(!lp0_log_open(&log, &FLASH));
        for (int i = 0; i < 6; ++i) {
            record.time = 1700000000 + i * 60;
            assert(!lp0_log_add(&log, &record));
        }
        for (int i = 0; i < bad; ++i)
            fl[i * LP0_REC + 18] ^= 1;
        assert(!lp0_log_get(&log, 5, &saved) && saved.time == 1700000300);
        assert(!lp0_log_open(&log, &FLASH));
        int before = erases;
        record.time = 1700000360;
        assert(!lp0_log_add(&log, &record));
        int erased = 1;
        for (int i = 5 * LP0_REC; i < 6 * LP0_REC; ++i)
            erased &= fl[i] == 0xff;
        printf("%d damaged CRCs, write offset %u, erases %d, slot 6 %s\n",
               bad, (unsigned)(record.index * LP0_REC), erases - before,
               erased ? "erased" : "retained");
        if (bad == 4) {
            assert(record.index == 6 && erases == before);
            assert(!lp0_log_get(&log, 5, &saved) && saved.time == 1700000300);
        } else {
            assert(record.index == 0 && erases == before + 1 && erased);
        }
    }
}
