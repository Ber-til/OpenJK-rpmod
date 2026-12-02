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

// cl_spaceplanet.cpp -- space's planets and stars, made by the client
//
// A planet's maps (its surface, clouds, night lights and rings) are made from its settings when it's first
// drawn: seeded noise by its type and colours (the same numbers as the web's sectorview.py, which copies
// this generator), handed to the renderer as images of our own (re.ext.CreateImageRGBA: a pure server reads
// no loose files) with shaders of our own (re.ext.MakeShader). It's drawn as a sphere of polygons, lit
// per vertex from the nearest star, at the far edge of what the renderer sees, as big as it really is:
//
//   the surface (opaque), its night lights (added where it's dark), the clouds above it (turning a little
//   faster), the atmosphere's glow round the limb (brighter on the sunlit side), and the rings (their back
//   half hidden by the planet: each planet is drawn in a pass of its own, which clears the depth)
//
// A star is a core, a corona and soft rays in its colour.

#include "cl_space.h"
#include "cl_space_local.h"
#include <algorithm>
#include <map>
#include <math.h>
#include <string>
#include <vector>

#define PL_W			1024		// a planet's maps
#define PL_H			512
#define PL_CLOUD_W		1024
#define PL_CLOUD_H		512
#define PL_RING_W		512
#define PL_RING_H		8
#define PL_LON			40			// the sphere's facets
#define PL_LAT			20
#define PL_ATMO_SEGS	72
#define PL_RING_SEGS	96
#define PL_FAR			1950.0f		// as cl_space.cpp's SP_FAR: everything drawn before this

static std::map<std::string, qboolean>	pl_made;		// images and shaders made, by name (till the renderer restarts)
static qhandle_t	pl_glow, pl_rays, pl_white;			// the stars' (made once)
static qboolean		pl_starsMade;

/*
===============================================================================

The generator: the web's sectorview.py does the same, number for number

===============================================================================
*/

static uint32_t PL_Hash( int32_t ix, int32_t iy, int32_t iz, uint32_t seed ) {
	uint32_t h = seed * 0x27d4eb2du ^ (uint32_t)ix * 0x1b873593u ^ (uint32_t)iy * 0x5bd1e995u ^ (uint32_t)iz * 0x68e31da4u;

	h ^= h >> 15;
	h *= 0x2c1b3c6du;
	h ^= h >> 12;
	h *= 0x297a2d39u;
	h ^= h >> 15;
	return h;
}

static double PL_Lattice( int32_t ix, int32_t iy, int32_t iz, uint32_t seed ) {
	return PL_Hash( ix, iy, iz, seed ) / 4294967296.0;
}

static double PL_Fade( double t ) {
	return t * t * t * ( t * ( t * 6.0 - 15.0 ) + 10.0 );
}

static double PL_Lerp( double a, double b, double t ) {
	return a + ( b - a ) * t;
}

// value noise, 0 to 1
static double PL_Noise( double x, double y, double z, uint32_t seed ) {
	const double fx = floor( x ), fy = floor( y ), fz = floor( z );
	const int32_t ix = (int32_t)fx, iy = (int32_t)fy, iz = (int32_t)fz;
	const double u = PL_Fade( x - fx ), v = PL_Fade( y - fy ), w = PL_Fade( z - fz );
	const double a = PL_Lerp( PL_Lattice( ix, iy, iz, seed ), PL_Lattice( ix + 1, iy, iz, seed ), u );
	const double b = PL_Lerp( PL_Lattice( ix, iy + 1, iz, seed ), PL_Lattice( ix + 1, iy + 1, iz, seed ), u );
	const double c = PL_Lerp( PL_Lattice( ix, iy, iz + 1, seed ), PL_Lattice( ix + 1, iy, iz + 1, seed ), u );
	const double d = PL_Lerp( PL_Lattice( ix, iy + 1, iz + 1, seed ), PL_Lattice( ix + 1, iy + 1, iz + 1, seed ), u );

	return PL_Lerp( PL_Lerp( a, b, v ), PL_Lerp( c, d, v ), w );
}

static double PL_Fbm( double x, double y, double z, int octaves, uint32_t seed ) {
	double sum = 0.0, amp = 0.5, f = 1.0, norm = 0.0;

	for ( int i = 0; i < octaves; i++ ) {
		sum += amp * PL_Noise( x * f, y * f, z * f, seed + (uint32_t)i * 131u );
		norm += amp;
		amp *= 0.5;
		f *= 2.03;
	}
	return sum / norm;
}

static double PL_Clamp( double v ) {
	return v < 0.0 ? 0.0 : v > 1.0 ? 1.0 : v;
}

static double PL_Smooth( double a, double b, double x ) {
	const double t = PL_Clamp( ( x - a ) / ( b - a ) );

	return t * t * ( 3.0 - 2.0 * t );
}

typedef struct {
	double	r, g, b;
} plColor_t;

static plColor_t PL_Mix( plColor_t a, plColor_t b, double t ) {
	plColor_t o = { PL_Lerp( a.r, b.r, t ), PL_Lerp( a.g, b.g, t ), PL_Lerp( a.b, b.b, t ) };

	return o;
}

static plColor_t PL_Scale( plColor_t a, double k ) {
	plColor_t o = { a.r * k, a.g * k, a.b * k };

	return o;
}

// what a planet's maps are made from
typedef struct {
	int			type;				// PL_T_*
	uint32_t	seed, ringSeed;
	plColor_t	c[3];
	double		clouds, lights;
	plColor_t	cloud, ring;
} plLook_t;

