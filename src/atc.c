/* atc.c - ATC basico. La fraseologia va en ingles (como en la aviacion real
 * y en el simulador original); la interfaz del programa esta en espanol. */
#include "atc.h"
#include "util.h"
#include "wind.h"

void atc_init(Atc *a)
{
    a->apt = NULL; a->mode = 0; a->phase = PH_PARKED; a->rwy = 0;
    a->text[0] = 0; a->pos = a->len = a->hold = 0; a->letter = 'A'; a->new_msg = 0;
    a->rwy_apt = NULL; a->w_deg = a->w_kt = a->w_rwy = 0; a->w_sky = a->w_ceil = a->w_vis = 0; a->w_slot = -1;
}

void atc_say(Atc *a, const char *s)
{
    u_cpy(a->text, s, ATC_TEXT);
    a->len = u_len(a->text);
    a->pos = 0; a->hold = 0; a->new_msg = 1;
}

static s32 dist(s32 dx, s32 dy)
{
    int s = 0;
    while (ABS(dx) > 30000L || ABS(dy) > 30000L) { dx >>= 1; dy >>= 1; s++; }
    return isqrt32((u32)(dx * dx + dy * dy)) << s;
}

static int rwy_num(u16 hdg)
{
    int n = (int)(((s32)hdg * 36 + 32768L) >> 16);
    return n == 0 ? 36 : n;
}

/* viento del aeropuerto (hacia donde sopla, m/s Q16): el del campo de viento en sus coordenadas y a su altitud, no el del avion */
static void apt_wind(const World *w, const Airport *ap, s32 *e, s32 *n)
{
    wind_at(w, w->wind_seed, w->wind_clock, ap->x, ap->y, ap->elev, e, n);
}

/* de donde sopla (grados) y nudos */
static void wind_from(s32 e, s32 n, int *deg, int *kt)
{
    u16 to = iatan2(n, e);
    *deg = (int)(((s32)(u16)(to + 32768U) * 360L) >> 16);
    if (*deg == 0) *deg = 360;
    *kt = (int)(MS2KT(isqrt32((u32)(MULS16(e >> 8, e >> 8) + MULS16(n >> 8, n >> 8))) << 8) >> 16);
}

