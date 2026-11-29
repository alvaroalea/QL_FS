/* view3d.c - motor 3D: horizonte, escenario y avion exterior
 *
 * Coordenadas de vista: X derecha, Y arriba, Z adelante.
 * Para no salirse de 16 bits, cada objeto elige su unidad: 1/8 m << U, con
 * U creciendo con la distancia. La perspectiva X/Z no depende de la unidad.
 */
#include "view3d.h"
#include "stars.h"
#include "wind.h"
#if defined(HOST_DEBUG) || defined(OBJ_DUMP)
#include <stdio.h>
#endif

ViewStats vstats;

#ifdef USE_ASM_XOBJ
void xform_obj3(const s16 *m, const s16 *v, s32 *out, int cnt, int step, int vshift, int U, int rx, int ry, int rz);
void xform_obj3f(const s16 *m, const s16 *v, s32 *out, int cnt, int step, int vshift, int U, int rx, int ry, int rz);   /* vertices a la misma z (ql68k.s) */
int xform_pre(const Camera *c, const Obj *o, s32 dmax, s32 *res);   /* prologo de xform_obj (ql68k.s) */
#endif

#ifdef USE_ASM_3D
int proj_all(const s32 *v, int n, s32 near_z, int fx, int fy, s32 *out, u8 *front);
void proj_pt(const s32 *v, int fx, int fy, s32 *out);
void draw_lights(Surface *s, const s32 *vw, const u8 *idx, int n, int step, int shift, s32 near_z, int fx, int fy, int col, int dbl);
void draw_lrow(Surface *s, const s32 *p0, const s32 *p1, int cnt, int shift, s32 near_z, int fx, int fy, int col, int dbl);
int poly_fast(const u8 *idx, int n, const u8 *front, const s32 *pxy_, s32 *out, int cull);
#else
static void proj_pt(const s32 *v, int fx, int fy, s32 *out);
#endif

#define MAXV   96
#define MAXCLIP 24
#define MAXITEMS 256
#ifndef BEHIND_CULL
#define BEHIND_CULL 1      /* descartar objetos detras de la camara antes de ordenarlos */
#endif
#ifndef LIGHT_U0
#define LIGHT_U0 0         /* a partir de que escala U (cada U dobla la distancia) se reducen las luces: 1 de 2, 1 de 4... */
#endif
#ifndef ROOF_DIST
#define ROOF_DIST 3000     /* a mas de tantos metros, los solidos con version lejana (nvf, nff) se dibujan solo con los techos */
#endif
#ifndef MIN_PX
#define MIN_PX 1           /* radio proyectado minimo (pixeles) para dibujar un solido; 0 = sin descarte */
#endif
#ifndef TINY_PX
#define TINY_PX 1          /* una cara cuya caja proyectada no pasa de TINY_PX pixeles no se pinta; 1 tambien en poly_fast (ql68k.s) */
#endif

static s16 rel[MAXV * 3];
static s32 vw[MAXV * 3];
static s32 near_z;
static int obj_nf;                                    /* caras que se dibujan del objeto actual (nff si se dibuja solo con techos) */
static int obj_u, light_step, light_shift;           /* escala del objeto actual: lejos -> sin contornos */

void attitude_matrix(u16 hdg, s16 pit, s16 bnk, s16 *m)
{
    s32 sh = isin(hdg), ch = icos(hdg);
    s32 sp = isin((u16)pit), cp = icos((u16)pit);
    s32 sb = isin((u16)bnk), cb = icos((u16)bnk);
    s32 r0x = ch, r0y = -sh;                         /* derecha sin alabeo */
    s32 u0x = -((sh * sp) >> 14), u0y = -((ch * sp) >> 14), u0z = cp;
    m[6] = (s16)((sh * cp) >> 14);                   /* adelante */
    m[7] = (s16)((ch * cp) >> 14);
    m[8] = (s16)sp;
    m[0] = (s16)((r0x * cb - u0x * sb) >> 14);       /* derecha */
    m[1] = (s16)((r0y * cb - u0y * sb) >> 14);
    m[2] = (s16)((-u0z * sb) >> 14);
    m[3] = (s16)((u0x * cb + r0x * sb) >> 14);       /* arriba */
    m[4] = (s16)((u0y * cb + r0y * sb) >> 14);
    m[5] = (s16)((u0z * cb) >> 14);
}

void cam_set(Camera *c, s32 x, s32 y, s32 z, u16 hdg, s16 pit, s16 bnk)
{
    c->x = x; c->y = y; c->z = z;
    c->hdg = hdg; c->pit = pit; c->bnk = bnk;
    attitude_matrix(hdg, pit, bnk, c->m);
}

void cam_zoom(Camera *c, int z256)
{
    /* 70 grados de campo horizontal a zoom 1: fx = 240/tan(35) = 343 */
    c->fx = (s16)((343L * z256) >> 8);
    c->fy = (s16)((228L * z256) >> 8);      /* pixel QL 1:1.5 */
}

#ifndef USE_ASM_XFORM
void xform3(const s16 *m, const s16 *in, s32 *out, int n)
{
    s32 x, y, z;
    while (n--) {
        x = in[0]; y = in[1]; z = in[2];
        out[0] = (m[0] * x + m[1] * y + m[2] * z) >> 14;
        out[1] = (m[3] * x + m[4] * y + m[5] * z) >> 14;
        out[2] = (m[6] * x + m[7] * y + m[8] * z) >> 14;
        in += 3; out += 3;
    }
}
#endif

/* ------------------------------------------------ cielo y suelo */
/* a / b truncado hacia cero sin la division de 32 bits de la biblioteca (ql68k.s); aqui la division normal */
#ifdef USE_ASM_3D
s32 sdiv32(s32 a, s32 b);
#else
#define sdiv32(a, b) ((b) ? (a) / (b) : 0)
#endif

/* rellena la fila y en tres tramos segun f(x) = A*(x-cx) + B:
 * f > 0 cielo, -K < f <= 0 bruma (suelo mas alla de la visibilidad), f <= -K suelo */
static void sky_row(Surface *s, int y, s32 A, s32 B, s32 K, Fill fs, Fill fh, Fill fg)
{
    s32 x0 = s->cx0, x1 = s->cx1, xa, xb, t;
    Fill lo, hi;
    if (ABS(A) < 8) {
        gfx_hspan(s, y, (int)x0, (int)x1, B > 0 ? fs : (B > -K ? fh : fg));
        return;
    }
    xa = VIEW_CX + sdiv32(-K - B, A);          /* f = -K */
    xb = VIEW_CX + sdiv32(-B, A);           /* f = 0  */
    if (A > 0) { lo = fg; hi = fs; }      /* f crece con x: suelo, bruma, cielo */
    else { lo = fs; hi = fg; t = xa; xa = xb; xb = t; }
    if (xa > x0) gfx_hspan(s, y, (int)x0, (int)MIN(xa, x1 + 1) - 1, lo);
    if (xb > xa && xb > x0 && xa <= x1)
        gfx_hspan(s, y, (int)MAX(xa, x0), (int)MIN(xb, x1 + 1) - 1, fh);
    if (xb <= x1) gfx_hspan(s, y, (int)MAX(xb, x0), (int)x1, hi);
}

static void view_sunmoon(Surface *s, const Camera *c, s32 A, s32 dB, s32 B0);