enum { PL_T_TERRAN, PL_T_OCEAN, PL_T_FOREST, PL_T_DESERT, PL_T_ICE, PL_T_LAVA, PL_T_GAS, PL_T_BARREN, PL_T_CITY, PL_T_TOXIC };
static const char *plTypes[] = { "terran", "ocean", "forest", "desert", "ice", "lava", "gas", "barren", "city", "toxic" };

static int PL_TypeOf( const std::string &type ) {
	for ( int i = 0; i < (int)ARRAY_LEN( plTypes ); i++ )
		if ( type == plTypes[i] )
			return i;
	return PL_T_TERRAN;
}

// where a pixel of the maps is on the sphere (u across, v down: north at the top)
static void PL_Point( double u, double v, double *x, double *y, double *z ) {
	const double lon = u * 2.0 * M_PI, lat = ( 0.5 - v ) * M_PI;

	*x = cos( lat ) * cos( lon );
	*y = cos( lat ) * sin( lon );
	*z = sin( lat );
}

// the land's height there, 0 to 1 (and the warp, for the types that use it)
static double PL_Height( const plLook_t &L, double x, double y, double z, double *warpOut ) {
	const double warp = PL_Fbm( x * 1.7 + 13.1, y * 1.7 + 7.3, z * 1.7 + 3.9, 4, L.seed + 7u );
	double h = PL_Fbm( x * 1.5 + warp * 0.9, y * 1.5 + warp * 0.9, z * 1.5 + warp * 0.9, 6, L.seed );

	*warpOut = warp;
	return PL_Clamp( ( h - 0.5 ) * 2.2 + 0.5 );
}

static double PL_SeaLevel( int type ) {
	return type == PL_T_OCEAN ? 0.62 : type == PL_T_FOREST ? 0.42 : 0.5;
}

static plColor_t PL_Surface( const plLook_t &L, double x, double y, double z ) {
	double warp;
	const double h = PL_Height( L, x, y, z, &warp );
	const double d = PL_Fbm( x * 8.0, y * 8.0, z * 8.0, 3, L.seed + 31u );
	const plColor_t c0 = L.c[0], c1 = L.c[1], c2 = L.c[2];
	plColor_t col;

	switch ( L.type ) {
	case PL_T_TERRAN: case PL_T_OCEAN: case PL_T_FOREST: {
		const double sea = PL_SeaLevel( L.type );

		if ( h < sea ) {
			col = PL_Mix( PL_Scale( c0, 0.55 ), c0, h / sea );
		} else {
			const double t = ( h - sea ) / ( 1.0 - sea );

			col = L.type == PL_T_FOREST ? PL_Mix( PL_Mix( PL_Scale( c1, 0.7 ), c1, d ), c2, PL_Smooth( 0.45, 0.95, t ) )
				: PL_Mix( c1, c2, PL_Smooth( 0.25, 0.9, t ) );
			col = PL_Scale( col, 0.85 + 0.3 * d );
		}
		{
			const plColor_t ice = { 0.93, 0.95, 0.97 };

			col = PL_Mix( col, ice, PL_Smooth( 0.8, 0.9, fabs( z ) + ( d - 0.5 ) * 0.15 ) );
		}
		break;
	}
	case PL_T_DESERT: {
		double r = 1.0 - fabs( PL_Fbm( x * 5.0 + warp, y * 5.0, z * 5.0, 4, L.seed + 5u ) * 2.0 - 1.0 );

		r = r * r * r * r;
		col = PL_Scale( PL_Mix( PL_Mix( c0, c1, h ), c2, r * 0.6 ), 0.85 + 0.3 * d );
		break;
	}
	case PL_T_ICE: {
		double c = 1.0 - fabs( PL_Fbm( x * 4.0 + warp, y * 4.0, z * 4.0, 5, L.seed + 9u ) * 2.0 - 1.0 );

		c = pow( c, 10.0 );
		col = PL_Mix( PL_Mix( c1, c2, h ), c0, c * 0.8 );
		break;
	}
	case PL_T_LAVA: {
		double c = 1.0 - fabs( PL_Fbm( x * 3.0 + warp * 1.5, y * 3.0, z * 3.0, 5, L.seed + 3u ) * 2.0 - 1.0 );

		c = pow( c, 6.0 );
		col = PL_Mix( PL_Mix( PL_Scale( c1, 0.5 ), c1, d ), PL_Mix( c0, c2, c ), PL_Smooth( 0.25, 0.9, c ) );
		break;
	}
	case PL_T_GAS: {
		const double t = z * 4.5 + ( PL_Fbm( x * 2.2 + warp * 1.4, y * 2.2 + warp * 1.4, z * 6.0, 5, L.seed ) - 0.5 ) * 2.5;
		const double b = 0.5 + 0.5 * sin( t * M_PI * 1.7 ), b2 = 0.5 + 0.5 * sin( t * M_PI * 4.3 + 1.1 );
		// a storm, where the seed puts it
		const double slon = ( L.seed % 360u ) * ( M_PI / 180.0 ), slat = -0.35;
		const double sx = cos( slat ) * cos( slon ), sy = cos( slat ) * sin( slon ), sz = sin( slat );
		const double sd = sqrt( ( x - sx ) * ( x - sx ) + ( y - sy ) * ( y - sy ) * 1.0 + ( z - sz ) * ( z - sz ) * 4.0 );

		col = PL_Mix( PL_Mix( c0, c1, b ), c2, b2 * 0.45 );
		col = PL_Mix( col, PL_Scale( c2, 1.05 ), ( 1.0 - PL_Smooth( 0.0, 0.16, sd ) ) * 0.8 );
		break;
	}
	case PL_T_BARREN: {
		// craters: the nearest of a cell's points (each cell one, or none)
		const double s = 6.0, px = x * s, py = y * s, pz = z * s;
		const int32_t cx = (int32_t)floor( px ), cy = (int32_t)floor( py ), cz = (int32_t)floor( pz );
		double best = 9.0, bowl, rim;

		for ( int k = -1; k <= 1; k++ )
			for ( int j = -1; j <= 1; j++ )
				for ( int i = -1; i <= 1; i++ ) {
					const uint32_t hh = PL_Hash( cx + i, cy + j, cz + k, L.seed + 77u );
					double fx, fy, fz, dd;

					if ( ( hh & 255u ) < 90u )
						continue;
					fx = cx + i + ( ( hh >> 8 ) & 255u ) / 255.0;
					fy = cy + j + ( ( hh >> 16 ) & 255u ) / 255.0;
					fz = cz + k + ( ( hh >> 24 ) & 255u ) / 255.0;
					dd = sqrt( ( px - fx ) * ( px - fx ) + ( py - fy ) * ( py - fy ) + ( pz - fz ) * ( pz - fz ) );
					if ( dd < best )
						best = dd;
				}
		bowl = 1.0 - PL_Smooth( 0.0, 0.3, best );
		rim = PL_Smooth( 0.25, 0.32, best ) * ( 1.0 - PL_Smooth( 0.32, 0.45, best ) );
		col = PL_Scale( PL_Mix( c0, c2, h ), 0.85 + 0.3 * d );
		col = PL_Scale( col, 1.0 - 0.35 * bowl + 0.25 * rim );
		break;
	}
	case PL_T_CITY: {
		const double g = PL_Fbm( x * 24.0, y * 24.0, z * 24.0, 2, L.seed + 17u );

		col = PL_Mix( PL_Mix( c0, c1, h ), c2, PL_Smooth( 0.55, 0.75, g ) * 0.6 );
		break;
	}
	default: {	// toxic
		const double s2 = PL_Fbm( x * 2.0 + warp * 2.0, y * 2.0 + warp * 2.0, z * 2.0 + warp * 2.0, 5, L.seed + 11u );

		col = PL_Mix( PL_Mix( c0, c1, s2 ), c2, PL_Smooth( 0.6, 0.85, h ) * 0.7 );
		break;
	}
	}
	return col;
}

