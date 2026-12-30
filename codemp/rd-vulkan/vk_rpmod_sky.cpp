/*
===========================================================================
Copyright (C) 2026, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

// vk_rpmod_sky.cpp -- OpenJK-rpmod: what the composed sky (vk_rpmod_post.cpp, shaders/glsl/rpmod/sky.frag) is
// worked out from on the CPU: the air, seen each way for one height of the sun, from how it scatters light;
// and the noise the clouds and the planets are cut from, made once on threads of its own.


#include "tr_local.h"
#include "vk_rpmod_sky.h"

#include <atomic>
#include <thread>

// ---- the air. In km; colours are linear

#define AIR_GROUND	6360.0f
#define AIR_TOP		6460.0f
#define AIR_EYE		0.2f		// how high the eye is
#define LEFT_H		48			// the table of what's left of the sun's light: by height,
#define LEFT_U		128			// and by how high the sun is from there

static const float airBlue[3] = { 5.802e-3f, 13.558e-3f, 33.1e-3f };		// scattered by the air itself
static const float airOzone[3] = { 0.650e-3f, 1.881e-3f, 0.085e-3f };
static const float airDust = 5.5e-3f, airDustTakes = 0.6e-3f;
static float airLeft[LEFT_H][LEFT_U][3];
static qboolean airLeftMade;

static float Air_Step( float a, float b, float v ) {
	const float t = Com_Clamp( 0.0f, 1.0f, ( v - a ) / ( b - a ) );
	return t * t * ( 3.0f - 2.0f * t );
}

static float Air_Mix( float a, float b, float t ) {
	return a + ( b - a ) * t;
}

static float Air_Grey( const float *c ) {
	return c[0] * 0.3f + c[1] * 0.59f + c[2] * 0.11f;
}

// how much a stretch of air at a height takes away
static void Air_Takes( float height, float *air, float *dust, float *takes ) {
	const float ozone = MAX( 0.0f, 1.0f - fabsf( height - 25.0f ) / 15.0f );

	*air = expf( -height / 8.0f );
	*dust = expf( -height / 1.2f );
	for ( int i = 0; i < 3; i++ )
		takes[i] = airBlue[i] * *air + ( airDust + airDustTakes ) * *dust + airOzone[i] * ozone;
}

// how far a ray from a distance to the middle, by its sine up, goes to a sphere: out of it, or (under)
// to where it first meets it; -1 if it doesn't
static float Air_Reach( float from, float up, float radius, qboolean under ) {
	const float b = from * up, d = b * b - ( from * from - radius * radius );

	if ( d < 0.0f )
		return -1.0f;
	return under ? -b - sqrtf( d ) : -b + sqrtf( d );
}

static void Air_LeftFrom( float height, float up, float *out ) {
	const float from = AIR_GROUND + height;
	const int steps = 16;
	float depth[3] = { 0, 0, 0 }, reach;

	if ( up < 0.0f && Air_Reach( from, up, AIR_GROUND, qtrue ) > 0.0f ) {
		out[0] = out[1] = out[2] = 0.0f;
		return;
	}
	reach = Air_Reach( from, up, AIR_TOP, qfalse );
	for ( int i = 0; i < steps; i++ ) {
		// finer where it's thick
		const float a = Square( i / (float)steps ), b = Square( ( i + 1 ) / (float)steps );
		const float t = ( a + b ) * 0.5f * reach, dt = ( b - a ) * reach;
		float air, dust, takes[3];

		Air_Takes( sqrtf( from * from + t * t + 2.0f * from * t * up ) - AIR_GROUND, &air, &dust, takes );
		for ( int k = 0; k < 3; k++ )
			depth[k] += takes[k] * dt;
	}
	for ( int k = 0; k < 3; k++ )
		out[k] = expf( -depth[k] );
}

// the same from the table: heights finer low down, the sun's height finer near the horizon
static void Air_Left( float height, float up, float *out ) {
	const float h = sqrtf( Com_Clamp( 0.0f, 1.0f, height / ( AIR_TOP - AIR_GROUND ) ) ) * ( LEFT_H - 1 );
	const float s = Com_Clamp( -1.0f, 1.0f, up );
	const float u = ( 0.5f + 0.5f * ( s < 0.0f ? -sqrtf( -s ) : sqrtf( s ) ) ) * ( LEFT_U - 1 );
	const int hi = MIN( (int)h, LEFT_H - 2 ), ui = MIN( (int)u, LEFT_U - 2 );
	const float hf = h - hi, uf = u - ui;

	for ( int k = 0; k < 3; k++ )
		out[k] = Air_Mix( Air_Mix( airLeft[hi][ui][k], airLeft[hi][ui + 1][k], uf ), Air_Mix( airLeft[hi + 1][ui][k], airLeft[hi + 1][ui + 1][k], uf ), hf );
}

void RpSky_Air( float sunUp, rpSkyAir_t *out ) {
	const float sunFlat = sqrtf( MAX( 1.0f - sunUp * sunUp, 0.0f ) );
	const float from = AIR_GROUND + AIR_EYE;
	const float warm[3] = { 1.0f, 0.74f, 0.52f };
	float sum[3] = { 0, 0, 0 }, weight = 0.0f;

	if ( !airLeftMade ) {
		for ( int h = 0; h < LEFT_H; h++ ) {
			for ( int u = 0; u < LEFT_U; u++ ) {
				const float s = u / (float)( LEFT_U - 1 ) * 2.0f - 1.0f;

				Air_LeftFrom( Square( h / (float)( LEFT_H - 1 ) ) * ( AIR_TOP - AIR_GROUND ), s * fabsf( s ), airLeft[h][u] );
			}
		}
		airLeftMade = qtrue;
	}

	// what's left of the sun's light down here; it goes behind the ground a little at a time
	Air_LeftFrom( AIR_EYE, MAX( sunUp, 0.0f ), out->through );
	for ( int k = 0; k < 3; k++ )
		out->through[k] *= Air_Step( -0.03f, 0.02f, sunUp ) * Air_Mix( warm[k], 1.0f, Air_Step( 0.0f, 0.34f, sunUp ) );

	for ( int y = 0; y < RPSKY_AIR_H; y++ ) {
		const float v = ( y + 0.5f ) / RPSKY_AIR_H * 2.0f - 1.0f, angle = v * fabsf( v ) * (float)M_PI * 0.5f;
		const float up = sinf( angle ), flat = cosf( angle );
		const float hits = up < 0.0f ? Air_Reach( from, up, AIR_GROUND, qtrue ) : -1.0f;
		const float reach = hits > 0.0f ? hits : Air_Reach( from, up, AIR_TOP, qfalse );
		const int steps = 28;
		float air[28], dust[28], takes[28][3], back[28][3], height[28], along[28], len[28], end[3] = { 1, 1, 1 };

		// along this way the air is the same all round: only the sun's place differs
		{
			float depth[3] = { 0, 0, 0 };

			for ( int i = 0; i < steps; i++ ) {
				const float a = Square( i / (float)steps ), b = Square( ( i + 1 ) / (float)steps );

				along[i] = ( a + b ) * 0.5f * reach;
				len[i] = ( b - a ) * reach;
				height[i] = MAX( sqrtf( from * from + along[i] * along[i] + 2.0f * from * along[i] * up ) - AIR_GROUND, 0.0f );
				Air_Takes( height[i], &air[i], &dust[i], takes[i] );
				for ( int k = 0; k < 3; k++ ) {
					back[i][k] = expf( -( depth[k] + takes[i][k] * len[i] * 0.5f ) );
					depth[k] += takes[i][k] * len[i];
				}
			}
			for ( int k = 0; k < 3; k++ )
				end[k] = expf( -depth[k] );
		}

		for ( int x = 0; x < RPSKY_AIR_W; x++ ) {
			const float across = cosf( ( x + 0.5f ) / RPSKY_AIR_W * (float)M_PI ), facing = up * sunUp + flat * sunFlat * across;
			const float g = 0.76f;
			const float phaseAir = 3.0f / ( 16.0f * (float)M_PI ) * ( 1.0f + facing * facing );
			const float phaseDust = ( 1.0f - g * g ) / ( 4.0f * (float)M_PI * powf( 1.0f + g * g - 2.0f * g * facing, 1.5f ) );
			float light[3] = { 0, 0, 0 }, grey, red;
			float *to = out->rows[y * RPSKY_AIR_W + x];

			for ( int i = 0; i < steps; i++ ) {
				// how high the sun is from there
				const float its = ( ( from + along[i] * up ) * sunUp + along[i] * flat * sunFlat * across ) / ( AIR_GROUND + height[i] );
				float sun[3], again[3];

				Air_Left( height[i], its, sun );
				// and what has been scattered before, from all round: more of it the thicker the air is
				Air_Left( height[i], MIN( its + 0.12f, 1.0f ), again );
				for ( int k = 0; k < 3; k++ )
					light[k] += back[i][k] * len[i] * ( sun[k] * ( airBlue[k] * air[i] * phaseAir + airDust * dust[i] * phaseDust )
						+ ( again[k] * 0.045f + sun[k] * 0.02f ) * ( airBlue[k] * air[i] + airDust * dust[i] ) );
			}
			if ( hits > 0.0f ) {		// the ground, far down
				const float ground[3] = { 0.035f, 0.045f, 0.055f };

				for ( int k = 0; k < 3; k++ )
					light[k] += end[k] * out->through[k] * ground[k] * MAX( sunUp, 0.0f ) / (float)M_PI;
			}
			grey = Air_Grey( light );
			for ( int k = 0; k < 3; k++ )		// a little richer than it'd be
				light[k] = MAX( Air_Mix( grey, light[k], 1.22f ), grey * 0.05f );
			// low, it's redder than this air makes it: there's dust far off
			red = ( 1.0f - Air_Step( 0.0f, 0.34f, sunUp ) ) * expf( -MAX( up, 0.0f ) * 5.0f ) * ( 0.55f + 0.45f * MAX( facing, 0.0f ) );
			light[1] *= 1.0f - 0.42f * red;
			light[2] *= 1.0f - 0.55f * red;
			red = grey * 0.7f * ( 1.0f - Air_Step( 0.0f, 0.30f, sunUp ) ) * Air_Step( 0.1f, 0.6f, up );
			to[0] = light[0] + 0.10f * red;
			to[1] = light[1] + 0.05f * red;
			to[2] = light[2] + 0.14f * red;
			to[3] = 1.0f;
		}
	}

	// what a flat place has from all of it
	for ( int y = RPSKY_AIR_H / 2; y < RPSKY_AIR_H; y++ ) {
		const float v0 = y / (float)RPSKY_AIR_H * 2.0f - 1.0f, v1 = ( y + 1 ) / (float)RPSKY_AIR_H * 2.0f - 1.0f;
		const float w = Square( sinf( v1 * v1 * (float)M_PI * 0.5f ) ) - Square( sinf( v0 * v0 * (float)M_PI * 0.5f ) );

		for ( int x = 0; x < RPSKY_AIR_W; x++ ) {
			for ( int k = 0; k < 3; k++ )
				sum[k] += out->rows[y * RPSKY_AIR_W + x][k] * w;
		}
		weight += w * RPSKY_AIR_W;
	}
	for ( int k = 0; k < 3; k++ )
		out->mean[k] = sum[k] / weight;
}

// ---- the noise: a cube that repeats. Billows; finer ones; smooth; smooth and finer

#define NOISE_THREADS	4

static std::thread			noiseThreads[NOISE_THREADS];
static std::atomic<int>		noiseNext, noiseLeft;		// the layer to take next, how many aren't done
static std::atomic<bool>	noiseStop;
static byte					*noiseBytes;
static qboolean				noiseStarted;

static unsigned Noise_Mixed( unsigned x, unsigned y, unsigned z ) {
	unsigned n = x * 1597334673u ^ y * 3812015801u ^ z * 2798796415u;

	n = ( n ^ n >> 16 ) * 2246822519u;
	n = ( n ^ n >> 13 ) * 3266489917u;
	return n ^ n >> 16;
}

// a point in each cell: how near the nearest is
static float Noise_Billows( const float *p, int cells ) {
	const float q[3] = { p[0] * cells, p[1] * cells, p[2] * cells };
	const int c[3] = { (int)q[0], (int)q[1], (int)q[2] };
	float nearest = 4.0f;

	for ( int z = c[2] - 1; z <= c[2] + 1; z++ ) {
		for ( int y = c[1] - 1; y <= c[1] + 1; y++ ) {
			for ( int x = c[0] - 1; x <= c[0] + 1; x++ ) {
				const unsigned n = Noise_Mixed( ( x + cells ) % cells, ( y + cells ) % cells, ( z + cells ) % cells + cells * 977 );
				const float dx = x + ( n & 1023 ) / 1023.0f - q[0], dy = y + ( n >> 10 & 1023 ) / 1023.0f - q[1], dz = z + ( n >> 20 & 1023 ) / 1023.0f - q[2];

				nearest = MIN( nearest, dx * dx + dy * dy + dz * dz );
			}
		}
	}
	return 1.0f - MIN( sqrtf( nearest ), 1.0f );
}

static float Noise_Smooth( const float *p, int cells ) {
	static const signed char ways[12][3] = { { 1, 1, 0 }, { -1, 1, 0 }, { 1, -1, 0 }, { -1, -1, 0 }, { 1, 0, 1 }, { -1, 0, 1 },
		{ 1, 0, -1 }, { -1, 0, -1 }, { 0, 1, 1 }, { 0, -1, 1 }, { 0, 1, -1 }, { 0, -1, -1 } };
	int c[3];
	float f[3], e[3], v[8];

	for ( int k = 0; k < 3; k++ ) {
		const float q = p[k] * cells;

		c[k] = (int)q;
		f[k] = q - c[k];
		e[k] = f[k] * f[k] * f[k] * ( f[k] * ( f[k] * 6.0f - 15.0f ) + 10.0f );
	}
	for ( int i = 0; i < 8; i++ ) {
		const int x = i & 1, y = i >> 1 & 1, z = i >> 2;
		const signed char *w = ways[Noise_Mixed( ( c[0] + x ) % cells, ( c[1] + y ) % cells, ( c[2] + z ) % cells + cells * 131 ) % 12];

		v[i] = w[0] * ( f[0] - x ) + w[1] * ( f[1] - y ) + w[2] * ( f[2] - z );
	}
	return Air_Mix( Air_Mix( Air_Mix( v[0], v[1], e[0] ), Air_Mix( v[2], v[3], e[0] ), e[1] ),
		Air_Mix( Air_Mix( v[4], v[5], e[0] ), Air_Mix( v[6], v[7], e[0] ), e[1] ), e[2] );
}

static float Noise_Rough( const float *p, int cells, int times ) {
	float sum = 0.0f, much = 0.5f;

	for ( int i = 0; i < times; i++, cells *= 2, much *= 0.5f )
		sum += Noise_Smooth( p, cells ) * much;
	return Com_Clamp( 0.0f, 1.0f, sum * 1.1f + 0.5f );
}

static void Noise_Work( void ) {
	const int n = RPSKY_NOISE;

	for ( int z = noiseNext++; z < n; z = noiseNext++ ) {
		byte *to = noiseBytes + z * n * n * 4;

		for ( int y = 0; y < n; y++ ) {
			if ( noiseStop )
				return;
			for ( int x = 0; x < n; x++, to += 4 ) {
				const float p[3] = { ( x + 0.5f ) / n, ( y + 0.5f ) / n, ( z + 0.5f ) / n };
				const float p2[3] = { p[0] + 0.37f, p[1] + 0.11f, p[2] + 0.23f };
				const float b8 = Noise_Billows( p, 8 ), b16 = Noise_Billows( p, 16 );
				const float soft = Noise_Rough( p, 4, 4 );
				const float v[4] = { soft * 0.55f + ( Noise_Billows( p, 4 ) * 0.625f + b8 * 0.25f + b16 * 0.125f ) * 0.62f,
					b8 * 0.55f + b16 * 0.3f + Noise_Billows( p, 32 ) * 0.15f, soft, Noise_Rough( p2, 12, 3 ) };

				for ( int k = 0; k < 4; k++ )
					to[k] = (byte)( Com_Clamp( 0.0f, 1.0f, v[k] ) * 255.0f + 0.5f );
			}
		}
		noiseLeft--;
	}
}

// its bytes once they're worked out (a second or two after the first call, on threads), else NULL
const byte *RpSky_Noise( void ) {
	if ( !noiseStarted ) {
		noiseStarted = qtrue;
		noiseStop = false;
		noiseNext = 0;
		noiseLeft = RPSKY_NOISE;
		noiseBytes = (byte *)malloc( RPSKY_NOISE * RPSKY_NOISE * RPSKY_NOISE * 4 );
		if ( noiseBytes ) {
			const int cores = (int)std::thread::hardware_concurrency(), threads = MAX( 1, MIN( cores - 2, NOISE_THREADS ) );

			// no thread to be had: the flat clouds stay
			for ( int i = 0; i < threads; i++ ) {
				try {
					noiseThreads[i] = std::thread( Noise_Work );
				} catch ( ... ) {
					break;
				}
			}
		}
	}
	return noiseBytes && noiseLeft == 0 ? noiseBytes : NULL;
}

// whether it's being worked out still
qboolean RpSky_NoiseComing( void ) {
	return (qboolean)( noiseBytes && noiseThreads[0].joinable() && noiseLeft > 0 );
}

// it's in the graphics card's memory now, or the renderer goes away: the threads ended, the bytes freed
void RpSky_NoiseFree( qboolean again ) {
	noiseStop = true;
	for ( int i = 0; i < NOISE_THREADS; i++ ) {
		if ( noiseThreads[i].joinable() )
			noiseThreads[i].join();
	}
	free( noiseBytes );
	noiseBytes = NULL;
	if ( again )
		noiseStarted = qfalse;
}
