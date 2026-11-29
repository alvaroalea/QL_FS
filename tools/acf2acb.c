/* acf2acb.c - compilador de aviones: texto .acf (CLAVE = valor) -> binario .acb que lee aircraft.c
 *   build/acf2acb data/mono.acf [data/bimotor.acf ...]   ->   data/mono.acb ...
 * El analizador de texto es el que antes estaba en el juego (los numeros decimales se pasan a Q16 sin coma
 * flotante), de modo que el .acb contiene exactamente lo que cargaba el QL. Formato del .acb (todo big-endian):
 *   "ACB1" | nombre (24 bytes) | ACB_NS enteros de 32 bits | nv, nf, ngear, fbytes (16 bits) |
 *   nv*3 vertices (16 bits) | fbytes bytes de caras
 * Los enteros van en el orden de AircraftDef (ver aircraft.c). */
#include "aircraft.h"
#include "world.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define MDL_MAXV 96
#define MDL_MAXF 1024

static const char *skipws(const char *p) { while (*p == ' ' || *p == '\t') p++; return p; }

/* lee un numero decimal "-12.345" -> Q16; avanza *pp */
static s32 parse_q16(const char **pp)
{
    const char *p = skipws(*pp);
    int neg = 0, nd = 0;
    s32 ip = 0, fp = 0, div = 1;
    if (*p == '-') { neg = 1; p++; } else if (*p == '+') p++;
    while (*p >= '0' && *p <= '9') { ip = ip * 10 + (*p - '0'); p++; }
    if (*p == '.') {
        p++;
        while (*p >= '0' && *p <= '9') {
            if (nd < 4) { fp = fp * 10 + (*p - '0'); div *= 10; nd++; }
            p++;
        }
    }
    p = skipws(p);
    if (*p == ',') p++;
    *pp = p;
    ip = (ip << 16) + (fp << 16) / div;
    return neg ? -ip : ip;
}

static int parse_int(const char **pp) { return (int)(parse_q16(pp) >> 16); }

static s32 deg2rad(s32 dq16) { return fxmul(dq16, FX_DEG); }

