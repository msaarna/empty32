/* Loop-start decoder states of a coded bank (bank_qx.bin) as the pi32v2 engine lays out
 * la_qx_state_t (116 bytes, the stream pointer at CODE_ADDR + the wave's offset), one per wave
 * (zero for waves without a coded loop), for mkblob.py --qx. Usage: qxsnap BANK CODE_ADDR OUT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bankfile.h"

static void put(uint8_t *b, int at, uint32_t v, int n) { for (int k = 0; k < n; k++) b[at + k] = (uint8_t)(v >> (8 * k)); }

int main(int argc, char **argv)
{
    if (argc < 4) return 2;
    bankfile_t bf;
    if (bankfile_load(&bf, argv[1])) return 1;
    uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 0);
    FILE *f = fopen(argv[3], "wb");
    if (!f) return 1;
    for (uint32_t i = 0; i < bf.bank.n_waves; i++) {
        uint8_t b[116] = {0};
        const la_wave_t *w = &bf.bank.waves[i];
        if (w->codec == LA_CODEC_QOAX && w->loop_len) {
            const la_qx_state_t *s = &bf.qx_loop[i];
            put(b, 0, addr + w->offset, 4);
            put(b, 4, s->bit, 4); put(b, 8, s->i, 4); put(b, 12, s->n, 4); put(b, 16, s->ls, 4);
            put(b, 20, s->att_start, 2); put(b, 22, s->att_len, 2); put(b, 24, s->P, 2);
            b[26] = s->base; b[27] = s->inject; b[28] = s->use3; b[29] = s->g; b[30] = s->sl_left; b[31] = s->nb;
            for (int k = 0; k < 3; k++) b[32 + k] = (uint8_t)s->tq[k];
            for (int k = 0; k < 16; k++) put(b, 36 + 2 * k, (uint16_t)s->dq[k], 2);
            for (int k = 0; k < 4; k++) { put(b, 68 + 4 * k, (uint32_t)s->h[k], 4); put(b, 84 + 4 * k, (uint32_t)s->w[k], 4); put(b, 100 + 4 * k, (uint32_t)s->iw[k], 4); }
        }
        fwrite(b, 1, sizeof b, f);
    }
    fclose(f);
    bankfile_free(&bf);
    return 0;
}