// the clouds' cover there, 0 to 1
static double PL_Cloud( const plLook_t &L, double x, double y, double z ) {
	const double cw = PL_Fbm( x * 1.3, y * 1.3, z * 1.3, 3, L.seed + 103u ) * 1.2;
	const double c = PL_Fbm( x * 2.6 + cw, y * 2.6 + cw, z * 3.2 + cw, 6, L.seed + 101u );
	const double edge = 1.0 - L.clouds * 0.75;

	return PL_Smooth( edge - 0.05, edge + 0.2, c ) * 0.95;
}

// the night lights there, 0 to 1
static double PL_Light( const plLook_t &L, double x, double y, double z ) {
	double warp;
	const double h = PL_Height( L, x, y, z, &warp );
	// fine specks of light, gathered into cities (and their sprawl along the coasts)
	const double n = PL_Fbm( x * 90.0, y * 90.0, z * 90.0, 2, L.seed + 201u );
	const double cluster = PL_Fbm( x * 7.0, y * 7.0, z * 7.0, 3, L.seed + 203u );
	double land;

	// (at full strength: how bright they're drawn is the planet's lights, per vertex)
	if ( L.type == PL_T_CITY )
		return PL_Smooth( 0.5, 0.62, n ) * ( 0.35 + 0.65 * PL_Smooth( 0.35, 0.6, cluster ) ) * 0.9;
	land = L.type == PL_T_TERRAN || L.type == PL_T_OCEAN || L.type == PL_T_FOREST ? ( h > PL_SeaLevel( L.type ) ? 1.0 : 0.0 ) : PL_Smooth( 0.45, 0.55, h );
	return land * PL_Smooth( 0.55, 0.66, n ) * PL_Smooth( 0.48, 0.62, cluster );
}

// the rings' density and shade at r (0 inner edge, 1 outer)
static double PL_Ring( const plLook_t &L, double r, double *shade ) {
	const double n1 = PL_Fbm( r * 40.0, 0.5, ( L.ringSeed % 1000u ) * 0.01, 4, L.ringSeed );
	const double n2 = PL_Fbm( r * 150.0, 1.5, 0.0, 2, L.ringSeed + 1u );
	const double dens = PL_Clamp( 0.25 + ( n1 - 0.5 ) * 2.4 + ( n2 - 0.5 ) * 0.6 );

	*shade = 0.75 + 0.5 * n2;
	return dens * PL_Smooth( 0.0, 0.04, r ) * ( 1.0 - PL_Smooth( 0.96, 1.0, r ) );
}

static byte PL_Byte( double v ) {
	return (byte)( PL_Clamp( v ) * 255.0 + 0.5 );
}

/*
===============================================================================

Making a planet's maps

===============================================================================
*/

void SPP_ReadColor( const std::string &hex, vec3_t out ) {
	unsigned v = 0xffffff;

	if ( hex.size() == 7 && hex[0] == '#' )
		v = (unsigned)strtoul( hex.c_str() + 1, NULL, 16 );
	VectorSet( out, ( ( v >> 16 ) & 255 ) / 255.0f, ( ( v >> 8 ) & 255 ) / 255.0f, ( v & 255 ) / 255.0f );
}