static int best_runway(const Airport *ap, s32 e, s32 n)
{
    int i, best = 0;
    s16 bd = 32767, d;
    u16 from = (u16)(iatan2(n, e) + 32768U);
    for (i = 0; i < ap->nrwy; i++) {
        d = (s16)(ap->rwy[i].hdg - from);
        if (d < 0) d = (s16)-d;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}

/* pista en uso: la mejor para el viento, pero sin cambiar a cada variacion:
 *  - con la torre en aproximacion, aterrizaje o despegue, no cambia;
 *  - con viento en calma (< 3 kt) se mantiene la actual, o la primera del aeropuerto;
 *  - si no, solo cambia si la actual tiene mas de 5 kt de viento de cola. */
static int choose_runway(const Atc *a, const Airport *ap, s32 e, s32 n)
{
    int cur = a->rwy_apt == ap && a->rwy < ap->nrwy ? a->rwy : -1, wd, wk;
    wind_from(e, n, &wd, &wk);
    if (cur >= 0 && a->mode == 2 && (a->phase == PH_APPROACH || a->phase == PH_LAND || a->phase == PH_TAKEOFF)) return cur;
    if (wk < 3) return cur >= 0 ? cur : 0;
    if (cur >= 0) {
        u16 from = (u16)(iatan2(n, e) + 32768U);
        s16 d = (s16)(ap->rwy[cur].hdg - from);
        if (d < 0) d = (s16)-d;
        if ((int)(-(((s32)wk * fxcos((((s32)d * 45L) >> 13) * FX_DEG)) >> 16)) <= 5) return cur;   /* d en grados (0..180): cola <= 5 kt, se queda */
    }
    return best_runway(ap, e, n);
}

static void add_wind_rwy(char *m, const Airport *ap, int r, s32 e, s32 n)
{
    int wd, wk;
    wind_from(e, n, &wd, &wk);
    u_cat(m, "RUNWAY ", ATC_TEXT);
    u_catn(m, rwy_num(ap->rwy[r].hdg), 2, '0', ATC_TEXT);
    u_cat(m, ", WIND ", ATC_TEXT);
    if (wk < 2) u_cat(m, "CALM", ATC_TEXT);
    else { u_catn(m, wd, 3, '0', ATC_TEXT); u_cat(m, " AT ", ATC_TEXT); u_catn(m, wk, 1, ' ', ATC_TEXT); }
}

/* cielo del aeropuerto tal como lo informa el ATIS: cobertura, techo sobre el aeropuerto en centenas de pies (a multiplos de 500 pies para que
 * la letra no cambie por cada variacion) y visibilidad en km (a multiplos de 2) */
static void apt_sky(const World *w, const Airport *ap, int *sky, int *ceil100, int *vis)
{
    Weather wx;
    s32 ft;
    wx_at(w, w->wind_seed, w->wind_clock, ap->x, ap->y, &wx);
    *sky = wx.cover;
    ft = ((s32)wx.base - ap->elev) * 328L / 100;           /* pies sobre el aeropuerto */
    ft = (ft + 250) / 500 * 500;
    if (ft < 100) ft = 100;
    *ceil100 = wx.cover == WX_SKC ? 0 : (int)(ft / 100);
    *vis = (int)(((wx.vis + 1000L) / 2000L) * 2);
    if (*vis < 2) *vis = 2;
}

static void add_sky(char *m, int sky, int ceil100, int vis)
{
    u_cat(m, "VISIBILITY ", ATC_TEXT); u_catn(m, vis, 1, ' ', ATC_TEXT); u_cat(m, " KM. ", ATC_TEXT);
    if (sky == WX_SKC) { u_cat(m, "SKY CLEAR. ", ATC_TEXT); return; }
    u_cat(m, sky == WX_SCT ? "SCATTERED CLOUDS AT " : "OVERCAST AT ", ATC_TEXT);
    u_catn(m, ceil100 * 100, 1, ' ', ATC_TEXT); u_cat(m, " FT. ", ATC_TEXT);
}

static void build_atis(Atc *a, const World *w, int new_letter)
{
    char m[ATC_TEXT];
    const Airport *ap = a->apt;
    char l[2];
    s32 e, n;
    int r, wd, wk, sky, ceil100, vis;
    apt_wind(w, ap, &e, &n);
    r = choose_runway(a, ap, e, n);
    wind_from(e, n, &wd, &wk);
    apt_sky(w, ap, &sky, &ceil100, &vis);
    if (new_letter) a->letter = a->letter >= 'Z' ? 'A' : (char)(a->letter + 1);
    l[0] = a->letter; l[1] = 0;
    m[0] = 0;
    u_cat(m, ap->name, ATC_TEXT); u_cat(m, " INFORMATION ", ATC_TEXT); u_cat(m, l, ATC_TEXT);
    u_cat(m, ". ", ATC_TEXT);
    add_wind_rwy(m, ap, r, e, n);
    u_cat(m, ". ", ATC_TEXT);
    add_sky(m, sky, ceil100, vis);
    u_cat(m, "ALTIMETER 2992. ", ATC_TEXT);
    u_cat(m, ap->atis_text ? ap->atis_text : "", ATC_TEXT);
    u_cat(m, " ADVISE YOU HAVE ", ATC_TEXT); u_cat(m, l, ATC_TEXT); u_cat(m, ".   ", ATC_TEXT);
    atc_say(a, m);
    a->rwy = r; a->rwy_apt = ap;
    a->w_sky = sky; a->w_ceil = ceil100; a->w_vis = vis;
    a->w_deg = wd; a->w_kt = wk; a->w_rwy = r; a->w_slot = (int)(w->wind_clock / 600UL);
}

void atc_update(Atc *a, World *w, const Flight *f, const Radios *rd, int contact)
{
    int i, mode = 0;
    const Airport *ap = NULL;
    s32 x = f->x >> 8, y = f->y >> 8, d = 0, kt, we = 0, wn = 0;
    char m[ATC_TEXT];

    for (i = 0; i < w->napt; i++) {
        const Airport *p = &w->apt[i];
        s32 dd = dist(p->x - x, p->y - y);
        if (dd > 60000L) continue;
        if (p->atis == rd->com) { ap = p; mode = 1; d = dd; break; }
        if (p->twr == rd->com) { ap = p; mode = 2; d = dd; break; }
    }
    if (ap != a->apt || mode != a->mode) {
        a->apt = ap; a->mode = mode;
        a->text[0] = 0; a->len = a->pos = 0;
        if (mode == 1) build_atis(a, w, 0);
    } else if (mode == 1 && (int)(w->wind_clock / 600UL) != a->w_slot) {
        /* cada 10 minutos el ATIS revisa el viento; si cambia el viento o la pista, informa con una letra nueva */
        s32 e, n; int wd, wk, r, sky, ceil100, vis;
        apt_wind(w, ap, &e, &n);
        apt_sky(w, ap, &sky, &ceil100, &vis);
        wind_from(e, n, &wd, &wk);
        r = choose_runway(a, ap, e, n);
        if (wd != a->w_deg || wk != a->w_kt || r != a->w_rwy || sky != a->w_sky || ceil100 != a->w_ceil || vis != a->w_vis) build_atis(a, w, 1);
        else a->w_slot = (int)(w->wind_clock / 600UL);
    }
    if (!ap) return;
    kt = MS2KT(f->gs) >> 16;

    if (mode == 2) {
        /* eventos automaticos de la torre */
        if (a->phase == PH_TAKEOFF && !f->on_ground && d > 3000) {
            atc_say(a, "CONTACT DEPARTURE. GOOD DAY.");
            a->phase = PH_DEPART;
        } else if (a->phase == PH_LAND && f->on_ground && kt < 25) {
            m[0] = 0; u_cat(m, "WELCOME TO ", ATC_TEXT); u_cat(m, ap->name, ATC_TEXT);
            u_cat(m, ". TAXI TO PARKING.", ATC_TEXT);
            atc_say(a, m);
            a->phase = PH_LANDED;
        } else if (a->phase != PH_LAND && a->phase != PH_LANDED && f->on_ground && kt > 30 &&
                   a->phase != PH_TAKEOFF && d < 4000) {
            atc_say(a, "YOU WERE NOT CLEARED. CONTACT THE TOWER.");
            a->phase = PH_LANDED;
        }
    }
    if (!contact) return;
    if (mode != 2) { atc_say(a, "...NO REPLY ON THIS FREQUENCY."); return; }

    m[0] = 0;
    u_cat(m, ap->name, ATC_TEXT); u_cat(m, " TOWER, ", ATC_TEXT);
    apt_wind(w, ap, &we, &wn);
    a->rwy = choose_runway(a, ap, we, wn); a->rwy_apt = ap;
    if (f->on_ground && kt < 20) {
        add_wind_rwy(m, ap, a->rwy, we, wn);
        u_cat(m, ", CLEARED FOR TAKEOFF.", ATC_TEXT);
        a->phase = PH_TAKEOFF;
    } else if (!f->on_ground && d < 9000) {
        s16 dh = (s16)((u16)fxmul(f->psi, RAD2BAM) - ap->rwy[a->rwy].hdg);
        add_wind_rwy(m, ap, a->rwy, we, wn);
        if (ABS(dh) < 5461) { u_cat(m, ", CLEARED TO LAND.", ATC_TEXT); a->phase = PH_LAND; }
        else { u_cat(m, ", ENTER DOWNWIND, REPORT FINAL.", ATC_TEXT); a->phase = PH_APPROACH; }
    } else if (!f->on_ground && d < 25000L) {
        add_wind_rwy(m, ap, a->rwy, we, wn);
        u_cat(m, ", ALTIMETER 2992, REPORT 5 MILES FINAL.", ATC_TEXT);
        a->phase = PH_APPROACH;
    } else if (!f->on_ground) {
        int hdg = (int)(((s32)iatan2(ap->y - y, ap->x - x) * 360L + 32768L) >> 16);
        if (hdg == 0) hdg = 360;
        u_cat(m, "RADAR CONTACT, SQUAWK ", ATC_TEXT); u_catn(m, rd->squawk, 4, '0', ATC_TEXT);
        u_cat(m, ". FLY HEADING ", ATC_TEXT); u_catn(m, hdg, 3, '0', ATC_TEXT);
        u_cat(m, ", VECTORS TO ", ATC_TEXT); u_cat(m, ap->ident, ATC_TEXT); u_cat(m, ".", ATC_TEXT);
        a->phase = PH_ENROUTE;
    } else {
        u_cat(m, "HOLD SHORT, STOP BEFORE CALLING.", ATC_TEXT);
    }
    atc_say(a, m);
}

void atc_scroll(Atc *a)
{
    if (!a->len) return;
    if (a->pos < a->len) { a->pos++; return; }
    if (++a->hold > 120) {
        if (a->mode == 1) { a->pos = 0; a->hold = 0; }          /* el ATIS se repite */
        else { a->len = a->pos = 0; a->text[0] = 0; }
    }
}

void atc_window(const Atc *a, char *out, int n)
{
    int s = a->pos - n, i;
    if (s < 0) s = 0;
    for (i = 0; i < n; i++) out[i] = (s + i < a->pos) ? a->text[s + i] : ' ';
    out[n] = 0;
}