void view_sky(Surface *s, const Camera *c)
{
    s32 ux = c->m[2] >> 6, uy = c->m[5] >> 6, uz = c->m[8] >> 6;   /* Q8: sin desbordar con zoom x8 */
    s32 A, B, dB, K, cz = c->z >> 8, h, tq, ff;
    int y;
    Fill fs, fg, fh;

    switch (c->light) {
    case LIGHT_NIGHT: fs = fill_tab[F_BLACK]; fg = fill_tab[F_BLACK]; fh = fs; break;
    case LIGHT_DUSK:  fs = fill_tab[F_SKYDUSK]; fg = fill_tab[F_DKGREEN]; fh = fill_tab[F_DKRED]; break;
    default:          fs = fill_tab[F_WHITE]; fg = fill_tab[F_GREEN]; fh = fill_tab[F_HAZE]; break;
    }
    if (c->cloud_base) {
        if (cz >= c->cloud_base && cz <= c->cloud_top) {   /* dentro de la nube */
            gfx_clear(s, fill_tab[c->light == LIGHT_NIGHT ? F_DKGREY : F_LTGREY]);
            return;
        }
        if (cz < c->cloud_base) fs = fill_tab[c->light == LIGHT_NIGHT ? F_BLACK : F_GREY];
        else fg = fh = fill_tab[c->light == LIGHT_NIGHT ? F_DKGREY : F_LTGREY];
    }
    /* banda de bruma: depresion bajo el horizonte del suelo a la distancia de visibilidad */
    h = MAX(cz - (c->cloud_base && cz > c->cloud_top ? (s32)c->cloud_top : c->ground >> 8), 2);   /* sobre las nubes el horizonte es el de su cima */
    tq = h * 256 / MAX(c->vis, 1000);                  /* tan(depresion) Q8 */
    ff = (s32)c->fx * c->fy;
    K = MIN(tq, 0x7FFFFFFFL / MAX(ff, 1)) * ff;
    A = ux * c->fy;
    dB = uy * c->fx;                                   /* B baja dB por fila: sin multiplicar de 32 bits en cada una */
    B = dB * (VIEW_CY - s->cy0) + uz * ff;
    for (y = s->cy0; y <= s->cy1; y++, B -= dB)
        sky_row(s, y, A, B, K, fs, fh, fg);
    if (c->cloud_base && cz < c->cloud_top) return;    /* bajo las nubes no se ve el cielo */
    if (c->star_lim && c->light != LIGHT_DAY) view_stars(s, c);
    view_sunmoon(s, c, A, dB, uz * ff);                /* despues del cielo y antes de la bruma y el suelo: los tapa el horizonte */
}

/* ------------------------------------------------ cielo: estrellas, sol y luna */
/* Cielo de una noche de mediados de agosto (sol y luna incluidos) a la latitud de la fila de teselas del avion (c->lat; 40,4 grados = Madrid
 * en el escenario iberico). El tiempo sidereo (c->lst) pone el giro del cielo: cada ~24 s de juego se pasan todas las estrellas y los centros de
 * los grupos a coordenadas locales (este, norte, arriba) con xform3 y se apuntan los grupos que estan sobre el horizonte. Cada cuadro solo hay
 * que: un xform3 de los centros de esos grupos (su producto con el "adelante" de la camara dice cuales caen en el campo), un xform3 con la
 * matriz de la camara de las estrellas de esos grupos, y proyectar las que quedan sobre el horizonte (3 grados) y son lo bastante brillantes:
 * un punto de 1 a 4 pixeles. stars.h lo genera tools/mkstars.py.
 * El sol y la luna son dos "estrellas" mas (sky_update, cada ~6 s de juego): en el infinito no cambian de tamano con el zoom y son sprites
 * de 7x5 pixeles. Se pintan tras el cielo y antes de la bruma y el suelo, de modo que el horizonte los va ocultando al ponerse. */
#define STAR_FOV 10400         /* BAM16: 57 grados, semidiagonal del campo mayor (zoom 128) */
#define STAR_HOR 820           /* sen(2,9 grados) Q14 */
#define STAR_CH 24
/* alturas del sol (seno Q14) que cambian la luz */
#define SUN_DUSK  2845         /* sen(10 grados): por debajo, luz roja del crepusculo; en el amanecer es cuando sale el sol */
#define SUN_SET   (-172)       /* sen(-0,6 grados): el sprite (2,5 filas = 0,6 grados con zoom 1) ya queda entero bajo el horizonte: noche */
#define SUN_STAR1 1428         /* sen(5 grados): con el sol mas abajo empiezan a verse las estrellas mas brillantes */
#define SUN_STAR2 (-1143)      /* sen(-4 grados) */
#define SUN_STAR3 (-2280)      /* sen(-8 grados): cielo completo */
/* vectores ecuatoriales Q14 del sol (15 de agosto: ascension recta 9,66 h, declinacion +14,0) y de la luna en cuarto creciente
 * (90 grados al este del sol en la eclíptica: 15,35 h, -18,4) */
static const s16 sun_v[3] = { -13016, 9130, 3958 };
static const s16 moon_v[3] = { -9951, -11942, -5177 };

static s16 sky_S[9];                       /* ecuatorial -> (este, norte, arriba) */
static s16 sky_in[6];                      /* sol y luna ecuatoriales (copia para xform3) */
static s16 sun_e[3], moon_e[3];            /* sol y luna en (este, norte, arriba) */
static u16 sky_lst; static s16 sky_lat;
static int sky_ready;

static s16 star_e[NSTARS * 3];             /* estrellas en (este, norte, arriba) */
static s16 grp_e[NSGROUPS * 3];            /* centros de los grupos que estan sobre el horizonte, en el mismo sistema */
static u8 grp_id[NSGROUPS];                /* ... y de que grupo es cada uno */
static int grp_n;
static int star_ready;
static u16 star_S_lst;
static s16 star_S_lat;

/* matriz del cielo y posicion del sol y la luna; se rehacen si el tiempo sidereo avanza ~0,03 grados (6 s) o cambia la fila de teselas */
static void sky_update(u16 lst, s16 lat)
{
    s32 sl, cl, ls, lc, out[6];
    int i;
    if (sky_ready && lat == sky_lat && ((u16)(lst - sky_lst) < 4 || (u16)(sky_lst - lst) < 4)) return;
    sky_ready = 1; sky_lst = lst; sky_lat = lat;
    sl = isin(lst); cl = icos(lst); ls = isin((u16)lat); lc = icos((u16)lat);
    sky_S[0] = (s16)(-sl); sky_S[1] = (s16)cl; sky_S[2] = 0;                                      /* este */
    sky_S[3] = (s16)(-((ls * cl) >> 14)); sky_S[4] = (s16)(-((ls * sl) >> 14)); sky_S[5] = (s16)lc;  /* norte */
    sky_S[6] = (s16)((lc * cl) >> 14); sky_S[7] = (s16)((lc * sl) >> 14); sky_S[8] = (s16)ls;      /* arriba */
    for (i = 0; i < 3; i++) { sky_in[i] = sun_v[i]; sky_in[3 + i] = moon_v[i]; }
    xform3(sky_S, sky_in, out, 2);
    for (i = 0; i < 3; i++) { sun_e[i] = (s16)out[i]; moon_e[i] = (s16)out[3 + i]; }
}

/* luz del dia por la altura del sol: de dia (sol alto), crepusculo rojo mientras el sol se ve sobre el horizonte (no hay mas luz roja que
 * la del sol visible) y noche en cuanto se oculta, con las estrellas mas brillantes primero. Sale igual al amanecer, al reves */
void sky_light(Camera *c)
{
    s32 s;
    sky_update(c->lst, c->lat);
    s = sun_e[2];
    if (s > SUN_DUSK) { c->light = LIGHT_DAY; c->star_lim = 0; }
    else if (s > SUN_SET) { c->light = LIGHT_DUSK; c->star_lim = (s16)(s > SUN_STAR1 ? 0 : 18); }
    else { c->light = LIGHT_NIGHT; c->star_lim = (s16)(s > SUN_STAR2 ? 27 : (s > SUN_STAR3 ? 40 : 99)); }
}

static void star_setup(u16 lst, s16 lat)
{
    s16 gin[NSGROUPS * 3], gen[NSGROUPS * 3];
    s32 out[3 * STAR_CH];
    int g, i, k, n;
    if (star_ready && lat == star_S_lat && ((u16)(lst - star_S_lst) < 16 || (u16)(star_S_lst - lst) < 16)) return;    /* ~0,1 grados: 24 s */
    star_ready = 1; star_S_lst = lst; star_S_lat = lat;
    sky_update(lst, lat);
    for (k = 0; k < NSTARS; k += STAR_CH) {
        n = MIN(STAR_CH, NSTARS - k);
        xform3(sky_S, star_v + k * 3, out, n);
        for (i = 0; i < n * 3; i++) star_e[k * 3 + i] = (s16)out[i];
    }
    for (g = 0; g < NSGROUPS; g++) { gin[g * 3] = star_grp[g].c[0]; gin[g * 3 + 1] = star_grp[g].c[1]; gin[g * 3 + 2] = star_grp[g].c[2]; }
    xform3(sky_S, gin, out, NSGROUPS);
    for (g = 0; g < NSGROUPS; g++) { gen[g * 3] = (s16)out[g * 3]; gen[g * 3 + 1] = (s16)out[g * 3 + 1]; gen[g * 3 + 2] = (s16)out[g * 3 + 2]; }
    grp_n = 0;
    for (g = 0; g < NSGROUPS; g++) {
        const StarGroup *sg = &star_grp[g];
        if (sg->rad < 16384 && gen[g * 3 + 2] <= -isin(sg->rad)) continue;           /* el grupo entero esta bajo el horizonte */
        grp_id[grp_n] = (u8)g;
        grp_e[grp_n * 3] = gen[g * 3]; grp_e[grp_n * 3 + 1] = gen[g * 3 + 1]; grp_e[grp_n * 3 + 2] = gen[g * 3 + 2];
        grp_n++;
    }
}

