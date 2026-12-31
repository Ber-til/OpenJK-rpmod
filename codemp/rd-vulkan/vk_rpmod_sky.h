// OpenJK-rpmod: the composed sky's air and noise, worked out on the CPU (vk_rpmod_sky.cpp)

#pragma once

#define RPSKY_AIR_W		48		// round from the sun
#define RPSKY_AIR_H		128		// up from straight down, finer by the horizon
#define RPSKY_NOISE		128		// a cube that wide, four bytes a point

typedef struct rpSkyAir_s {
	float	rows[RPSKY_AIR_W * RPSKY_AIR_H][4];
	float	mean[3];			// what a flat place has from all of it
	float	through[3];			// what's left of the sun's light
} rpSkyAir_t;

void		RpSky_Air( float sunUp, rpSkyAir_t *out );
const byte	*RpSky_Noise( void );
qboolean	RpSky_NoiseComing( void );
void		RpSky_NoiseFree( qboolean again );