static int acf_parse(AircraftDef *a, const char *fname)
{
    FILE *fp = fopen(fname, "r");
    char line[160], key[24], *e;
    const char *p;
    int i, n;
    static s16 mv[MDL_MAXV * 3];
    static u8 mf[MDL_MAXF + 64];
    static u8 mg[96];                       /* discos de las helices (octogonos): van tras las demas caras */
    int nv = 0, nfb = 0, nf = 0, ngb = 0, ng = 0, nd = 0;

    if (!fp) return 0;
    memset(a, 0, sizeof(*a));
    a->n_eng = 1; a->n_flaps = 1; a->vref = FXI(50); a->roll_rate = FXF(3, 2);
    a->pitch_auth = deg2rad(FXI(12)); a->steer = FXF(1, 2); a->gear_h = FXF(3, 2);
    a->spool = FXF(1, 5); a->rpm_static = FXI(2300);
    while (fgets(line, sizeof(line), fp)) {
        e = strchr(line, ';'); if (e) *e = 0;
        p = skipws(line);
        for (i = 0; i < 23 && ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || *p == '_' || (*p >= '0' && *p <= '9')); i++)
            key[i] = *p++;
        key[i] = 0;
        if (!i) continue;
        p = skipws(p);
        if (*p != '=') continue;
        p = skipws(p + 1);
        if (!strcmp(key, "NOMBRE")) {
            for (i = 0; i < 23 && p[i] && p[i] != '\n' && p[i] != '\r'; i++) a->name[i] = p[i];
            a->name[i] = 0;
            while (i > 0 && a->name[i - 1] == ' ') a->name[--i] = 0;
        } else if (!strcmp(key, "MOTOR")) {
            if (!strncmp(p, "PISTON", 6)) a->eng_type = ENG_PISTON;
            else if (!strncmp(p, "REACTOR", 7)) a->eng_type = ENG_JET;
            else a->eng_type = ENG_NONE;
        } else if (!strcmp(key, "HELICE")) a->prop_type = !strncmp(p, "VARIABLE", 8) ? PROP_CS : PROP_FIXED;
        else if (!strcmp(key, "TREN")) a->retract = !strncmp(p, "RETRACTIL", 9);
        else if (!strcmp(key, "MOTORES")) a->n_eng = parse_int(&p);
        else if (!strcmp(key, "MASA")) a->mass = parse_int(&p);
        else if (!strcmp(key, "COMBUSTIBLE")) a->fuel_max = parse_q16(&p);
        else if (!strcmp(key, "SUPERFICIE")) a->S = parse_q16(&p);
        else if (!strcmp(key, "CL0")) a->cl0 = parse_q16(&p);
        else if (!strcmp(key, "CLA")) a->cla = parse_q16(&p);
        else if (!strcmp(key, "ALFA_PERDIDA")) a->alpha_stall = deg2rad(parse_q16(&p));
        else if (!strcmp(key, "CD0")) a->cd0 = parse_q16(&p);
        else if (!strcmp(key, "K")) a->k_ind = parse_q16(&p);
        else if (!strcmp(key, "DCL_FLAP")) a->dcl_flap = parse_q16(&p);
        else if (!strcmp(key, "DCD_FLAP")) a->dcd_flap = parse_q16(&p);
        else if (!strcmp(key, "DALFA_FLAP")) a->dalpha_flap = deg2rad(parse_q16(&p));
        else if (!strcmp(key, "DCD_TREN")) a->dcd_gear = parse_q16(&p);
        else if (!strcmp(key, "FLAPS")) {
            n = 0;
            while (*p && *p != '\n' && n < 6) { a->flap_deg[n++] = parse_int(&p); p = skipws(p); }
            a->n_flaps = n ? n : 1;
        }
        else if (!strcmp(key, "ALABEO")) a->roll_rate = deg2rad(parse_q16(&p));
        else if (!strcmp(key, "PROFUNDIDAD")) a->pitch_auth = deg2rad(parse_q16(&p));
        else if (!strcmp(key, "VREF")) a->vref = parse_q16(&p);
        else if (!strcmp(key, "DIRECCION")) a->steer = parse_q16(&p);
        else if (!strcmp(key, "POTENCIA")) a->power = parse_q16(&p);
        else if (!strcmp(key, "RPM_MAX")) a->rpm_max = parse_q16(&p);
        else if (!strcmp(key, "RPM_RALENTI")) a->rpm_idle = parse_q16(&p);
        else if (!strcmp(key, "RPM_ESTATICA")) a->rpm_static = parse_q16(&p);
        else if (!strcmp(key, "EMPUJE")) a->thrust = parse_q16(&p);
        else if (!strcmp(key, "ACELERACION_N1")) a->spool = parse_q16(&p);
        else if (!strcmp(key, "CONSUMO")) a->ff_max = parse_q16(&p);
        else if (!strcmp(key, "BRAZO_MOTOR")) a->eng_y = parse_q16(&p);
        else if (!strcmp(key, "VS0")) a->vs0 = parse_int(&p);
        else if (!strcmp(key, "VS1")) a->vs1 = parse_int(&p);
        else if (!strcmp(key, "VFE")) a->vfe = parse_int(&p);
        else if (!strcmp(key, "VNO")) a->vno = parse_int(&p);
        else if (!strcmp(key, "VNE")) a->vne = parse_int(&p);
        else if (!strcmp(key, "TECHO")) a->max_alt = parse_int(&p);
        else if (!strcmp(key, "ALTURA_OJO")) a->gear_h = parse_q16(&p);
        else if (!strcmp(key, "ACTITUD_SUELO")) a->pitch_gnd = deg2rad(parse_q16(&p));
        else if (!strcmp(key, "V") && nv < MDL_MAXV) {
            /* vertice del modelo exterior, en metros -> 1/8 m */
            for (i = 0; i < 3; i++) mv[nv * 3 + i] = (s16)(parse_q16(&p) >> 13);
            nv++;
        } else if (!strcmp(key, "H") && nv + 8 <= MDL_MAXV && ngb + 10 <= (int)sizeof(mg) && nfb < MDL_MAXF - 24) {
            /* H = motor, i0, i1   pala de la helice: segmento que se ve con el motor parado; con el motor en marcha se
             * dibuja en su lugar el disco, un octogono en el plano x-y centrado en la pala y de su mismo radio */
            static const int oc[8][2] = {{64, 0}, {45, 45}, {0, 64}, {-45, 45}, {-64, 0}, {-45, -45}, {0, -64}, {45, -45}};
            int eng = parse_int(&p), i0, i1, cx, cy, cz, ux, uy;
            p = skipws(p); i0 = parse_int(&p); p = skipws(p); i1 = parse_int(&p);
            if (i0 < 0 || i1 < 0 || i0 >= nv || i1 >= nv) continue;
            cx = (mv[i0 * 3] + mv[i1 * 3]) / 2; cy = (mv[i0 * 3 + 1] + mv[i1 * 3 + 1]) / 2; cz = (mv[i0 * 3 + 2] + mv[i1 * 3 + 2]) / 2;
            ux = (mv[i1 * 3] - mv[i0 * 3]) / 2; uy = (mv[i1 * 3 + 1] - mv[i0 * 3 + 1]) / 2;
            mf[nfb++] = 2; mf[nfb++] = (u8)(MA_PROP | ((eng & 1) ? MA_ENG1 : 0)); mf[nfb++] = (u8)i0; mf[nfb++] = (u8)i1;
            nf++;
            mg[ngb++] = 8; mg[ngb++] = (u8)(FA_NOFILL | FA_OUTLINE | MA_PROP | ((eng & 1) ? MA_ENG1 : 0));
            for (i = 0; i < 8; i++) {                   /* radio u en la direccion de la pala y v = u girado 90 grados */
                mv[nv * 3] = (s16)(cx + (ux * oc[i][0] - uy * oc[i][1]) / 64);
                mv[nv * 3 + 1] = (s16)(cy + (uy * oc[i][0] + ux * oc[i][1]) / 64);
                mv[nv * 3 + 2] = (s16)cz;
                mg[ngb++] = (u8)nv++;
            }
            nd++;
        } else if ((!strcmp(key, "F") || !strcmp(key, "L") || !strcmp(key, "T")) && nfb < MDL_MAXF - 24) {
            /* F = relleno, contorno, i0, i1, ...   (-1 = ninguno)
             * L = color, i0, i1                    (segmento)
             * T = color, i0, i1                    (pata del tren: i0 = anclaje, i1 = rueda; se recoge con el tren) */
            int fill, lc, idx[20], k = 0, attr;
            if (key[0] == 'F') { fill = parse_int(&p); lc = parse_int(&p); }
            else { fill = -1; lc = parse_int(&p); }
            p = skipws(p);
            while (*p && *p != '\n' && *p != '\r' && k < 20) { idx[k++] = parse_int(&p); p = skipws(p); }
            if (k < 2) continue;
            attr = (fill < 0 ? FA_NOFILL : (fill & 15)) | (lc >= 0 ? (FA_OUTLINE | ((lc & 3) << 4)) : 0);
            if (key[0] != 'F') attr = lc & 3;
            if (key[0] == 'T') { if (k != 2) continue; attr |= MA_GEAR; ng++; }
            mf[nfb++] = (u8)k; mf[nfb++] = (u8)attr;
            for (i = 0; i < k; i++) mf[nfb++] = (u8)idx[i];
            nf++;
        }
    }
    fclose(fp);
    if (!a->mass) return 0;
    memcpy(mf + nfb, mg, (size_t)ngb);              /* discos de helice al final */
    nfb += ngb;
    a->model.nv = nv; a->model.nf = nf + nd; a->model.ngear = ng; a->model.fbytes = nfb;
    a->model.v = (s16 *)malloc((size_t)(nv * 6 + 2));
    a->model.f = (u8 *)malloc((size_t)nfb + 2);
    if (!a->model.v || !a->model.f) return 0;
    memcpy(a->model.v, mv, (size_t)(nv * 6));
    memcpy(a->model.f, mf, (size_t)nfb);
    if (!a->rpm_max) a->rpm_max = FXI(2700);
    if (!a->rpm_idle) a->rpm_idle = FXI(700);
    return 1;
}