void view_stars(Surface *s, const Camera *c)
{
    s16 F[9];
    s32 out[3 * STAR_CH], p[2], lim = c->star_lim;
    u8 take[NSGROUPS];
    int g, i, k, n, st, nn, any = 0, sx, sy, col;
    const StarGroup *sg;

    star_setup(c->lst, c->lat);
    if (!grp_n) return;
    for (i = 0; i < 6; i++) F[i] = 0;
    F[6] = c->m[6]; F[7] = c->m[7]; F[8] = c->m[8];               /* la tercera fila de salida es el producto con "adelante" */
    xform3(F, grp_e, out, grp_n);                                  /* (grp_n <= NSGROUPS <= STAR_CH) */
    for (g = 0; g < grp_n; g++) {
        sg = &star_grp[grp_id[g]];
        take[g] = 0;
        if (sg->mmin > lim && !(lim >= 27 && grp_id[g] == 0)) continue;
        if (out[g * 3 + 2] > icos((u16)(sg->rad + STAR_FOV)) || (u32)sg->rad + STAR_FOV >= 32768U) take[g] = 1, any = 1;
    }
    if (!any) return;
    for (g = 0; g < grp_n; g++) {
        if (!take[g]) continue;
        sg = &star_grp[grp_id[g]];
        for (k = 0; k < sg->n; k += STAR_CH) {
            nn = MIN(STAR_CH, sg->n - k);
            st = sg->first + k;
            xform3(c->m, star_e + st * 3, out, nn);
            for (i = 0; i < nn; i++) {
                n = st + i;
                if (star_m[n] > lim && !((star_f[n] & 2) && lim >= 27)) continue;
                if (star_e[n * 3 + 2] < STAR_HOR || out[i * 3 + 2] < 1500) continue;       /* bajo el horizonte / detras */
                proj_pt(out + i * 3, c->fx, c->fy, p);
                sx = (int)p[0]; sy = (int)p[1];
                if (sx < s->cx0 || sx > s->cx1 || sy < s->cy0 || sy > s->cy1) continue;
                col = (star_f[n] & 1) ? C_RED : C_WHITE;
                if (star_m[n] <= 20) {                                         /* magnitud <= 1: 2x2 */
                    gfx_pixel(s, sx, sy, col); gfx_pixel(s, sx + 1, sy, col);
                    gfx_pixel(s, sx, sy + 1, col); gfx_pixel(s, sx + 1, sy + 1, col);
                } else if (star_m[n] <= 33) {                                  /* hasta 2,3: 2x1 */
                    gfx_pixel(s, sx, sy, col); gfx_pixel(s, sx + 1, sy, col);
                } else gfx_pixel(s, sx, sy, col);
            }
        }
    }
}

/* sprites de 7x5 pixeles (el pixel del QL es 1:1,5: 7 de ancho x 5 de alto es un disco). El disco es 4 i^2 + 9 j^2 <= 44 (3, 5, 7, 5, 3 pixeles).
 * La luna tiene 16 orientaciones (cada 22,5 grados) de la parte iluminada, que mira hacia el sol en la pantalla: a las 16 mascaras, una
 * por orientacion, se les da forma al principio (moon_init) con la misma regla: es iluminado el pixel cuyo producto con la direccion
 * del sol es > 0,5; los de |producto| <= 0,5 (el terminador) van a la mitad, como un tablero. Cada fila de 7 pixeles es un byte (bit 0 = izquierda). */
static u8 moon_disc[5], moon_lit[16][5], moon_trm[16][5];
static int moon_ok;

static void moon_init(void)
{
    int k, i, j;
    s32 ux, uy, d;
    moon_ok = 1;
    for (j = 0; j < 5; j++) {
        moon_disc[j] = 0;
        for (i = 0; i < 7; i++) if (4 * (i - 3) * (i - 3) + 9 * (j - 2) * (j - 2) <= 44) moon_disc[j] |= (u8)(1 << i);
    }
    for (k = 0; k < 16; k++) {
        ux = isin((u16)(k * 4096)); uy = icos((u16)(k * 4096));          /* hacia el sol en la pantalla: x a la derecha, y hacia arriba (BAM desde arriba, horario) */
        for (j = 0; j < 5; j++) {
            moon_lit[k][j] = moon_trm[k][j] = 0;
            for (i = 0; i < 7; i++) {
                if (!(moon_disc[j] & (1 << i))) continue;
                d = 2 * (i - 3) * ux - 3 * (j - 2) * uy;                  /* 2 x (x*ux + 1,5 * (-y) * uy) en Q14 */
                if (d > 16384) moon_lit[k][j] |= (u8)(1 << i);
                else if (d >= -16384) moon_trm[k][j] |= (u8)(1 << i);
            }
        }
    }
}

/* pinta un sprite centrado en (sx, sy): solo los pixeles sobre el horizonte (f = A*(x - cx) + dB*(cy - y) + B0 > 0, como las filas de view_sky).
 * lit/trm/dark son las mascaras de los pixeles iluminados, del terminador y del lado oscuro; col -1 = no se pinta */
static void sky_sprite(Surface *s, int sx, int sy, s32 A, s32 dB, s32 B0, const u8 *lit, const u8 *trm, const u8 *dark, int clit, int cdark)
{
    int i, j, x, y, m, col;
    s32 Bj;
    for (j = 0; j < 5; j++) {
        y = sy + j - 2;
        if (y < s->cy0 || y > s->cy1) continue;
        Bj = dB * (VIEW_CY - y) + B0;
        for (i = 0; i < 7; i++) {
            m = 1 << i;
            x = sx + i - 3;
            if (x < s->cx0 || x > s->cx1) continue;
            if (A * (x - VIEW_CX) + Bj <= 0) continue;                  /* bajo el horizonte */
            if (lit[j] & m) col = clit;
            else if (trm && (trm[j] & m)) col = ((x + y) & 1) ? clit : cdark;
            else if (dark && (dark[j] & m)) col = cdark;
            else continue;
            if (col >= 0) gfx_pixel(s, x, y, col);
        }
    }
}

static int sky_proj(const Camera *c, const s16 *e, s32 *cam, s32 *p)
{
    if (e[2] < -400) return 0;                                           /* bajo el horizonte mas de lo que mide el sprite */
    xform3(c->m, e, cam, 1);
    if (cam[2] < 1500) return 0;                                         /* detras de la camara o casi en el plano */
    proj_pt(cam, c->fx, c->fy, p);
    return p[0] > -2000 && p[0] < 2000 && p[1] > -2000 && p[1] < 2000;
}

static void view_sunmoon(Surface *s, const Camera *c, s32 A, s32 dB, s32 B0)
{
    s32 mc[3], sc[3], pm[2], ps[2], t[3], q[3], pq[2], d;
    int k = 0, night = (c->light == LIGHT_NIGHT);
    if (!moon_ok) moon_init();
    sky_update(c->lst, c->lat);
    if (sky_proj(c, moon_e, mc, pm)) {
        xform3(c->m, sun_e, sc, 1);                                      /* hacia donde mira la parte iluminada: el sol visto desde la luna */
        d = (sc[0] * mc[0] + sc[1] * mc[1] + sc[2] * mc[2]) >> 14;       /* parte de sc a lo largo de la luna */
        t[0] = sc[0] - ((mc[0] * d) >> 14); t[1] = sc[1] - ((mc[1] * d) >> 14); t[2] = sc[2] - ((mc[2] * d) >> 14);
        q[0] = mc[0] + (t[0] >> 2); q[1] = mc[1] + (t[1] >> 2); q[2] = mc[2] + (t[2] >> 2);
        if (q[2] > 256) {
            proj_pt(q, c->fx, c->fy, pq);
            /* BAM desde "arriba" en sentido horario del vector (derecha, arriba) en unidades fisicas (el pixel es 1:1,5) */
            k = ((iatan2((pm[1] - pq[1]) * 3, (pq[0] - pm[0]) * 2) + 2048U) >> 12) & 15;
        }
        sky_sprite(s, (int)pm[0], (int)pm[1], A, dB, B0, moon_lit[k], moon_trm[k], night ? moon_disc : NULL,
                   night ? C_WHITE : C_GREEN, night ? C_BLACK : -1);
    }
    if (sky_proj(c, sun_e, sc, ps)) {
        static const u8 sun_disc[5] = { 0x1C, 0x3E, 0x7F, 0x3E, 0x1C };
        sky_sprite(s, (int)ps[0], (int)ps[1], A, dB, B0, sun_disc, NULL, NULL, c->light == LIGHT_DAY ? C_RED : C_WHITE, -1);
    }
}