static plColor_t PL_From( const vec3_t v ) {
	plColor_t c = { v[0], v[1], v[2] };

	return c;
}

static void PL_LookOf( const spThing_t &t, plLook_t &L ) {
	L.type = PL_TypeOf( t.type );
	L.seed = t.seed;
	L.ringSeed = t.ringSeed;
	L.clouds = t.clouds;
	L.lights = t.lights;
	L.cloud = PL_From( t.cloudColor );
	L.ring = PL_From( t.ringColor );
	for ( int i = 0; i < 3; i++ ) {
		// fewer colours given: the last stands in for the rest, a shade lighter
		const int k = t.numColors > 0 ? Q_min( i, t.numColors - 1 ) : 0;
		plColor_t c = t.numColors > 0 ? PL_From( t.colors[k] ) : plColor_t{ 0.5, 0.5, 0.5 };

		if ( i >= t.numColors && t.numColors > 0 )
			c = PL_Mix( c, plColor_t{ 1.0, 1.0, 1.0 }, 0.25 * ( i - t.numColors + 1 ) );
		L.c[i] = c;
	}
}

// its key: what its maps are made from
static std::string PL_Key( const spThing_t &t ) {
	std::string k = va( "%s|%u|%u|%.3f|%.3f|%d|", t.type.c_str(), t.seed, t.ringSeed, t.clouds, t.lights, t.numColors );

	for ( int i = 0; i < t.numColors; i++ )
		k += va( "%.3f,%.3f,%.3f|", t.colors[i][0], t.colors[i][1], t.colors[i][2] );
	k += va( "%.3f,%.3f,%.3f|%.3f,%.3f,%.3f", t.cloudColor[0], t.cloudColor[1], t.cloudColor[2], t.ringColor[0], t.ringColor[1], t.ringColor[2] );
	return k;
}

static qboolean PL_Image( const char *name, const byte *rgba, int w, int h, qboolean clamp ) {
	if ( pl_made.count( name ) )
		return qtrue;
	if ( !re->ext.CreateImageRGBA || !re->ext.CreateImageRGBA( name, rgba, w, h, clamp ) )
		return qfalse;
	pl_made[name] = qtrue;
	return qtrue;
}

// a shader of our own, its body as a .shader file has it (MakeShader keeps the first made by a name)
static qhandle_t PL_Shader( const char *name, const char *body ) {
	if ( !re->ext.MakeShader )
		return 0;
	re->ext.MakeShader( va( "%s\n{\n%s\n}\n", name, body ) );
	return re->RegisterShader( name );
}

static unsigned PL_Sum( const std::string &s ) {
	return (unsigned)Com_BlockChecksum( s.c_str(), (int)s.size() );
}

qhandle_t SPP_Shader( const char *name, const char *body ) {
	const std::string b = body;		// (a va() string, and PL_Shader uses va)

	return PL_Shader( name, b.c_str() );
}

double SPP_Noise( double x, double y, double z, int octaves, unsigned seed ) {
	return PL_Fbm( x, y, z, octaves, seed );
}