static void w16(FILE *fp, long v) { fputc((int)((v >> 8) & 255), fp); fputc((int)(v & 255), fp); }
static void w32(FILE *fp, long v) { w16(fp, (v >> 16) & 0xFFFFL); w16(fp, v & 0xFFFFL); }

static int acb_write(const AircraftDef *a, const char *out)
{
    FILE *fp;
    int i, nb = a->model.nv * 3;
    long ns = 0;
    char nm[24];
    if (a->model.nv > 255 || a->model.nf > 255 || a->model.fbytes > 65535) return 0;
    fp = fopen(out, "wb");
    if (!fp) return 0;
    fwrite(ACB_MAGIC, 1, 4, fp);
    memset(nm, 0, sizeof nm); strncpy(nm, a->name, 23); fwrite(nm, 1, 24, fp);
#define W(x) (w32(fp, (long)(x)), ns++)
    W(a->eng_type); W(a->n_eng); W(a->prop_type); W(a->retract);
    W(a->mass); W(a->fuel_max); W(a->S); W(a->cl0); W(a->cla); W(a->alpha_stall); W(a->cd0); W(a->k_ind);
    W(a->dcl_flap); W(a->dcd_flap); W(a->dalpha_flap); W(a->dcd_gear);
    W(a->n_flaps); for (i = 0; i < 6; i++) W(a->flap_deg[i]);
    W(a->roll_rate); W(a->pitch_auth); W(a->vref); W(a->steer);
    W(a->power); W(a->rpm_max); W(a->rpm_idle); W(a->rpm_static); W(a->thrust); W(a->spool); W(a->ff_max); W(a->eng_y);
    W(a->vs0); W(a->vs1); W(a->vfe); W(a->vno); W(a->vne); W(a->max_alt);
    W(a->gear_h); W(a->pitch_gnd);
#undef W
    if (ns != ACB_NS) { fclose(fp); return 0; }
    w16(fp, a->model.nv); w16(fp, a->model.nf); w16(fp, a->model.ngear); w16(fp, a->model.fbytes);
    for (i = 0; i < nb; i++) w16(fp, a->model.v[i]);
    fwrite(a->model.f, 1, (size_t)a->model.fbytes, fp);
    return fclose(fp) == 0;
}

int main(int argc, char **argv)
{
    static AircraftDef ac;
    char out[256];
    int i, n, bad = 0;
    for (i = 1; i < argc; i++) {
        n = (int)strlen(argv[i]);
        if (n < 4 || strcmp(argv[i] + n - 4, ".acf") || n > 250 || !acf_parse(&ac, argv[i])) {
            fprintf(stderr, "acf2acb: no se puede leer %s\n", argv[i]); bad = 1; continue;
        }
        strcpy(out, argv[i]); strcpy(out + n - 4, ".acb");
        if (!acb_write(&ac, out)) { fprintf(stderr, "acf2acb: no se puede escribir %s\n", out); bad = 1; continue; }
        printf("%s -> %s (%d vertices, %d caras)\n", argv[i], out, ac.model.nv, ac.model.nf);
    }
    return bad;
}