/* ------------------------------------------------ proyeccion */
/* sx = VIEW_CX + x*fx/z, sy = VIEW_CY - y*fy/z (z >= 1), division truncada hacia cero. Si x, y o z no caben en 16 bits con signo se
 * desplazan los tres a la vez hasta que quepan (la razon se conserva). En el QL es pj_xy (ql68k.s), que hace exactamente esto con
 * MULS y DIVS (o dos DIVU si el cociente no cabe en 16 bits). */
#ifndef USE_ASM_3D
static void proj_pt(const s32 *v, int fx, int fy, s32 *out)
{
    s32 x = v[0], y = v[1], z = v[2];
    while (z > 32767L || x > 32767L || x < -32768L || y > 32767L || y < -32768L) { x >>= 1; y >>= 1; z >>= 1; }
    if (z == 0) z = 1;
    out[0] = VIEW_CX + (x * fx) / z;
    out[1] = VIEW_CY - (y * fy) / z;
}
#endif

static void project(const Camera *c, s32 x, s32 y, s32 z, s32 *sx, s32 *sy)
{
    s32 v[3], o[2];
    v[0] = x; v[1] = y; v[2] = z;
    proj_pt(v, c->fx, c->fy, o);
    *sx = o[0]; *sy = o[1];
}

/* proyeccion de todos los vertices del objeto, una sola vez (las caras comparten vertices) */
static s32 pxy[MAXV * 2];
static u8 pfront[MAXV];                      /* 1 si el vertice esta delante del plano cercano */
#ifdef USE_ASM_XOBJ
#define FOFF(t, f) ((int)((char *)&((t *)0)->f - (char *)0))
/* xform_pre (ql68k.s) lee estos campos por desplazamiento fijo: si cambian las estructuras, que no compile */
typedef char chk_c_x[(FOFF(Camera, x) == 0 && FOFF(Camera, y) == 4 && FOFF(Camera, z) == 8) ? 1 : -1];
typedef char chk_c_m[(FOFF(Camera, m) == 18 && FOFF(Camera, fx) == 36 && FOFF(Camera, fy) == 38) ? 1 : -1];
typedef char chk_o_t[(FOFF(Obj, type) == 0 && FOFF(Obj, ox) == 4 && FOFF(Obj, oy) == 8) ? 1 : -1];
typedef char chk_o_z[(FOFF(Obj, oz) == 12 && FOFF(Obj, radius) == 14 && FOFF(Obj, vrad) == 16 && OBJ_SOLID == 2 && MIN_PX == 1) ? 1 : -1];
#endif
typedef char chk_view_cx[(VIEW_CX == 256) ? 1 : -1];     /* proj_all (ql68k.s) lleva 256 y 48 escritos */
typedef char chk_view_cy[(VIEW_CY == 48) ? 1 : -1];
typedef char chk_view_w2[(VIEW_W / 2 == 240) ? 1 : -1];  /* xform_obj multiplica por 240 y 48 con desplazamientos */
typedef char chk_view_h2[(VIEW_H / 2 == 48) ? 1 : -1];
#if MIN_PX == 1
#define PXMUL(v) (v)
#else
#define PXMUL(v) ((v) * MIN_PX)
#endif

#ifndef USE_ASM_3D
int proj_all(const s32 *v, int n, s32 near_z, int fx, int fy, s32 *out, u8 *front)
{
    int k, cnt = 0;
    for (k = 0; k < n; k++, v += 3, out += 2) {
        if (v[2] >= near_z) {
            front[k] = 1;
            proj_pt(v, fx, fy, out);
            cnt++;
        } else front[k] = 0;
    }
    return cnt;
}

/* luces: el vertice vw[idx[k] >> shift] de cada `step` indices, un punto (dos si dbl) de color col; en el QL es draw_lights (ql68k.s) */
void draw_lights(Surface *s, const s32 *vw, const u8 *idx, int n, int step, int shift, s32 nz, int fx, int fy, int col, int dbl)
{
    int k;
    s32 o[2];
    for (k = 0; k < n; k += step) {
        const s32 *p = vw + (idx[k] >> shift) * 3;
        if (p[2] < nz) continue;
        proj_pt(p, fx, fy, o);
        gfx_pixel(s, (int)o[0], (int)o[1], col);
        if (dbl) gfx_pixel(s, (int)o[0] + 1, (int)o[1], col);
    }
}

/* fila de cnt luces equiespaciadas entre los vertices transformados p0 y p1 (espacio de camara): se pintan las de indice 0, 2^shift,
 * 2*2^shift... < cnt, interpolando en camara con 12 bits de fraccion (la fila es recta en 3D) y proyectando cada una; en el QL es
 * draw_lrow (ql68k.s), que hace exactamente esto */
void draw_lrow(Surface *s, const s32 *p0, const s32 *p1, int cnt, int shift, s32 nz, int fx, int fy, int col, int dbl)
{
    s32 x, y, z, dx = 0, dy = 0, dz = 0, t[3], o[2];
    int k, n = (cnt + (1 << shift) - 1) >> shift;
    if (p0[2] < nz && p1[2] < nz) return;
    x = (s32)((u32)p0[0] << 12); y = (s32)((u32)p0[1] << 12); z = (s32)((u32)p0[2] << 12);
    if (cnt > 1) {
        dx = sdiv32((s32)((u32)(p1[0] - p0[0]) << 12), cnt - 1);
        dy = sdiv32((s32)((u32)(p1[1] - p0[1]) << 12), cnt - 1);
        dz = sdiv32((s32)((u32)(p1[2] - p0[2]) << 12), cnt - 1);
        dx = (s32)((u32)dx << shift); dy = (s32)((u32)dy << shift); dz = (s32)((u32)dz << shift);
    }
    for (k = 0; k < n; k++) {
        t[2] = z >> 12;
        if (t[2] >= nz) {
            t[0] = x >> 12; t[1] = y >> 12;
            proj_pt(t, fx, fy, o);
            gfx_pixel(s, (int)o[0], (int)o[1], col);
            if (dbl) gfx_pixel(s, (int)o[0] + 1, (int)o[1], col);
        }
        x = (s32)((u32)x + (u32)dx); y = (s32)((u32)y + (u32)dy); z = (s32)((u32)z + (u32)dz);
    }
}
#endif

/* recorta un poligono (n vertices en coordenadas de camara, 3 s32 cada uno, n <= MAXCLIP - 4) contra el plano z = near_z y lo proyecta */
static int clip_poly3(const Camera *c, const s32 *in, int n, s32 *out)
{
    s32 cl[MAXCLIP * 3];
    int i, m = 0, j, ia, ib;
    const s32 *a, *b;
    s32 t;
    for (i = 0; i < n; i++) {
        j = i + 1; if (j == n) j = 0;
        a = in + i * 3; b = in + j * 3;
        ia = a[2] >= near_z; ib = b[2] >= near_z;
        if (ia) { cl[m * 3] = a[0]; cl[m * 3 + 1] = a[1]; cl[m * 3 + 2] = a[2]; m++; }
        if (ia != ib) {
            t = b[2] - a[2];
            cl[m * 3] = lerp_div(a[0], b[0], near_z - a[2], t);
            cl[m * 3 + 1] = lerp_div(a[1], b[1], near_z - a[2], t);
            cl[m * 3 + 2] = near_z;
            m++;
        }
    }
    for (i = 0; i < m; i++) project(c, cl[i * 3], cl[i * 3 + 1], cl[i * 3 + 2], &out[i * 2], &out[i * 2 + 1]);
    return m;
}

/* lo mismo con la cara dada por indices a los vertices transformados vw */
static int clip_project(const Camera *c, const u8 *idx, int n, s32 *out)
{
    s32 in[MAXCLIP * 3];
    int i;
    if (n > MAXCLIP - 4) n = MAXCLIP - 4;
    for (i = 0; i < n; i++) {
        in[i * 3] = vw[idx[i] * 3];
        in[i * 3 + 1] = vw[idx[i] * 3 + 1];
        in[i * 3 + 2] = vw[idx[i] * 3 + 2];
    }
    return clip_poly3(c, in, n, out);
}