static void PL_Make( spThing_t &t ) {
	const int mapW = t.small ? PL_W / 4 : PL_W, mapH = t.small ? PL_H / 4 : PL_H;
	const char *sz = t.small ? "t" : "";
	const std::string key = PL_Key( t );
	std::string colors;
	char base[48];
	plLook_t L;
	std::vector<byte> px;
	unsigned h;

	t.look = key;
	t.hSurface = t.hClouds = t.hLights = t.hRing = 0;
	if ( !re->ext.CreateImageRGBA || !re->ext.MakeShader ) {
		// a renderer without them (rend2): a plain sphere in the planet's colour
		t.hSurface = re->RegisterShader( "*white" );
		return;
	}
	PL_LookOf( t, L );
	for ( int i = 0; i < 3; i++ )
		colors += va( "%.3f,%.3f,%.3f|", L.c[i].r, L.c[i].g, L.c[i].b );

	// each map named by what it's made from, so a change makes only the maps it changes
	h = PL_Sum( std::string( sz ) + va( "s|%s|%u|%s", t.type.c_str(), t.seed, colors.c_str() ) );
	Com_sprintf( base, sizeof( base ), "*rpmod_pl_%08x", h );

	// the surface
	if ( !pl_made.count( va( "%s_s", base ) ) ) {
		px.assign( mapW * mapH * 4, 255 );
		for ( int y = 0; y < mapH; y++ ) {
			for ( int x = 0; x < mapW; x++ ) {
				double px3, py3, pz3;
				plColor_t c;
				byte *o = &px[( y * mapW + x ) * 4];

				PL_Point( ( x + 0.5 ) / mapW, ( y + 0.5 ) / mapH, &px3, &py3, &pz3 );
				c = PL_Surface( L, px3, py3, pz3 );
				o[0] = PL_Byte( c.r ); o[1] = PL_Byte( c.g ); o[2] = PL_Byte( c.b );
			}
		}
		PL_Image( va( "%s_s", base ), px.data(), mapW, mapH, qfalse );
	}
	t.hSurface = PL_Shader( va( "rpmod/pl_%08x_s", h ), va( "cull none\nnopicmip\n{\nmap %s_s\nrgbGen vertex\n}", base ) );

	// the clouds
	h = PL_Sum( std::string( sz ) + va( "c|%u|%.3f|%.3f,%.3f,%.3f", t.seed, t.clouds, t.cloudColor[0], t.cloudColor[1], t.cloudColor[2] ) );
	Com_sprintf( base, sizeof( base ), "*rpmod_pl_%08x", h );
	if ( L.clouds > 0.01 ) {
		if ( !pl_made.count( va( "%s_c", base ) ) ) {
			px.assign( mapW * mapH * 4, 255 );
			for ( int y = 0; y < mapH; y++ ) {
				for ( int x = 0; x < mapW; x++ ) {
					double px3, py3, pz3;
					byte *o = &px[( y * mapW + x ) * 4];

					PL_Point( ( x + 0.5 ) / mapW, ( y + 0.5 ) / mapH, &px3, &py3, &pz3 );
					o[0] = PL_Byte( L.cloud.r ); o[1] = PL_Byte( L.cloud.g ); o[2] = PL_Byte( L.cloud.b );
					o[3] = PL_Byte( PL_Cloud( L, px3, py3, pz3 ) );
				}
			}
			PL_Image( va( "%s_c", base ), px.data(), mapW, mapH, qfalse );
		}
		t.hClouds = PL_Shader( va( "rpmod/pl_%08x_c", h ), va( "cull none\nnopicmip\nsort 14\n{\nmap %s_c\nblendFunc blend\nrgbGen vertex\nalphaGen vertex\n}", base ) );
	}

	// the night lights
	h = PL_Sum( std::string( sz ) + va( "l|%s|%u|%s", t.type.c_str(), t.seed, colors.c_str() ) );
	Com_sprintf( base, sizeof( base ), "*rpmod_pl_%08x", h );
	if ( L.lights > 0.01 ) {
		if ( !pl_made.count( va( "%s_l", base ) ) ) {
			px.assign( mapW * mapH * 4, 255 );
			for ( int y = 0; y < mapH; y++ ) {
				for ( int x = 0; x < mapW; x++ ) {
					double px3, py3, pz3, a;
					byte *o = &px[( y * mapW + x ) * 4];

					PL_Point( ( x + 0.5 ) / mapW, ( y + 0.5 ) / mapH, &px3, &py3, &pz3 );
					a = PL_Light( L, px3, py3, pz3 );
					o[0] = PL_Byte( a ); o[1] = PL_Byte( a * 0.82 ); o[2] = PL_Byte( a * 0.5 );
				}
			}
			PL_Image( va( "%s_l", base ), px.data(), mapW, mapH, qfalse );
		}
		t.hLights = PL_Shader( va( "rpmod/pl_%08x_l", h ), va( "cull none\nnopicmip\nsort 13\n{\nmap %s_l\nblendFunc add\nrgbGen vertex\ndepthFunc equal\n}", base ) );
	}

	// the rings
	h = PL_Sum( va( "r|%u|%.3f,%.3f,%.3f", t.ringSeed, t.ringColor[0], t.ringColor[1], t.ringColor[2] ) );
	Com_sprintf( base, sizeof( base ), "*rpmod_pl_%08x", h );
	if ( t.rings ) {
		if ( !pl_made.count( va( "%s_r", base ) ) ) {
			px.assign( PL_RING_W * PL_RING_H * 4, 255 );
			for ( int x = 0; x < PL_RING_W; x++ ) {
				double shade;
				const double a = PL_Ring( L, ( x + 0.5 ) / PL_RING_W, &shade );

				for ( int y = 0; y < PL_RING_H; y++ ) {
					byte *o = &px[( y * PL_RING_W + x ) * 4];

					o[0] = PL_Byte( L.ring.r * shade ); o[1] = PL_Byte( L.ring.g * shade ); o[2] = PL_Byte( L.ring.b * shade );
					o[3] = PL_Byte( a );
				}
			}
			PL_Image( va( "%s_r", base ), px.data(), PL_RING_W, PL_RING_H, qtrue );
		}
		t.hRing = PL_Shader( va( "rpmod/pl_%08x_r", h ), va( "cull none\nnopicmip\nsort 16\n{\nclampmap %s_r\nblendFunc blend\nrgbGen vertex\nalphaGen vertex\n}", base ) );
	}
	t.hAtmo = PL_Shader( "rpmod/pl_atmo", "cull none\nsort 15\n{\nmap $whiteimage\nblendFunc add\nrgbGen vertex\n}" );
}

void SPP_Forget( void ) {
	pl_made.clear();
	pl_starsMade = qfalse;
}

/*
===============================================================================

Stars

===============================================================================
*/

