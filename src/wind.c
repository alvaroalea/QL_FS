/* wind.c - campo de viento determinista.
 *
 * El escenario da, para el suelo y para 5 km, una direccion y una fuerza medias y cuanto pueden oscilar. En cada nodo de una rejilla
 * de 131 km un hash de (semilla, nodo, nivel, bloque de 6 h) da una oscilacion entre -1 y +1 que se multiplica por esas amplitudes.
 * Entre bloques se interpola linealmente (la variacion maxima por hora es 2*amplitud/6), la fuerza y la direccion por separado;
 * despues se pasan a componentes y se promedian los 4 nodos y los 2 niveles segun la posicion y la altitud. No hay estado:
 * la semilla (4 bytes) es lo unico que se guarda en la partida. */
#include "wind.h"

static u32 hmix(u32 h)
{
    h ^= h >> 16; h *= 0x45D9F3BUL;
    h ^= h >> 16; h *= 0x45D9F3BUL;
    h ^= h >> 16;
    return h;
}

u32 wind_seed(u32 n)
{
    return hmix(n * 2654435761UL + 0x1234567UL);
}

/* ruido en -32768..32767 */
static s32 hnoise(u32 seed, int ix, int iy, int lvl, int blk, int k)
{
    u32 h = hmix(seed ^ ((u32)(ix + 1) * 0x9E3779B1UL));
    h = hmix(h ^ ((u32)(iy + 1) * 0x85EBCA6BUL));
    h = hmix(h ^ ((u32)(((lvl * 4 + blk) << 1) + k + 1) * 0xC2B2AE35UL));
    return (s32)(h & 0xFFFFUL) - 32768L;
}

/* fuerza (nudos Q8) y direccion de donde sopla (grados Q8) del nodo, nivel y bloque */
static void node_blk(const World *w, u32 seed, int ix, int iy, int lvl, int blk, s32 *spd, s32 *dir)
{
    const WindLvl *l = &w->wl[lvl];
    s32 s = (s32)l->kt * 256L + ((s32)l->osc_kt * hnoise(seed, ix, iy, lvl, blk, 0) >> 7);
    *spd = s < 0 ? 0 : s;
    *dir = (s32)l->dir * 256L + ((s32)l->osc_dir * hnoise(seed, ix, iy, lvl, blk, 1) >> 7);
}

static s32 lerp(s32 a, s32 b, s32 wq16) { return a + fxmul(b - a, wq16); }

/* viento del nodo (ix, iy) y nivel en el instante dado: componentes hacia donde sopla (m/s Q16) */
static void node_vec(const World *w, u32 seed, int ix, int iy, int lvl, int b0, int b1, s32 fr8, s32 *e, s32 *n)
{
    s32 s0, d0, s1, d1, s, d, rad, ms;
    node_blk(w, seed, ix, iy, lvl, b0, &s0, &d0);
    node_blk(w, seed, ix, iy, lvl, b1, &s1, &d1);
    s = s0 + (((s1 - s0) * fr8) >> 8);
    d = d0 + (((d1 - d0) * fr8) >> 8);
    d %= 360L * 256L; if (d < 0) d += 360L * 256L;
    rad = (d * 1144L) >> 8;                         /* grados Q8 -> rad Q16 */
    ms = fxmul(s << 8, 33715L);                     /* nudos -> m/s */
    *e = -fxmul(ms, fxsin(rad));                    /* d = de donde sopla; el vector va al reves */
    *n = -fxmul(ms, fxcos(rad));
}

void wind_at(const World *w, u32 seed, u32 clock, s32 x, s32 y, s32 z, s32 *we, s32 *wn)
{
    s32 px = x - w->org_x, py = y - w->org_y, ext_x = (s32)w->ntx << w->tile_log2, ext_y = (s32)w->nty << w->tile_log2;
    s32 wx, wy, wz, fr8, e[2], n[2], ae, an, be, bn, ce, cn, de, dn;
    int ix, iy, b0, b1, l, nl;

    if (px < 0) px = 0; else if (px > ext_x) px = ext_x;
    if (py < 0) py = 0; else if (py > ext_y) py = ext_y;
    ix = (int)(px >> WIND_NODE_LOG2); iy = (int)(py >> WIND_NODE_LOG2);
    wx = (px & ((1L << WIND_NODE_LOG2) - 1)) >> (WIND_NODE_LOG2 - 16);
    wy = (py & ((1L << WIND_NODE_LOG2) - 1)) >> (WIND_NODE_LOG2 - 16);
    if (z < 0) z = 0; else if (z > WIND_TOP_M) z = WIND_TOP_M;
    wz = z * 65536L / WIND_TOP_M;
    clock %= 86400UL;
    b0 = (int)(clock / WIND_BLOCK_S); b1 = (b0 + 1) & 3;
    fr8 = (s32)((clock % WIND_BLOCK_S) * 256UL / WIND_BLOCK_S);

    nl = wz ? 2 : 1;                                /* a nivel del suelo no hace falta el de 5 km */
    for (l = 0; l < nl; l++) {
        node_vec(w, seed, ix, iy, l, b0, b1, fr8, &ae, &an);
        node_vec(w, seed, ix + 1, iy, l, b0, b1, fr8, &be, &bn);
        node_vec(w, seed, ix, iy + 1, l, b0, b1, fr8, &ce, &cn);
        node_vec(w, seed, ix + 1, iy + 1, l, b0, b1, fr8, &de, &dn);
        e[l] = lerp(lerp(ae, be, wx), lerp(ce, de, wx), wy);
        n[l] = lerp(lerp(an, bn, wx), lerp(cn, dn, wx), wy);
    }
    if (nl == 1) { *we = e[0]; *wn = n[0]; }
    else { *we = lerp(e[0], e[1], wz); *wn = lerp(n[0], n[1], wz); }
}
