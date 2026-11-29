/* wind.h - viento: campo en funcion de la posicion, la altitud y la hora (sin estado) */
#ifndef WIND_H
#define WIND_H
#include "qfs.h"
#include "world.h"

#define WIND_NODE_LOG2 17      /* separacion de los nodos de la rejilla: 131072 m (8 teselas de 16 km) */
#define WIND_BLOCK_S   21600UL /* un bloque de tiempo: 6 h (cuatro bloques por dia, el viento es periodico a 24 h) */
#define WIND_TOP_M     5000    /* altitud del segundo nivel; por encima el viento se queda fijo */

/* Viento (hacia donde sopla, m/s Q16) en (x, y, z) metros, a la hora 'clock' (s del dia) y con la semilla de la partida.
 * Es una funcion pura: la misma entrada da siempre el mismo viento. */
void wind_at(const World *w, u32 seed, u32 clock, s32 x, s32 y, s32 z, s32 *we, s32 *wn);

/* semilla de partida a partir de un contador cualquiera */
u32 wind_seed(u32 n);
#endif