static void PL_MakeStars( void ) {
	std::vector<byte> px;
	const int n = 128, m = 256;

	if ( pl_starsMade )
		return;
	pl_starsMade = qtrue;
	pl_glow = pl_rays = 0;
	pl_white = PL_Shader( "rpmod/pl_starcore", "cull none\n{\nmap $whiteimage\nblendFunc add\nrgbGen vertex\n}" );
	if ( !re->ext.CreateImageRGBA || !re->ext.MakeShader )
		return;
	// a soft round glow, bright in the middle
	px.assign( n * n * 4, 255 );
	for ( int y = 0; y < n; y++ )
		for ( int x = 0; x < n; x++ ) {
			const double dx = ( x + 0.5 ) / n * 2.0 - 1.0, dy = ( y + 0.5 ) / n * 2.0 - 1.0, r = sqrt( dx * dx + dy * dy );
			const double a = r >= 1.0 ? 0.0 : pow( 1.0 - r, 2.2 ) * 0.85 + pow( PL_Clamp( 1.0 - r * 4.0 ), 2.0 ) * 0.15;
			byte *o = &px[( y * n + x ) * 4];

			o[0] = o[1] = o[2] = PL_Byte( a );
		}
	PL_Image( "*rpmod_starglow", px.data(), n, n, qtrue );
	pl_glow = PL_Shader( "rpmod/pl_starglow", "cull none\nnopicmip\n{\nclampmap *rpmod_starglow\nblendFunc add\nrgbGen vertex\n}" );
	// thin rays across it
	px.assign( m * m * 4, 255 );
	for ( int y = 0; y < m; y++ )
		for ( int x = 0; x < m; x++ ) {
			const double dx = ( x + 0.5 ) / m * 2.0 - 1.0, dy = ( y + 0.5 ) / m * 2.0 - 1.0, r = sqrt( dx * dx + dy * dy );
			const double ang = atan2( dy, dx );
			double a = 0.0;

			if ( r < 1.0 ) {
				const double spokes = pow( fabs( cos( ang * 3.0 ) ), 60.0 ) + 0.5 * pow( fabs( cos( ang * 3.0 + 0.52 ) ), 120.0 );

				a = spokes * pow( 1.0 - r, 1.6 );
			}
			px[( y * m + x ) * 4 + 0] = px[( y * m + x ) * 4 + 1] = px[( y * m + x ) * 4 + 2] = PL_Byte( a );
		}
	PL_Image( "*rpmod_starrays", px.data(), m, m, qtrue );
	pl_rays = PL_Shader( "rpmod/pl_starrays", "cull none\nnopicmip\n{\nclampmap *rpmod_starrays\nblendFunc add\nrgbGen vertex\n}" );
}

// a sprite at the far edge, in its direction, as big as size really is there
static void PL_FarSprite( const vec3_t at, float size, qhandle_t shader, const vec3_t cam, const vec3_t color, float k, float rotation ) {
	refEntity_t ent;
	vec3_t rel;
	const float d = Q_max( 1.0f, Distance( at, cam ) );

	if ( !shader || size <= 0.0f )
		return;
	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_SPRITE;
	VectorSubtract( at, cam, rel );
	VectorNormalize( rel );
	VectorScale( rel, PL_FAR, ent.origin );
	ent.radius = Q_min( size * PL_FAR / d, PL_FAR * 2.0f );
	ent.rotation = rotation;
	ent.customShader = shader;
	ent.shaderRGBA[0] = (byte)Com_Clampi( 0, 255, (int)( color[0] * k * 255.0f ) );
	ent.shaderRGBA[1] = (byte)Com_Clampi( 0, 255, (int)( color[1] * k * 255.0f ) );
	ent.shaderRGBA[2] = (byte)Com_Clampi( 0, 255, (int)( color[2] * k * 255.0f ) );
	ent.shaderRGBA[3] = 255;
	re->AddRefEntityToScene( &ent );
}

void SPP_AddStars( const spSector_t *s, const vec3_t cam ) {
	const float tsec = cls.realtime * 0.001f;

	if ( !s )
		return;
	PL_MakeStars();
	for ( const spThing_t &t : s->things ) {
		const vec3_t white = { 1.0f, 1.0f, 1.0f };

		if ( t.kind != SPT_STAR )
			continue;
		// a wide corona, rays turning very slowly, then the bright core
		PL_FarSprite( t.pos, t.size * t.corona, pl_glow, cam, t.color, 0.55f, 0.0f );
		if ( t.rays > 0.01f )
			PL_FarSprite( t.pos, t.size * t.corona * 1.6f, pl_rays, cam, t.color, t.rays * 0.7f, tsec * 0.6f );
		PL_FarSprite( t.pos, t.size * 1.4f, pl_glow, cam, t.color, 1.0f, 0.0f );
		PL_FarSprite( t.pos, t.size * 0.55f, pl_glow, cam, white, 1.0f, 0.0f );
	}
}

/*
===============================================================================

Drawing a planet

===============================================================================
*/

static std::vector<polyVert_t> pl_verts;
static float pl_sun = 1.0f, pl_ambient = 0.12f;	// the sector's (SPP_RenderPlanets)

static void PL_Vert( const vec3_t xyz, float s, float t, const vec3_t rgb, float a ) {
	polyVert_t v;

	VectorCopy( xyz, v.xyz );
	v.st[0] = s;
	v.st[1] = t;
	v.modulate[0] = (byte)Com_Clampi( 0, 255, (int)( rgb[0] * 255.0f ) );
	v.modulate[1] = (byte)Com_Clampi( 0, 255, (int)( rgb[1] * 255.0f ) );
	v.modulate[2] = (byte)Com_Clampi( 0, 255, (int)( rgb[2] * 255.0f ) );
	v.modulate[3] = (byte)Com_Clampi( 0, 255, (int)( a * 255.0f ) );
	pl_verts.push_back( v );
}

static void PL_Flush( qhandle_t shader ) {
	if ( shader && !pl_verts.empty() )
		re->AddPolyToScene( shader, 4, pl_verts.data(), (int)pl_verts.size() / 4 );
	pl_verts.clear();
}

// the sun's way, as seen from the planet: the nearest star's, else one of our own
static void PL_SunDir( const spSector_t *s, const vec3_t at, vec3_t out ) {
	float best = -1.0f;

	VectorSet( out, 0.5f, -0.6f, 0.62f );
	for ( const spThing_t &t : s->things ) {
		const float d = Distance( t.pos, at );

		if ( t.kind == SPT_STAR && ( best < 0.0f || d < best ) ) {
			best = d;
			VectorSubtract( t.pos, at, out );
		}
	}
	VectorNormalize( out );
}