void gfx_poly32(Surface *s, int n, const s32 *xy, Fill f);

/* area con signo (para ocultacion de caras traseras): coordenadas reducidas a 11 bits para sumar con MULS de 16 bits */
static s32 area2(const s32 *p, int n)
{
    s32 mx = 0, a = 0, v;
    int i, sh = 0, x0, y0, x1, y1;
    for (i = 0; i < 2 * n; i++) { v = p[i]; if (v < 0) v = -v; if (v > mx) mx = v; }
    while ((mx >> sh) > 2047) sh++;
    x0 = (int)(p[2 * n - 2] >> sh); y0 = (int)(p[2 * n - 1] >> sh);
    for (i = 0; i < n; i++) {
        x1 = (int)(p[2 * i] >> sh); y1 = (int)(p[2 * i + 1] >> sh);
        a += MULS16(x0, y1) - MULS16(x1, y0);
        x0 = x1; y0 = y1;
    }
    return a;
}

/* profundidad media de una cara (suma de z de sus vertices entre n) sin la division de biblioteca para n = 2, 3, 4 */
static s32 face_key(const u8 *f)
{
    s32 t = 0;
    int k, n = f[0];
    for (k = 0; k < n; k++) t += vw[f[2 + k] * 3 + 2];
    switch (n) {
    case 2: return t >> 1;
    case 3: return fxmul(t, 21846L);                       /* t/3 por reciproco */
    case 4: return t >> 2;
    default: return n ? t / n : 0;
    }
}

#ifndef USE_ASM_3D
/* cara con n indices: -1 si algun vertice esta detras del plano (hay que recortar); si no copia las proyecciones a out y, con
 * cull, devuelve 0 para una cara trasera (area >= 0) o de un solo pixel, y 1 para una visible; sin cull devuelve 1 */
int poly_fast(const u8 *idx, int n, const u8 *front, const s32 *pxy_, s32 *out, int cull)
{
    int i, k;
    s32 lx = MDQ_BIG, hx = -MDQ_BIG, ly = MDQ_BIG, hy = -MDQ_BIG, x, y;
    if (n < 3) return -1;
    for (i = 0; i < n; i++) if (!front[idx[i]]) return -1;
    for (i = 0; i < n; i++) {
        k = idx[i];
        x = out[2 * i] = pxy_[2 * k];
        y = out[2 * i + 1] = pxy_[2 * k + 1];
        if (x < lx) lx = x;
        if (x > hx) hx = x;
        if (y < ly) ly = y;
        if (y > hy) hy = y;
    }
    if (hx - lx <= TINY_PX && hy - ly <= TINY_PX) return 0;      /* cara de un pixel: no se pinta */
    if (!cull) return 1;
    return area2(out, n) < 0;
}
#endif

int view_wire;                                /* 1 = solo alambre (sin relleno ni orden de caras): estudio de rendimiento, doc/optimizacion.md, «Planificador por turnos» */

/* rellena y contornea una cara ya proyectada (m vertices en p) */
static void paint_face(Surface *s, int a, const s32 *p, int m)
{
    int i;
    vstats.faces++;
    if (view_wire) {                              /* alambre: el contorno con el color de la cara */
        int col = (a & FA_OUTLINE) ? FA_LCOL(a) : (FA_FILL(a) % 3) + 1;
        for (i = 0; i < m; i++)
            gfx_line(s, p[2 * i], p[2 * i + 1], p[2 * ((i + 1) % m)], p[2 * ((i + 1) % m) + 1], col);
        return;
    }
    if (!(a & FA_NOFILL)) gfx_poly32(s, m, p, fill_tab[FA_FILL(a)]);
    if ((a & FA_NOFILL) || ((a & FA_OUTLINE) && obj_u < 1))
        for (i = 0; i < m; i++)
            gfx_line(s, p[2 * i], p[2 * i + 1], p[2 * ((i + 1) % m)], p[2 * ((i + 1) % m) + 1], FA_LCOL(a));
}

static void draw_poly(Surface *s, const Camera *c, const u8 *f, int cull)
{
    s32 p[MAXCLIP * 2];
    int n = f[0], m, rc;
    rc = n <= MAXCLIP - 4 ? poly_fast(f + 2, n, pfront, pxy, p, cull) : -1;
    if (rc == 0) return;                          /* cara trasera */
    if (rc > 0) m = n;
    else {
        m = clip_project(c, f + 2, n, p);
        if (m < 3) return;
        if (cull && area2(p, m) >= 0) return;
    }
    paint_face(s, f[1], p, m);
}

static void draw_seg(Surface *s, const Camera *c, int i0, int i1, int col)
{
    s32 a[3], b[3], t, x0, y0, x1, y1;
    int k;
    for (k = 0; k < 3; k++) { a[k] = vw[i0 * 3 + k]; b[k] = vw[i1 * 3 + k]; }
    if (a[2] < near_z && b[2] < near_z) return;
    if (a[2] < near_z) {
        t = b[2] - a[2];
        a[0] = lerp_div(a[0], b[0], near_z - a[2], t);
        a[1] = lerp_div(a[1], b[1], near_z - a[2], t);
        a[2] = near_z;
    } else if (b[2] < near_z) {
        t = a[2] - b[2];
        b[0] = lerp_div(b[0], a[0], near_z - b[2], t);
        b[1] = lerp_div(b[1], a[1], near_z - b[2], t);
        b[2] = near_z;
    }
    project(c, a[0], a[1], a[2], &x0, &y0);
    project(c, b[0], b[1], b[2], &x1, &y1);
    vstats.lines++;
    gfx_line(s, x0, y0, x1, y1, col);
}

#ifndef USE_ASM_XOBJ
/* prepara y transforma cnt vertices del objeto (uno de cada `step`): rel = r + ((v << vshift) >> U) y out = m * rel >> 14.
 * En el QL es una sola rutina en ensamblador (xform_obj3, ql68k.s); aqui hace exactamente lo mismo. */
static void xform_obj3(const s16 *m, const s16 *v, s32 *out, int cnt, int step, int vshift, int U, int rx, int ry, int rz)
{
    int j, k = 0;
    for (j = 0; j < cnt; j++, k += step) {
        rel[0] = (s16)(rx + (((s32)v[k * 3] << vshift) >> U));
        rel[1] = (s16)(ry + (((s32)v[k * 3 + 1] << vshift) >> U));
        rel[2] = (s16)(rz + (((s32)v[k * 3 + 2] << vshift) >> U));
        xform3(m, rel, out + j * 3, 1);
    }
}
#endif

/* transforma los vertices de un objeto. Devuelve 0 si no se dibuja. */
#ifdef USE_ASM_XOBJ
#define XFORM_OBJ(o, m, out, cnt, step, U, rx, ry, rz) \
    ((o)->flat ? xform_obj3f(m, (o)->v, out, cnt, step, (o)->vshift, U, rx, ry, rz) : xform_obj3(m, (o)->v, out, cnt, step, (o)->vshift, U, rx, ry, rz))
#else
#define XFORM_OBJ(o, m, out, cnt, step, U, rx, ry, rz) xform_obj3(m, (o)->v, out, cnt, step, (o)->vshift, U, rx, ry, rz)
#endif
#ifndef USE_ASM_XOBJ
/* prologo de xform_obj: 0 si el objeto no se dibuja; si no res = { U, rx, ry, rz }. En el QL es xform_pre (ql68k.s); aqui hace lo mismo. */
static int xform_pre(const Camera *c, const Obj *o, s32 dmax, s32 *res)
{
    s32 dx, dy, dz, d;
    int U = 0;
    s16 rx, ry, rz;
    dx = ((s32)o->ox << 8) - c->x;
    dy = ((s32)o->oy << 8) - c->y;
    dz = ((s32)o->oz << 8) - c->z;
    d = MAX(ABS(dx), ABS(dy)) >> 8;
    if (d - (s32)o->radius > dmax) return 0;
    d = d + o->radius + (ABS(dz) >> 8);
    while (((d << 3) >> U) > 28000L) { U++; if (U > 9) return 0; }
    rx = (s16)(dx >> (5 + U)); ry = (s16)(dy >> (5 + U)); rz = (s16)(dz >> (5 + U));
    /* descarte por esfera envolvente contra la piramide de vision: un solo vertice transformado decide si merece la pena
     * transformar el resto */
    {
        s16 c3[3];
        s32 cv[3], r = ((((s32)o->vrad << 3) + o->vrad) >> U) + 8, z2;       /* radio de vision*9 sin multiplicar */
        c3[0] = rx; c3[1] = ry; c3[2] = rz;
        xform3(c->m, c3, cv, 1);
        z2 = cv[2] + r;
        if (z2 < 0) return 0;
        /* (|x|-r)*fx > (z+r)*240 y (|y|-r)*fy > (z+r)*48 */
        if (((cv[0] < 0 ? -cv[0] : cv[0]) - r) * c->fx > (z2 << 8) - (z2 << 4)) return 0;     /* VIEW_W / 2 = 240 */
        if (((cv[1] < 0 ? -cv[1] : cv[1]) - r) * c->fy > (z2 << 5) + (z2 << 4)) return 0;     /* VIEW_H / 2 = 48 */
        /* solidos menores de un pixel: no se dibujan (el suelo y las lineas son grandes aunque sean finos) */
        if (MIN_PX && o->type == OBJ_SOLID && r * c->fx < PXMUL(cv[2])) return 0;
    }
    res[0] = U; res[1] = rx; res[2] = ry; res[3] = rz;
    return 1;
}
#endif

