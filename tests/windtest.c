/* windtest.c - el campo de viento: limites de variacion por hora y por 10 minutos, continuidad espacial y diferencias entre semillas.
 * Uso: windtest [escenario.scn]  (por omision build/iberia.scn). Sale con 1 si algun limite se incumple. */
#include "world.h"
#include "wind.h"
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

static void polar(s32 e, s32 n, double *kt, double *from)
{
    double ee = e / 65536.0, nn = n / 65536.0;
    *kt = sqrt(ee * ee + nn * nn) / 0.514444;
    *from = fmod(atan2(-ee, -nn) * 180.0 / 3.14159265 + 360.0, 360.0);
}

static double adiff(double a, double b) { double d = fmod(fabs(a - b), 360.0); return d > 180.0 ? 360.0 - d : d; }

int main(int argc, char **argv)
{
    World w;
    u32 seed;
    int bad = 0, s;
    double maxdk = 0, maxdd = 0, maxdk10 = 0, maxdd10 = 0, maxdk_sp = 0, maxdd_sp = 0;
    s32 e, n, e0, n0;
    double k, d, k0, d0;
    u32 t;

    if (!world_open(&w, argc > 1 ? argv[1] : "build/iberia.scn")) { printf("no abre el escenario\n"); return 1; }
    printf("viento suelo: de %d, %d kt +-%d kt +-%d grados;  5 km: de %d, %d kt +-%d kt +-%d grados\n",
           w.wl[0].dir, w.wl[0].kt, w.wl[0].osc_kt, w.wl[0].osc_dir, w.wl[1].dir, w.wl[1].kt, w.wl[1].osc_kt, w.wl[1].osc_dir);
    for (s = 0; s < 50; s++) {
        int lvl;
        seed = wind_seed((u32)s * 7919u + 1u);
        for (lvl = 0; lvl < 2; lvl++) {
            s32 z = lvl ? 5000 : 0, x = w.org_x + 700000L, y = w.org_y + 500000L;
            wind_at(&w, seed, 0, x, y, z, &e0, &n0); polar(e0, n0, &k0, &d0);
            for (t = 600; t <= 86400UL + 600; t += 600) {            /* cada 10 min, con el cambio de dia incluido */
                wind_at(&w, seed, t % 86400UL, x, y, z, &e, &n); polar(e, n, &k, &d);
                if (fabs(k - k0) > maxdk10) maxdk10 = fabs(k - k0);
                if (k > 3 && k0 > 3 && adiff(d, d0) > maxdd10) maxdd10 = adiff(d, d0);
                e0 = e; n0 = n; k0 = k; d0 = d;
            }
            wind_at(&w, seed, 0, x, y, z, &e0, &n0); polar(e0, n0, &k0, &d0);
            for (t = 3600; t <= 86400UL + 3600; t += 3600) {         /* por hora */
                wind_at(&w, seed, t % 86400UL, x, y, z, &e, &n); polar(e, n, &k, &d);
                if (fabs(k - k0) > maxdk) maxdk = fabs(k - k0);
                if (k > 3 && k0 > 3 && adiff(d, d0) > maxdd) maxdd = adiff(d, d0);
                k0 = k; d0 = d;
            }
            /* en el espacio: 5 km a 250 kt cada 20 s */
            wind_at(&w, seed, 30000, w.org_x + 100000L, y, z, &e0, &n0); polar(e0, n0, &k0, &d0);
            for (x = w.org_x + 100000L; x < w.org_x + 900000L; x += 5000) {
                wind_at(&w, seed, 30000, x, y, z, &e, &n); polar(e, n, &k, &d);
                if (fabs(k - k0) > maxdk_sp) maxdk_sp = fabs(k - k0);
                if (k > 3 && k0 > 3 && adiff(d, d0) > maxdd_sp) maxdd_sp = adiff(d, d0);
                k0 = k; d0 = d;
            }
        }
    }
    printf("maximo por hora:        %.1f kt, %.1f grados\n", maxdk, maxdd);
    printf("maximo en 10 minutos:   %.1f kt, %.1f grados\n", maxdk10, maxdd10);
    printf("maximo cada 5 km:       %.1f kt, %.1f grados\n", maxdk_sp, maxdd_sp);
    if (maxdk > 7.0 || maxdd > 32.0 || maxdk10 > 1.2 || maxdd10 > 5.5) { printf("FALLO: variacion temporal demasiado grande\n"); bad = 1; }
    {   /* semillas distintas: viento distinto en Madrid; misma semilla: igual */
        int diff = 0;
        s32 xm = 6291L, ym = 26359L;
        u32 s1 = wind_seed(1), s2 = wind_seed(2);
        wind_at(&w, s1, 43200, xm, ym, 610, &e, &n); wind_at(&w, s1, 43200, xm, ym, 610, &e0, &n0);
        if (e != e0 || n != n0) { printf("FALLO: no es determinista\n"); bad = 1; }
        for (s = 0; s < 20; s++) {
            wind_at(&w, wind_seed((u32)s), 43200, xm, ym, 610, &e, &n); polar(e, n, &k, &d);
            if (s < 8) printf("  semilla %d: Madrid a las 12:00 de %03.0f a %.0f kt\n", s, d, k);
            wind_at(&w, wind_seed((u32)s + 100), 43200, xm, ym, 610, &e0, &n0);
            if (e != e0 || n != n0) diff++;
        }
        printf("semillas distintas dan viento distinto: %d de 20\n", diff);
        if (diff < 18 || s1 == s2) bad = 1;
    }
    return bad;
}