// the planet's axes: its north tilted by tilt (toward its yaw), and turned by spin round it
static void PL_Axes( const spThing_t &t, float spinDeg, vec3_t ax[3] ) {
	vec3_t ang = { t.tilt, t.ang[YAW], 0.0f }, f, l, u, tmp;
	const float sr = DEG2RAD( spinDeg ), c = cosf( sr ), sn = sinf( sr );

	AngleVectors( ang, f, l, u );
	VectorScale( l, -1.0f, l );			// AngleVectors' right, as left
	// turned about up (north)
	VectorScale( f, c, tmp );
	VectorMA( tmp, sn, l, ax[0] );
	VectorScale( l, c, tmp );
	VectorMA( tmp, -sn, f, ax[1] );
	VectorCopy( u, ax[2] );
}

static void PL_SpherePoint( const vec3_t ax[3], float lat, float lon, vec3_t n ) {
	const float cl = cosf( lat );

	for ( int k = 0; k < 3; k++ )
		n[k] = ax[0][k] * cl * cosf( lon ) + ax[1][k] * cl * sinf( lon ) + ax[2][k] * sinf( lat );
}

// a layer of the sphere: radius r round c, lit from sun (unlit: litK 0), its colour by how lit each vertex is
static void PL_Layer( const vec3_t c, float r, const vec3_t ax[3], const vec3_t sun, qhandle_t shader, int kind, float strength ) {
	if ( !shader )
		return;
	for ( int i = 0; i < PL_LAT; i++ ) {
		const float lat0 = M_PI * 0.5f - M_PI * i / PL_LAT, lat1 = M_PI * 0.5f - M_PI * ( i + 1 ) / PL_LAT;

		for ( int j = 0; j < PL_LON; j++ ) {
			const float lon0 = 2.0f * M_PI * j / PL_LON, lon1 = 2.0f * M_PI * ( j + 1 ) / PL_LON;
			const float lats[4] = { lat0, lat0, lat1, lat1 }, lons[4] = { lon0, lon1, lon1, lon0 };
			vec3_t mid, toCam;

			// only the facets that face us
			PL_SpherePoint( ax, ( lat0 + lat1 ) * 0.5f, ( lon0 + lon1 ) * 0.5f, mid );
			VectorMA( c, r, mid, toCam );
			VectorScale( toCam, -1.0f, toCam );
			if ( DotProduct( mid, toCam ) < -0.15f * VectorLength( toCam ) )
				continue;
			for ( int k = 0; k < 4; k++ ) {
				vec3_t n, p, rgb;
				float day;

				PL_SpherePoint( ax, lats[k], lons[k], n );
				VectorMA( c, r, n, p );
				day = Com_Clamp( 0.0f, 1.0f, DotProduct( n, sun ) * 1.2f + 0.08f );
				if ( kind == 0 ) {			// the surface: day and night
					const float l = Q_min( 1.0f, pl_ambient * 0.4f + 0.97f * day * pl_sun );

					VectorSet( rgb, l, l, l );
				} else if ( kind == 1 ) {	// the night lights: where it's dark
					const float l = strength * ( 1.0f - day ) * ( 1.0f - day );

					VectorSet( rgb, l, l, l );
				} else {					// the clouds: lit as the surface
					const float l = Q_min( 1.0f, pl_ambient * 0.55f + 0.95f * day * pl_sun );

					VectorSet( rgb, l, l, l );
				}
				PL_Vert( p, lons[k] / ( 2.0f * M_PI ), ( M_PI * 0.5f - lats[k] ) / M_PI, rgb, 1.0f );
			}
		}
	}
	PL_Flush( shader );
}

// the atmosphere's glow round the limb: drawn on a plane just before the planet's near side, a band
// from inside the limb (faint) to it (bright) to past it (gone), brighter where the sun lights it
static void PL_Atmosphere( const spThing_t &t, const vec3_t c, float r, const vec3_t sun ) {
	vec3_t dir, side, up;
	const float D = VectorLength( c );
	const float front = D - r, rho = front * tanf( asinf( Q_min( 0.999f, r / D ) ) );
	const float radii[4] = { rho * 0.8f, rho * 0.97f, rho * 1.0f, rho * ( 1.0f + t.atmoSize * 2.2f ) };
	const float glow[4] = { 0.0f, 0.55f, 1.0f, 0.0f };

	if ( t.atmoStrength <= 0.01f || !t.hAtmo || D <= r )
		return;
	VectorScale( c, 1.0f / D, dir );
	PerpendicularVector( side, dir );
	CrossProduct( dir, side, up );
	for ( int band = 0; band < 3; band++ ) {
		for ( int sgi = 0; sgi < PL_ATMO_SEGS; sgi++ ) {
			const int js[4] = { sgi, sgi + 1, sgi + 1, sgi };
			const int bs[4] = { band, band, band + 1, band + 1 };

			for ( int k = 0; k < 4; k++ ) {
				const float a = 2.0f * M_PI * js[k] / PL_ATMO_SEGS, ca = cosf( a ), sa = sinf( a );
				vec3_t p, limb, rgb;
				float lit;

				// on the plane through the near side, round its middle
				VectorScale( dir, front, p );
				VectorMA( p, radii[bs[k]] * ca, side, p );
				VectorMA( p, radii[bs[k]] * sa, up, p );
				// how lit that part of the limb is (a little light wraps round: the glow of a backlit planet)
				VectorScale( side, ca, limb );
				VectorMA( limb, sa, up, limb );
				lit = Com_Clamp( 0.0f, 1.0f, DotProduct( limb, sun ) * 0.75f + 0.35f + Q_max( 0.0f, DotProduct( dir, sun ) ) * 0.3f );
				VectorScale( t.atmoColor, t.atmoStrength * glow[bs[k]] * ( 0.15f + 0.85f * lit ), rgb );
				PL_Vert( p, 0.5f, 0.5f, rgb, 1.0f );
			}
		}
	}
	PL_Flush( t.hAtmo );
}