static int xform_obj(const Camera *c, const Obj *o, s32 dmax)
{
    s32 res[4];
    int U, n = o->nv;
    s16 rx, ry, rz;
    if (n > MAXV) n = MAXV;
    if (!xform_pre(c, o, dmax, res)) return 0;
    U = (int)res[0]; rx = (s16)res[1]; ry = (s16)res[2]; rz = (s16)res[3];
    obj_nf = o->nf;
    if (o->nff) {                                        /* version lejana: solo techos (sus vertices y sus caras van los primeros) */
        s32 dx = o->ox - (c->x >> 8), dy = o->oy - (c->y >> 8);
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        if ((dx > dy ? dx : dy) > ROOF_DIST) { n = o->nvf; obj_nf = o->nff; }
    }
    light_shift = U > LIGHT_U0 ? U - LIGHT_U0 : 0;       /* luces lejanas: 1 de cada 2^light_shift */
    if (o->flags & OF_PAPI) light_shift = 0;             /* PAPI: son 4 luces sueltas, todas se pintan */
    light_step = 1 << light_shift;
    if (o->type == OBJ_LIGHTS && (o->flags & OF_ROWS)) {
        /* filas de luces: se transforman los extremos de cada fila (2 vertices) y las luces se interpolan al dibujar */
        XFORM_OBJ(o, c->m, vw, n, 1, U, rx, ry, rz);
        near_z = MAX(4 >> U, 1);
        obj_u = U;
        vstats.verts += n;
        return n;
    }
    if (o->type == OBJ_LIGHTS) {
        /* solo se transforman las luces que se van a pintar */
        int j = (n + light_step - 1) >> light_shift;
        XFORM_OBJ(o, c->m, vw, j, light_step, U, rx, ry, rz);
        near_z = MAX(4 >> U, 1);
        obj_u = U;
        vstats.verts += j;
        return j;
    }
    XFORM_OBJ(o, c->m, vw, n, 1, U, rx, ry, rz);
    near_z = 4 >> U;
    if (near_z < 1) near_z = 1;
    obj_u = U;
    vstats.verts += n;
    /* proj_all devuelve cuantos vertices estan delante: ninguno = todo detras de la camara */
    return proj_all(vw, n, near_z, c->fx, c->fy, pxy, pfront) != 0;
}

#define SORTF 64
static s32 sbuf[SORTF][16];                  /* proyeccion de cada cara visible (hasta 8 vertices) */

/* caras de un solido concavo (montanas, manzanas): se descartan primero las traseras (la mitad, sin clave ni ordenacion) y
 * solo las visibles se ordenan por profundidad (pintor, de lejos a cerca) */
/* Sobre una capa de nubes OVC (cut_on) la parte de una montana bajo la cima de la capa no se ve: cada cara se descarta si esta toda bajo el plano
 * z = cloud_top, se deja si esta toda encima, y si lo cruza se recorta en coordenadas de camara (la altura es lineal, la interseccion se
 * interpola con los vertices ya transformados). cut_zp8: altura del plano sobre el origen del objeto en 1/8 m. */
static int cut_on;
static s32 cut_zp8;

/* -1: no cruza el plano (toda encima); 0: toda debajo; si cruza, recorta, proyecta en out y devuelve el numero de vertices (>= 3) o 0 */
static int cut_face(const Camera *c, const Obj *o, const u8 *f, s32 *out)
{
    s32 h[8], in[MAXCLIP * 3];
    int n = f[0], i, j, up = 0, m = 0;
    s32 *a, *b;
    if (n > 8) return -1;
    for (i = 0; i < n; i++) {
        h[i] = ((s32)o->v[f[2 + i] * 3 + 2] << o->vshift) - cut_zp8;
        if (h[i] > 0) up++;
    }
    if (up == n) return -1;
    if (up == 0) return 0;
    for (i = 0; i < n; i++) {
        j = i + 1; if (j == n) j = 0;
        a = vw + f[2 + i] * 3; b = vw + f[2 + j] * 3;
        if (h[i] > 0) { in[m * 3] = a[0]; in[m * 3 + 1] = a[1]; in[m * 3 + 2] = a[2]; m++; }
        if ((h[i] > 0) != (h[j] > 0)) {
            s32 t = h[i] - h[j];
            in[m * 3] = lerp_div(a[0], b[0], h[i], t);
            in[m * 3 + 1] = lerp_div(a[1], b[1], h[i], t);
            in[m * 3 + 2] = lerp_div(a[2], b[2], h[i], t);
            m++;
        }
    }
    m = clip_poly3(c, in, m, out);
    if (m < 3 || area2(out, m) >= 0) return 0;               /* trasera o degenerada */
    return m;
}

static void draw_sorted(Surface *s, const Camera *c, const Obj *o)
{
    const u8 *f = o->f, *fp[SORTF];
    s32 key[SORTF];
    int i, j, nf = MIN(obj_nf, SORTF), nv = 0, n, rc, ord[SORTF], fm[SORTF], to;
    for (i = 0; i < nf; i++) {
        n = f[0];
        if (cut_on) {
            rc = cut_face(c, o, f, sbuf[nv]);
            if (rc == 0) { f += 2 + n; continue; }
            if (rc > 0) {                         /* recortada: ya proyectada */
                fp[nv] = f; fm[nv] = rc; key[nv] = face_key(f); ord[nv] = nv; nv++;
                f += 2 + n;
                continue;
            }
        }
        rc = n <= 8 ? poly_fast(f + 2, n, pfront, pxy, sbuf[nv], 1) : -1;
        if (rc != 0) {                            /* 1 = visible, -1 = hay que recortarla */
            fp[nv] = f; fm[nv] = rc > 0 ? n : -1;
            key[nv] = face_key(f);
            ord[nv] = nv;
            nv++;
        }
        f += 2 + n;
    }
    for (i = 1; i < nv; i++) {
        to = ord[i]; j = i - 1;
        while (j >= 0 && key[ord[j]] < key[to]) { ord[j + 1] = ord[j]; j--; }
        ord[j + 1] = to;
    }
    for (i = 0; i < nv; i++) {
        to = ord[i];
        if (fm[to] > 0) paint_face(s, fp[to][1], sbuf[to], fm[to]);
        else draw_poly(s, c, fp[to], 1);
    }
}

