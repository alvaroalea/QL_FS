/* aircraft.c - cargador del fichero de avion (.acb, binario big-endian generado por tools/acf2acb desde el .acf de texto)
 * Formato: "ACB1" | nombre (24) | ACB_NS enteros de 32 bits (en el orden de AircraftDef) |
 *          nv, nf, ngear, fbytes (16 bits) | nv*3 vertices (16 bits) | fbytes bytes de caras
 * Se lee byte a byte, asi que vale igual en el QL (68000) que en el PC (little-endian). */
#include "aircraft.h"
#include "world.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define ACB_HDR (4 + 24 + 4 * ACB_NS + 8)

static s32 rd32(const u8 **pp)
{
    const u8 *p = *pp;
    *pp = p + 4;
    return (s32)(((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3]);
}

static int rd16(const u8 *p) { return (int)(((unsigned)p[0] << 8) | (unsigned)p[1]); }

void aircraft_free(AircraftDef *a)                      /* libera el modelo (si lo hay): se llama antes de cargar otro avion */
{
    free(a->model.v); free(a->model.f);
    a->model.v = NULL; a->model.f = NULL;
}

int aircraft_load(AircraftDef *a, const char *fname)
{
    u8 h[ACB_HDR];
    const u8 *p = h + 28;
    FILE *fp = fopen(fname, "rb");
    int i, nv, nb;
    u8 *vb;

    if (!fp) return 0;
    if (fread(h, 1, ACB_HDR, fp) != ACB_HDR || memcmp(h, ACB_MAGIC, 4)) { fclose(fp); return 0; }
    memset(a, 0, sizeof(*a));
    memcpy(a->name, h + 4, 23);
    a->eng_type = (int)rd32(&p); a->n_eng = (int)rd32(&p); a->prop_type = (int)rd32(&p); a->retract = (int)rd32(&p);
    a->mass = rd32(&p); a->fuel_max = rd32(&p); a->S = rd32(&p); a->cl0 = rd32(&p); a->cla = rd32(&p);
    a->alpha_stall = rd32(&p); a->cd0 = rd32(&p); a->k_ind = rd32(&p);
    a->dcl_flap = rd32(&p); a->dcd_flap = rd32(&p); a->dalpha_flap = rd32(&p); a->dcd_gear = rd32(&p);
    a->n_flaps = (int)rd32(&p);
    for (i = 0; i < 6; i++) a->flap_deg[i] = (int)rd32(&p);
    a->roll_rate = rd32(&p); a->pitch_auth = rd32(&p); a->vref = rd32(&p); a->steer = rd32(&p);
    a->power = rd32(&p); a->rpm_max = rd32(&p); a->rpm_idle = rd32(&p); a->rpm_static = rd32(&p);
    a->thrust = rd32(&p); a->spool = rd32(&p); a->ff_max = rd32(&p); a->eng_y = rd32(&p);
    a->vs0 = (int)rd32(&p); a->vs1 = (int)rd32(&p); a->vfe = (int)rd32(&p); a->vno = (int)rd32(&p); a->vne = (int)rd32(&p);
    a->max_alt = (int)rd32(&p);
    a->gear_h = rd32(&p); a->pitch_gnd = rd32(&p);
    nv = rd16(p);
    a->model.nv = nv; a->model.nf = rd16(p + 2); a->model.ngear = rd16(p + 4); a->model.fbytes = rd16(p + 6);
    nb = nv * 3;
    a->model.v = (s16 *)malloc((size_t)(nv * 6 + 2));
    a->model.f = (u8 *)malloc((size_t)a->model.fbytes + 2);
    if (!a->mass || !a->model.v || !a->model.f ||
        fread(a->model.v, 2, (size_t)nb, fp) != (size_t)nb ||
        fread(a->model.f, 1, (size_t)a->model.fbytes, fp) != (size_t)a->model.fbytes) { fclose(fp); aircraft_free(a); return 0; }
    fclose(fp);
    vb = (u8 *)a->model.v;                              /* los vertices llegan big-endian: se pasan a s16 en su sitio */
    for (i = 0; i < nb; i++) a->model.v[i] = (s16)rd16(vb + 2 * i);
    return 1;
}