// the rings: an annulus round the planet's equator, tilted by ringTilt; in its shadow, darker
static void PL_Rings( const spThing_t &t, const vec3_t c, float r, const vec3_t ax[3], const vec3_t sun ) {
	const float tilt = DEG2RAD( t.ringTilt - t.tilt ), ct = cosf( tilt ), st = sinf( tilt );
	vec3_t e0, e1;

	if ( !t.rings || !t.hRing )
		return;
	// the ring's plane: the equator's, tilted about the planet's first axis
	VectorCopy( ax[0], e0 );
	VectorScale( ax[1], ct, e1 );
	VectorMA( e1, st, ax[2], e1 );
	for ( int j = 0; j < PL_RING_SEGS; j++ ) {
		const int js[4] = { j, j + 1, j + 1, j };
		const int rs[4] = { 0, 0, 1, 1 };

		for ( int k = 0; k < 4; k++ ) {
			const float a = 2.0f * M_PI * js[k] / PL_RING_SEGS;
			const float rr = r * ( rs[k] ? t.ringOuter : t.ringInner );
			vec3_t off, p, rgb, perp;
			float lit = 0.95f;

			VectorScale( e0, cosf( a ) * rr, off );
			VectorMA( off, sinf( a ) * rr, e1, off );
			VectorAdd( c, off, p );
			// behind the planet from the sun, within its width: its shadow
			if ( DotProduct( off, sun ) < 0.0f ) {
				VectorMA( off, -DotProduct( off, sun ), sun, perp );
				if ( VectorLength( perp ) < r )
					lit = 0.18f;
			}
			VectorSet( rgb, lit, lit, lit );
			PL_Vert( p, rs[k] ? 0.999f : 0.001f, 0.5f, rgb, 1.0f );
		}
	}
	PL_Flush( t.hRing );
}

typedef struct {
	spThing_t	*t;
	vec3_t		pos;
	float		dist;
} plDraw_t;

// skyScene: a ship map's sky (each planet a sky pass of its own over what's there), else the view's passes
void SPP_RenderPlanets( const spSector_t *s, const vec3_t cam, refdef_t *view, spThing_t *ghost, const vec3_t ghostPos, qboolean skyScene ) {
	std::vector<plDraw_t> list;
	const float tmin = cls.realtime / 60000.0f;		// minutes

	if ( !s )
		return;
	// lit as the sector's ships are: its sun's strength, its ambient on the night side
	pl_sun = Com_Clamp( 0.3f, 1.4f, s->sun > 0.0f ? s->sun : 1.0f );
	pl_ambient = Com_Clamp( 0.0f, 0.5f, s->ambient > 0.0f ? s->ambient : 0.12f );
	for ( const spThing_t &t : s->things ) {
		if ( t.kind == SPT_PLANET ) {
			plDraw_t d = { (spThing_t *)&t, { t.pos[0], t.pos[1], t.pos[2] }, Distance( t.pos, cam ) };

			list.push_back( d );
		}
	}
	if ( ghost ) {
		plDraw_t d = { ghost, { ghostPos[0], ghostPos[1], ghostPos[2] }, Distance( ghostPos, cam ) };

		list.push_back( d );
	}
	std::sort( list.begin(), list.end(), []( const plDraw_t &a, const plDraw_t &b ) { return a.dist > b.dist; } );
	for ( plDraw_t &d : list ) {
		spThing_t &t = *d.t;
		vec3_t rel, c, ax[3], sun;
		float dist, extent, D, k, r;

		if ( t.look != PL_Key( t ) )
			PL_Make( t );
		if ( !t.hSurface )
			continue;
		VectorSubtract( d.pos, cam, rel );
		dist = VectorNormalize( rel );
		// drawn as far as it can be and still be in view whole, as big as it really is there
		extent = Q_max( 1.0f + t.atmoSize * 2.2f, t.rings ? t.ringOuter : 1.0f );
		dist = Q_max( dist, t.size * 1.08f );
		D = PL_FAR / ( 1.0f + extent * t.size / dist );
		k = D / dist;
		r = t.size * k;
		VectorScale( rel, D, c );
		PL_SunDir( s, d.pos, sun );
		PL_Axes( t, t.spin * tmin * 360.0f / 60.0f, ax );

		if ( skyScene )
			re->ext.SkySceneMark();
		else
			re->ClearScene();
		{
			vec3_t cax[3];

			PL_Layer( c, r, ax, sun, t.hSurface, 0, 1.0f );
			if ( t.hLights )
				PL_Layer( c, r, ax, sun, t.hLights, 1, Q_min( 1.0f, t.lights * 1.4f ) );
			if ( t.hClouds ) {
				// the clouds a little higher, turning a little faster
				PL_Axes( t, t.spin * tmin * 360.0f / 60.0f * 1.35f + 40.0f, cax );
				PL_Layer( c, r * 1.012f, cax, sun, t.hClouds, 2, 1.0f );
			}
		}
		PL_Atmosphere( t, c, r, sun );
		PL_Rings( t, c, r, ax, sun );
		if ( skyScene ) {
			view->rdflags |= RDF_SKYKEEPCOLOR;
			re->ext.RenderSkyScene( view );
		} else {
			re->RenderScene( view );
		}
	}
	if ( !skyScene )
		re->ClearScene();
}