static void draw_obj(Surface *s, const Camera *c, const Obj *o)
{
    const u8 *f = o->f;
    int i, k, n, col;
    if (o->type == OBJ_SOLID && (o->flags & OF_SORT) && !view_wire) { draw_sorted(s, c, o); return; }
    for (i = 0; i < obj_nf; i++) {
        n = f[0];
        switch (o->type) {
        case OBJ_GROUND: draw_poly(s, c, f, 0); break;
        case OBJ_SOLID:  draw_poly(s, c, f, 1); break;
        case OBJ_LINES:
            for (k = 0; k + 1 < n; k++) draw_seg(s, c, f[2 + k], f[3 + k], f[1] & 3);
            break;
        case OBJ_LIGHTS:
            /* las luces se guardan en orden: el vertice j-esimo transformado es
             * el (j*light_step)-esimo del objeto (ver xform_obj) */
            if (o->flags & OF_ROWS) {              /* cada cara: [3, color, a, b, n] = fila de n luces del vertice a al b */
                draw_lrow(s, vw + f[2] * 3, vw + f[3] * 3, f[4], light_shift, near_z, c->fx, c->fy, f[1] & 3, obj_u == 0);
            } else
            if (o->flags & OF_PAPI) {
                /* PAPI: la luz i (0 = la mas cercana a la pista) es blanca si el angulo de elevacion del avion sobre la unidad supera
                 * 2,5 / 2,83 / 3,17 / 3,5 grados (tangente x 1000: 44, 49, 55, 61) y roja si no: en senda, dos blancas y dos rojas */
                static const s16 thr[4] = { 44, 49, 55, 61 };
                s32 dx = (s32)o->ox - (c->x >> 8), dy = (s32)o->oy - (c->y >> 8), dz = (c->z >> 8) - o->oz - 1, dist, tn;
                dist = isqrt32((u32)(dx * dx + dy * dy)) + 1;
                tn = dz * 1000 / dist;
                col = tn > thr[i % 4] ? 3 : 1;           /* i = numero de cara; cada PAPI tiene cuatro */
                draw_lights(s, vw, f + 2, n, 1, 0, near_z, c->fx, c->fy, col, obj_u == 0);
            } else
            draw_lights(s, vw, f + 2, n, light_step, light_shift, near_z, c->fx, c->fy, f[1] & 3, obj_u == 0);
            break;
        }
        f += 2 + n;
    }
}

typedef struct { const Obj *o; s32 key; } Item;
static Item items[MAXITEMS];
static int n_items, next_item;            /* lista ordenada del cuadro y primer objeto sin dibujar */

/* Primera mitad de view_world: reune los objetos visibles y los ordena (de lejos a cerca); devuelve el coste estimado de
 * dibujarlos (vertices + caras). Se pueden dibujar en uno o varios cuadros con view_world_step. Los tiles quedan protegidos
 * del desalojo mientras no se vuelva a llamar a world_tiles_near (solo la vista lo hace). */
/* reune en items[] los objetos de una tesela que pueden verse (alcance, luz, nubes, detras de la camara) */
static int gather_tile(const Tile *t, const Camera *c, int ni, s32 cx, s32 cy, s32 dmax)
{
    const Obj *o = t->obj;
    int k, night = c->light == LIGHT_NIGHT, above = c->cloud_base && (c->z >> 8) > c->cloud_top;
    s32 ctop = c->cloud_top, d, dx, dy, cz = c->z >> 8, dm = dmax;
    s16 m6 = c->m[6], m7 = c->m[7], m8 = c->m[8];
    Item *it = &items[ni];
    for (k = t->nobj; k > 0; k--, o++) {
        dx = o->ox - cx; if (dx < 0) dx = -dx;
        dy = o->oy - cy; if (dy < 0) dy = -dy;
        d = dx > dy ? dx : dy;
        if (d > o->reach) continue;                              /* fuera del alcance propio (lod) */
        if (d - (s32)o->radius > dm) continue;                   /* y de la visibilidad */
        if (night) {
            if (o->type != OBJ_LIGHTS && !(o->flags & OF_NIGHT)) continue;
        } else if (o->type == OBJ_LIGHTS && !(o->flags & OF_DAYLIGHT) && c->light == LIGHT_DAY)
            continue;
        if (above && (o->type != OBJ_SOLID || o->ztop < ctop)) continue;      /* sobre las nubes solo se ve lo que asoma por encima */
        /* detras de la camara (con el radio de margen): ni se transforma ni entra en la lista que se ordena */
        if (BEHIND_CULL && (MULS16((o->ox - cx) >> 3, m6) + MULS16((o->oy - cy) >> 3, m7) +
             MULS16((o->oz - cz) >> 3, m8)) >> 14 < -(((s32)o->vrad >> 3) + 16)) continue;
        if (ni >= MAXITEMS) break;
        it->o = o;
        if (o->type == OBJ_GROUND) it->key = 0x40000000L + ((s32)o->radius << 8);
        else if (o->type == OBJ_LINES) it->key = 0x40000000L - 1 - d;
        else it->key = d;
        it++; ni++;
    }
    return ni;
}

static Tile *gtl[TILE_CACHE];                 /* teselas de la vista en curso y estado de la reunion/orden incrementales */
static int g_nt, g_i, g_ni, g_si;
static s32 g_cx, g_cy;

/* Reunion y orden en pasos pequenos (para repartirlos entre varias interrupciones): view_begin_init busca las teselas;
 * view_gather_step reune n teselas mas (1 = terminado); view_sort_step ordena n elementos mas por insercion (-1 mientras queden;
 * al terminar deja la lista lista y devuelve el coste total). */
void view_begin_init(const Camera *c, World *w)
{
    vstats.objs = vstats.faces = vstats.lines = vstats.verts = 0;
    g_cx = c->x >> 8; g_cy = c->y >> 8;
    g_nt = world_tiles_near(w, g_cx, g_cy, c->vis, gtl, TILE_CACHE);
    vstats.tiles = g_nt;
    g_i = 0; g_ni = 0; g_si = 1;
}

int view_gather_step(const Camera *c, int n)
{
    while (n-- > 0 && g_i < g_nt) g_ni = gather_tile(gtl[g_i++], c, g_ni, g_cx, g_cy, c->vis);
    return g_i >= g_nt;
}

s32 view_sort_step(int n)
{
    Item *p, *q;
    const Obj *to;
    s32 tk, total = 0;
    int i;
    /* orden descendente de clave: suelo (por tamano) y luego solidos de lejos a cerca. Insercion estable. Ojo: c68 resuelve la asignacion
     * de una estructura (items[j + 1] = items[j]) con una llamada a la biblioteca de ~400 ciclos; se copian los dos campos a mano.
     * (Probado: tres pasadas por cubetas, exactamente el mismo orden, gasta mas que la insercion con 70-130 objetos: en c68 cada
     * pasada por elemento cuesta ~200 ciclos y la lista llega casi ordenada.) */
    while (n-- > 0 && g_si < g_ni) {
        q = &items[g_si++];
        to = q->o; tk = q->key;
        for (p = q - 1; p >= items && p->key < tk; p--, q--) { q->o = p->o; q->key = p->key; }
        q->o = to; q->key = tk;
    }
    if (g_si < g_ni) return -1;
    n_items = g_ni; next_item = 0;
    for (p = items, i = g_ni; i > 0; i--, p++) total += (s32)p->o->nv + p->o->nf;
    return total;
}

s32 view_world_begin(const Camera *c, World *w)
{
    view_begin_init(c, w);
    view_gather_step(c, g_nt);
    return view_sort_step(g_ni);
}

/* Segunda mitad: dibuja objetos de la lista, en orden, hasta gastar `budget` de coste (siempre al menos uno). Devuelve 1 si ya
 * estan todos. */
int view_world_step(Surface *s, const Camera *c, s32 budget)
{
    s32 dmax = c->vis, spent = 0;
#ifdef OBJ_DUMP
    s32 cx = c->x >> 8, cy = c->y >> 8;
#endif
    while (next_item < n_items) {
        const Obj *o = items[next_item++].o;
        spent += (s32)o->nv + o->nf;
        cut_on = o->type == OBJ_SOLID && c->cloud_base && (c->z >> 8) > c->cloud_top && o->oz < c->cloud_top && o->ztop >= c->cloud_top;
        if (cut_on) cut_zp8 = ((s32)c->cloud_top - o->oz) * 8;
        if (xform_obj(c, o, dmax)) { vstats.objs++;
#ifdef OBJ_DUMP
            printf("OBJ type %d nv %d nf %d radius %d dist %ld lod %d flags %x\n", o->type, o->nv, o->nf, o->radius, (long)(MAX(ABS(o->ox - cx), ABS(o->oy - cy))), o->lod, o->flags);
#endif
            draw_obj(s, c, o); }
        if (spent >= budget) break;
    }
    return next_item >= n_items;
}

void view_world(Surface *s, const Camera *c, World *w)
{
    view_world_begin(c, w);
    view_world_step(s, c, 0x7FFFFFFFL);
}


/* ------------------------------------------------ nubes dispersas */
/* Parches planos (hexagonos irregulares) a una altura de la capa. El suelo se divide en celdas de 4096 m; el hash de cada celda decide si
 * tiene parche (~45%), su centro, su radio (700..1800 m), su altura dentro del grosor de la capa y la forma. Solo se miran las celdas
 * a menos de 3 celdas (12 km) o de la visibilidad, delante de la camara. Se ordenan de lejos a cerca. Coordenadas de camara en unidades
 * de 4 m (caben en 16 bits hasta 131 km). */
