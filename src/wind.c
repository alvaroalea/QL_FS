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

/* ------------------------------------------------ nubes y visibilidad */
#define WX_BLOCK_S 21600UL     /* mismo bloque de 6 h que el viento */

u32 wx_hash(u32 seed, int ix, int iy)
{
    return hmix(hmix(seed ^ 0x51ED270BUL ^ ((u32)(ix + 4096) * 0x9E3779B1UL)) ^ ((u32)(iy + 4096) * 0x85EBCA6BUL));
}

/* valores del nodo y bloque: h1 = cobertura (bits 0..7) y visibilidad (8..15), h2 = base (0..15) y grosor (16..23) */
static void wx_node(u32 seed, int ix, int iy, int blk, s32 v[4])
{
    u32 h1 = hmix(hmix(seed ^ 0x7C0DE5A5UL ^ ((u32)(ix + 1) * 0x9E3779B1UL)) ^ ((u32)(iy + 1) * 0x85EBCA6BUL) ^ ((u32)(blk + 1) * 0xC2B2AE35UL));
    u32 h2 = hmix(h1 + 0x6A09E667UL);
    v[0] = (s32)(h1 & 255UL);                       /* cobertura 0..255 */
    v[1] = (s32)((h1 >> 8) & 255UL);                /* visibilidad 0..255 */
    v[2] = (s32)(h2 & 0xFFFFUL);                    /* base 0..65535 */
    v[3] = (s32)((h2 >> 16) & 255UL);               /* grosor 0..255 */
}

void wx_at(const World *w, u32 seed, u32 clock, s32 x, s32 y, Weather *wx)
{
    s32 px = x - w->org_x, py = y - w->org_y, ext_x = (s32)w->ntx << w->tile_log2, ext_y = (s32)w->nty << w->tile_log2;
    s32 fx, fy, fr8, v[4], a[4], b[4], r[4], k, vmax, t, cov, base, thick, vi;
    int ix, iy, b0, b1, q;

    if (px < 0) px = 0; else if (px > ext_x) px = ext_x;
    if (py < 0) py = 0; else if (py > ext_y) py = ext_y;
    ix = (int)(px >> WIND_NODE_LOG2); iy = (int)(py >> WIND_NODE_LOG2);
    fx = (px & ((1L << WIND_NODE_LOG2) - 1)) >> (WIND_NODE_LOG2 - 16);
    fy = (py & ((1L << WIND_NODE_LOG2) - 1)) >> (WIND_NODE_LOG2 - 16);
    clock %= 86400UL;
    b0 = (int)(clock / WX_BLOCK_S); b1 = (b0 + 1) & 3;
    fr8 = (s32)((clock % WX_BLOCK_S) * 256UL / WX_BLOCK_S);
    for (k = 0; k < 4; k++) r[k] = 0;
    /* bilineal en el espacio de los cuatro nodos, cada uno interpolado entre el bloque actual y el siguiente */
    for (q = 0; q < 4; q++) {
        s32 wgt = fxmul((q & 1) ? fx : 65536L - fx, (q & 2) ? fy : 65536L - fy);
        wx_node(seed, ix + (q & 1), iy + (q >> 1), b0, a);
        wx_node(seed, ix + (q & 1), iy + (q >> 1), b1, b);
        for (k = 0; k < 4; k++) { v[k] = a[k] + (((b[k] - a[k]) * fr8) >> 8); r[k] += fxmul(v[k], wgt); }
    }
    cov = r[0];
    vmax = w->vis_km ? (s32)w->vis_km * 1000L : 24000L;
    if (vmax < 4000L) vmax = 4000L;
    t = 65535L - (((65535L - (r[1] << 8)) * (65535L - (r[1] << 8))) >> 16);   /* sesgada hacia la visibilidad alta */
    vi = 3000L + (((vmax - 3000L) >> 4) * (t >> 4) >> 8);                       /* 3 km .. la del escenario */
    base = r[2] * 5000L >> 16;
    thick = 50 + (r[3] * 200L >> 8);
    wx->vis = vi > vmax ? vmax : vi;
    if (cov < 111) { wx->cover = WX_SKC; wx->base = wx->top = 0; return; }
    wx->cover = cov < 146 ? WX_SCT : WX_OVC;
    if (base < 1) base = 1;
    wx->base = (s16)base; wx->top = (s16)(base + thick);
}