#define CL_SHIFT 12
#define CL_RANGE 3
#define CL_MAX   24
static const s8 cl_hex[6][2] = { {64, 0}, {32, 55}, {-32, 55}, {-64, 0}, {-32, -55}, {32, -55} };

typedef struct { s32 dx, dy, dz, r, d; u32 shape; } CPatch;

void view_clouds(Surface *s, const Camera *c, int after)
{
    s32 cx = c->x >> 8, cy = c->y >> 8, cz = c->z >> 8, saved = near_z, dmax = MIN(c->vis, 12000L);
    static CPatch pt[CL_MAX];
    int ord[CL_MAX], n = 0, i, j, k, gx, gy, below;
    u8 idx[6] = { 0, 1, 2, 3, 4, 5 };
    Fill fl;
    if (!c->sct_base || (cz < c->sct_base) == (after != 0) || view_wire) return;
    below = cz < c->sct_base;
    if (c->light == LIGHT_NIGHT) fl = fill_tab[below ? F_DKGREY : F_LTGREY];
    else if (c->light == LIGHT_DUSK) fl = fill_tab[below ? F_SKYDUSK : F_LTGREY];
    else fl = fill_tab[below ? F_LTGREY : F_WHITE];
    gx = (int)(cx >> CL_SHIFT); gy = (int)(cy >> CL_SHIFT);
    for (j = gy - CL_RANGE; j <= gy + CL_RANGE && n < CL_MAX; j++)
        for (i = gx - CL_RANGE; i <= gx + CL_RANGE && n < CL_MAX; i++) {
            u32 h = wx_hash(c->cseed, i, j), h2;
            s32 px, py, r, dx, dy, dz, d, fwd;
            if ((h & 255UL) >= 115) continue;                              /* ~45% de las celdas */
            h2 = wx_hash(c->cseed ^ 0x2545F491UL, i, j);
            px = ((s32)i << CL_SHIFT) + 512 + (s32)(h2 & 2047UL);          /* centro dentro de la celda, con margen */
            py = ((s32)j << CL_SHIFT) + 512 + (s32)((h2 >> 11) & 2047UL);
            r = 700 + (s32)(h2 >> 22) * 1100L / 1024;
            dz = c->sct_base + (s32)(((h >> 26) & 15UL) * (c->sct_top - c->sct_base) / 15) - cz;
            dx = px - cx; dy = py - cy;
            d = MAX(ABS(dx), ABS(dy));
            if (d - r > dmax) continue;
            /* detras de la camara (con el radio de margen): no */
            fwd = (MULS16(dx >> 3, c->m[6]) + MULS16(dy >> 3, c->m[7]) + MULS16(dz >> 3, c->m[8])) >> 14;
            if (fwd < -(r >> 3)) continue;
            pt[n].dx = dx; pt[n].dy = dy; pt[n].dz = dz; pt[n].r = r; pt[n].d = d; pt[n].shape = h >> 8;
            ord[n] = n; n++;
        }
    for (i = 1; i < n; i++) {                                              /* de lejos a cerca */
        int to = ord[i];
        j = i - 1;
        while (j >= 0 && pt[ord[j]].d < pt[to].d) { ord[j + 1] = ord[j]; j--; }
        ord[j + 1] = to;
    }
    near_z = 1;
    for (i = 0; i < n; i++) {
        const CPatch *q = &pt[ord[i]];
        s32 p[MAXCLIP * 2];
        int m;
        for (k = 0; k < 6; k++) {
            s32 rr = q->r * (200 + (s32)((q->shape >> (k * 3)) & 7UL) * 8) >> 8;      /* forma irregular: del 78% al 100% del radio */
            s16 rel[3];
            rel[0] = (s16)((q->dx + (cl_hex[k][0] * rr >> 6)) >> 2);
            rel[1] = (s16)((q->dy + (cl_hex[k][1] * rr >> 6)) >> 2);
            rel[2] = (s16)(q->dz >> 2);
            xform3(c->m, rel, vw + k * 3, 1);
        }
        m = clip_project(c, idx, 6, p);
        if (m >= 3) { vstats.faces++; gfx_poly32(s, m, p, fl); }
    }
    near_z = saved;
}

/* ------------------------------------------------ avion en vista exterior */
void view_model(Surface *s, const Camera *c, const Model *mdl,
                s32 ax, s32 ay, s32 az, const s16 *am, int gear, int props)
{
    s16 C[9], base16[3];
    s32 base[3], key[64];
    int i, j, n, order[64], nf, to;
    const u8 *f, *fp[64];
    s16 *v = mdl->v;
    for (i = 0; i < 3; i++)
        for (j = 0; j < 3; j++)
            C[i * 3 + j] = (s16)((MULS16(c->m[i * 3], am[j * 3]) + MULS16(c->m[i * 3 + 1], am[j * 3 + 1]) +
                                  MULS16(c->m[i * 3 + 2], am[j * 3 + 2])) >> 14);
    base16[0] = (s16)CLAMP((ax - c->x) >> 5, -30000L, 30000L);
    base16[1] = (s16)CLAMP((ay - c->y) >> 5, -30000L, 30000L);
    base16[2] = (s16)CLAMP((az - c->z) >> 5, -30000L, 30000L);
    xform3(c->m, base16, base, 1);
    n = MIN(mdl->nv, MAXV);
    xform3(C, v, vw, n);
    for (i = 0; i < n; i++) { vw[i * 3] += base[0]; vw[i * 3 + 1] += base[1]; vw[i * 3 + 2] += base[2]; }
    near_z = 4;
    /* caras ordenadas por profundidad media (pintor), sin ocultacion; el tren, las palas y los discos se filtran segun el estado */
    f = mdl->f; nf = 0;
    for (i = 0; i < mdl->nf && nf < 64; i++, f += 2 + f[0]) {
        int a = f[1], k = f[0];
        if (k == 2) {
            if (a & MA_GEAR) {
                s32 *t, *r;
                if (gear <= 0) continue;
                t = vw + f[2] * 3; r = vw + f[3] * 3;       /* la rueda sube hacia el anclaje al recoger */
                if (gear < 256) for (j = 0; j < 3; j++) r[j] = t[j] + (((r[j] - t[j]) * gear) >> 8);
            } else if ((a & MA_PROP) && ((props >> ((a & MA_ENG1) ? 1 : 0)) & 1)) continue;
        } else if ((a & FA_NOFILL) && (a & MA_PROP) && !((props >> ((a & MA_ENG1) ? 1 : 0)) & 1)) continue;
        fp[nf] = f; key[nf] = face_key(f); order[nf] = nf; nf++;
    }
    proj_all(vw, n, near_z, c->fx, c->fy, pxy, pfront);
    for (i = 1; i < nf; i++) {
        to = order[i]; j = i - 1;
        while (j >= 0 && key[order[j]] < key[to]) { order[j + 1] = order[j]; j--; }
        order[j + 1] = to;
    }
    for (i = 0; i < nf; i++) {
        f = fp[order[i]];
        if (f[0] == 2) draw_seg(s, c, f[2], f[3], f[1] & 3);
        else draw_poly(s, c, f, 0);
    }
}

#ifdef HOST_DEBUG
#include <stdio.h>
void view_debug(const Camera *c, World *w)
{
    Tile *tl[TILE_CACHE];
    int nt = world_tiles_near(w, c->x >> 8, c->y >> 8, c->vis, tl, TILE_CACHE), i, k, j;
    for (i = 0; i < nt; i++)
        for (k = 0; k < tl[i]->nobj; k++) {
            const Obj *o = &tl[i]->obj[k];
            const u8 *f;
            if (!(o->flags & OF_MOUNTAIN)) continue;
            if (!xform_obj(c, o, c->vis)) continue;
            printf("montana %ld,%ld near %ld\n", (long)o->ox, (long)o->oy, (long)near_z);
            f = o->f;
            for (j = 0; j < o->nf; j++) {
                s32 p[MAXCLIP * 2];
                int m = clip_project(c, f + 2, f[0], p), q;
                printf("  cara %d:", j);
                for (q = 0; q < f[0]; q++) printf(" (%ld,%ld,%ld)", (long)vw[f[2+q]*3], (long)vw[f[2+q]*3+1], (long)vw[f[2+q]*3+2]);
                printf(" ->");
                for (q = 0; q < m; q++) printf(" [%ld,%ld]", (long)p[2*q], (long)p[2*q+1]);
                printf(" area %ld\n", (long)(m >= 3 ? area2(p, m) : 0));
                f += 2 + f[0];
            }
        }
}
#endif
