/*
===========================================================================
Copyright (C) 2026 OpenJK-rpmod contributors

This file is part of the OpenJK-rpmod source code.

OpenJK-rpmod is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as published
by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

// cl_spacelook.cpp -- OpenJK-rpmod: how space looks
//
// The sun's light: the models of space's scenes lit by the sector's nearest star (re->ext.SpaceLight),
// its colour from one side, the dark side dark but for the sector's ambient (tinted by its nebula).
// The nebula: each sector's own, made by the game from its look (its colours, how much, its seed): six
// sky faces of 3D noise, a face a frame, drawn over the stars. The sun's glare when it's in view (hidden
// behind what's solid), flare ghosts across the screen; dust drifting round the ship, lit by the sun; and
// the haze of a planet's atmosphere flown into. The nebula's clouds round the ship, flown through (puffs
// placed by noise, the same for everyone); the ships' light shells (drawn again, lit by the nebula's glow
// and round their edges: RF_SPACEFILL, RF_SPACERIM); a soft glow round bright things; fine stars.

#include "cl_space.h"
#include "cl_space_local.h"
#include <map>
#include <string>
#include <algorithm>
#include <vector>

#define NB_SIZE			256			// a nebula face's pixels across
#define DUST_COUNT		60
#define DUST_BOX		2500.0f		// the motes fill a box this big round the camera
#define CL_PUFF_PX		128			// a cloud puff's pixels across
#define CL_PUFF_KINDS	4			// puffs of different shapes
#define CL_CELL			8000.0f		// the clouds are made in cells this big round the camera
#define CL_CELLS		4			// that many cells each way
#define CL_RANGE		( CL_CELL * CL_CELLS )
#define CL_SCALE		45000.0f	// how big a cloud is: the noise's scale
#define CL_MAX			140			// puffs drawn at most

typedef struct {
	vec3_t		dir, color;			// toward the nebula's brightest, and its colour there (its brightest 1)
} nbFill_t;

typedef struct {
	qhandle_t	faces[6];
	int			made;				// faces made so far
	std::vector<byte>	px;
} nbMade_t;

static struct {
	std::map<std::string, nbMade_t>	nebulae;
	std::map<std::string, nbFill_t>	fills;
	qhandle_t	hShellFill, hShellRim;
	qboolean	shellReady;
	cvar_t		*shipLightCvar, *haloCvar;
	float		glare;				// the glare's strength, eased in and out (hidden behind something)
	int			lastFrame;
	qhandle_t	hGlow, hRing, hStars;
	qboolean	texReady;
	cvar_t		*glareCvar, *cloudsCvar;
	qhandle_t	hPuff[CL_PUFF_KINDS];
	qboolean	puffReady;
} lk;

void SLK_Forget( void ) {
	lk.nebulae.clear();
	lk.fills.clear();
	lk.texReady = qfalse;
	lk.shellReady = qfalse;
	lk.puffReady = qfalse;
}

static void SLK_Textures( void ) {
	if ( lk.texReady )
		return;
	lk.texReady = qtrue;
	SG_Textures( &lk.hGlow, &lk.hRing, &lk.hStars );
}

/*
===============================================================================

The sun's light

===============================================================================
*/

void SLK_SunOf( const spSector_t *s, const vec3_t at, vec3_t dir, vec3_t color ) {
	float best = -1.0f;

	VectorSet( dir, 0.5f, -0.6f, 0.62f );		// no star: a sun of our own
	VectorSet( color, 1.0f, 0.95f, 0.85f );
	if ( s ) {
		for ( const spThing_t &t : s->things ) {
			const float d = Distance( t.pos, at );

			if ( t.kind == SPT_STAR && ( best < 0.0f || d < best ) ) {
				best = d;
				VectorSubtract( t.pos, at, dir );
				VectorCopy( t.color, color );
			}
		}
	}
	VectorNormalize( dir );
}

static const nbFill_t &SLK_FillOf( const spSector_t *s );

void SLK_Light( const spSector_t *s, const vec3_t cam ) {
	vec3_t dir, color, ambient, directed;
	float amb, sun, neb;

	if ( !re->ext.SpaceLight || !s )
		return;
	SLK_SunOf( s, cam, dir, color );
	amb = s->ambient > 0.0f ? s->ambient : 0.12f;
	sun = s->sun > 0.0f ? s->sun : 1.0f;
	neb = Com_Clamp( 0.0f, 1.0f, s->nebula );
	// the light between the stars: faint, tinted by the nebula as much as there is of it
	for ( int k = 0; k < 3; k++ ) {
		ambient[k] = amb * ( ( 1.0f - neb * 0.6f ) * 0.9f + neb * 0.6f * ( s->nebulaColor[k] * 0.7f + s->nebulaAccent[k] * 0.3f ) * 1.4f );
		// the sun: its colour, a little whiter (a star's colour is its glow's: its light is paler)
		directed[k] = Com_Clamp( 0.0f, 1.0f, ( color[k] * 0.55f + 0.45f ) * sun * 0.92f );
	}
	re->ext.SpaceLight( ambient, directed, dir );

	// the ships' second lights (SLK_Shells): the nebula's glow from where it's brightest, more inside
	// its clouds, and a rim round their edges on that side
	if ( SLK_Shells( NULL, NULL ) ) {
		const nbFill_t &f = SLK_FillOf( s );
		const float here = SLK_CloudAt( s, cam );
		const float k = Q_min( 1.0f, 0.15f + 0.85f * neb + 0.6f * here );
		vec3_t fill, rim;

		for ( int i = 0; i < 3; i++ ) {
			fill[i] = f.color[i] * k;
			rim[i] = ( f.color[i] * 0.6f + ( color[i] * 0.5f + 0.5f ) * 0.4f ) * Q_min( 1.0f, 0.4f + 0.7f * neb + 0.4f * here );
		}
		re->ext.SpaceShellLight( fill, f.dir, rim );
	}
}

void SLK_LightOff( void ) {
	if ( re->ext.SpaceLight )
		re->ext.SpaceLight( NULL, NULL, NULL );
	if ( re->ext.SpaceShellLight )
		re->ext.SpaceShellLight( NULL, NULL, NULL );
}

/*
===============================================================================

The nebula: six sky faces made from the sector's look

===============================================================================
*/

static float SLK_Smooth( float a, float b, float x ) {
	const float t = Com_Clamp( 0.0f, 1.0f, ( x - a ) / ( b - a ) );

	return t * t * ( 3.0f - 2.0f * t );
}

// the nebula's colour toward d (a unit vector), from 3D noise there (so the sky faces meet)
static void SLK_NebulaAt( const spSector_t *s, const vec3_t d, float *rgb ) {
	const unsigned seed = s->nebulaSeed ? s->nebulaSeed : 7u;
	const float amount = Com_Clamp( 0.0f, 1.0f, s->nebula );
	double wx, wy, wz, cloud, lanes, mix, knot;
	float r, g, b, a;

	// warped: the clouds billow and stream rather than blot
	wx = d[0] * 1.6 + SPP_Noise( d[0] * 1.3, d[1] * 1.3, d[2] * 1.3, 3, seed + 11u ) * 1.4;
	wy = d[1] * 1.6 + SPP_Noise( d[0] * 1.3 + 5.2, d[1] * 1.3, d[2] * 1.3, 3, seed + 12u ) * 1.4;
	wz = d[2] * 1.6 + SPP_Noise( d[0] * 1.3, d[1] * 1.3 + 9.1, d[2] * 1.3, 3, seed + 13u ) * 1.4;
	cloud = SPP_Noise( wx, wy, wz, 5, seed );
	cloud = SLK_Smooth( 0.42f, 0.82f, (float)cloud );
	// a band across the sky where it gathers, as a galaxy's plane
	cloud *= 0.35 + 0.65 * SLK_Smooth( 0.75f, 0.0f, fabsf( d[2] * 0.8f + (float)SPP_Noise( d[0] * 2.0, d[1] * 2.0, d[2], 2, seed + 3u ) * 0.6f - 0.3f ) );
	// dark lanes of dust through it
	lanes = SPP_Noise( wx * 3.0, wy * 3.0, wz * 3.0, 4, seed + 21u );
	cloud *= 1.0 - 0.75 * SLK_Smooth( 0.55f, 0.75f, (float)lanes );
	// its two colours, and bright knots where gas glows
	mix = SLK_Smooth( 0.3f, 0.7f, (float)SPP_Noise( d[0] * 1.8, d[1] * 1.8, d[2] * 1.8, 3, seed + 31u ) );
	knot = pow( SPP_Noise( d[0] * 6.0, d[1] * 6.0, d[2] * 6.0, 2, seed + 41u ), 6.0 ) * cloud * 3.0;
	a = (float)( cloud * 0.9 + knot * 0.7 ) * amount;
	r = ( s->nebulaColor[0] * ( 1.0f - (float)mix ) + s->nebulaAccent[0] * (float)mix ) * a + (float)knot * amount * 0.25f;
	g = ( s->nebulaColor[1] * ( 1.0f - (float)mix ) + s->nebulaAccent[1] * (float)mix ) * a + (float)knot * amount * 0.22f;
	b = ( s->nebulaColor[2] * ( 1.0f - (float)mix ) + s->nebulaAccent[2] * (float)mix ) * a + (float)knot * amount * 0.25f;
	rgb[0] = r;
	rgb[1] = g;
	rgb[2] = b;
}

// one face's pixels: each a direction from the middle, its colour the nebula's that way
static void SLK_MakeFace( const spSector_t *s, int face, std::vector<byte> &px ) {
	px.assign( NB_SIZE * NB_SIZE * 4, 0 );
	for ( int y = 0; y < NB_SIZE; y++ ) {
		for ( int x = 0; x < NB_SIZE; x++ ) {
			// the face's s and t (as SP_AddBox draws it: t flipped)
			const float fs = ( x + 0.5f ) / NB_SIZE * 2.0f - 1.0f, ft = 1.0f - ( y + 0.5f ) / NB_SIZE * 2.0f;
			vec3_t d;
			float r, g, b, rgb[3];
			byte *p = &px[( y * NB_SIZE + x ) * 4];

			SPB_SkyVec( fs, ft, face, d );
			VectorNormalize( d );
			SLK_NebulaAt( s, d, rgb );
			r = rgb[0];
			g = rgb[1];
			b = rgb[2];
			p[0] = (byte)Com_Clampi( 0, 255, (int)( r * 255.0f ) );
			p[1] = (byte)Com_Clampi( 0, 255, (int)( g * 255.0f ) );
			p[2] = (byte)Com_Clampi( 0, 255, (int)( b * 255.0f ) );
			p[3] = 255;
		}
	}
}

const qhandle_t *SLK_Nebula( const spSector_t *s ) {
	char key[160], name[64];

	if ( !s || s->nebula <= 0.01f || !re->ext.CreateImageRGBA || !re->ext.MakeShader )
		return NULL;
	Com_sprintf( key, sizeof( key ), "%.2f|%.2f,%.2f,%.2f|%.2f,%.2f,%.2f|%u", s->nebula, s->nebulaColor[0], s->nebulaColor[1], s->nebulaColor[2],
		s->nebulaAccent[0], s->nebulaAccent[1], s->nebulaAccent[2], s->nebulaSeed );
	nbMade_t &n = lk.nebulae[key];

	if ( n.made < 6 ) {
		// a face this frame
		const unsigned h = (unsigned)Com_HashKey( key, 1 << 30 );

		SLK_MakeFace( s, n.made, n.px );
		Com_sprintf( name, sizeof( name ), "*rpmod_neb_%08x_%i", h, n.made );
		re->ext.CreateImageRGBA( name, n.px.data(), NB_SIZE, NB_SIZE, qtrue );
		n.faces[n.made] = SPP_Shader( va( "rpmod/neb_%08x_%i", h, n.made ),
			va( "cull none\nnopicmip\nsort sky\n{\nclampmap %s\nblendFunc add\nrgbGen identity\n}", name ) );
		n.made++;
		if ( n.made == 6 )
			n.px.clear();
		return NULL;
	}
	return n.faces;
}

// where the sector's nebula is brightest, and its colour there: the ships' fill light. Worked out once
// a look, from the sky's own colours in a few hundred directions
static const nbFill_t &SLK_FillOf( const spSector_t *s ) {
	char key[160];

	Com_sprintf( key, sizeof( key ), "%.2f|%.2f,%.2f,%.2f|%.2f,%.2f,%.2f|%u", s->nebula, s->nebulaColor[0], s->nebulaColor[1], s->nebulaColor[2],
		s->nebulaAccent[0], s->nebulaAccent[1], s->nebulaAccent[2], s->nebulaSeed );
	auto it = lk.fills.find( key );

	if ( it != lk.fills.end() )
		return it->second;
	nbFill_t &f = lk.fills[key];
	vec3_t sum = { 0, 0, 0 }, col = { 0, 0, 0 };
	const int n = 384;

	for ( int i = 0; i < n; i++ ) {
		// spread evenly over the sphere
		const float z = 1.0f - ( i + 0.5f ) * 2.0f / n, r = sqrtf( Q_max( 0.0f, 1.0f - z * z ) ), a = i * 2.39996323f;
		const vec3_t d = { r * cosf( a ), r * sinf( a ), z };
		float rgb[3];

		SLK_NebulaAt( s, d, rgb );
		const float w = rgb[0] + rgb[1] + rgb[2];

		// the brightest count most
		VectorMA( sum, w * w, d, sum );
		VectorMA( col, w, rgb, col );
	}
	const float m = Q_max( col[0], Q_max( col[1], col[2] ) );

	if ( VectorNormalize( sum ) < 1e-4f || m <= 1e-4f ) {
		// no nebula: a faint cool light from the side away from the sun
		vec3_t sun, sunColor;

		SLK_SunOf( s, vec3_origin, sun, sunColor );
		VectorScale( sun, -1.0f, f.dir );
		VectorSet( f.color, 0.55f, 0.65f, 0.9f );
	} else {
		VectorCopy( sum, f.dir );
		VectorScale( col, 1.0f / m, f.color );
	}
	return f;
}

/*
===============================================================================

Ships' light shells: drawn again, lit by the nebula's glow and round their edges

===============================================================================
*/

// the soft glow round bright things (engines, bolts, blasts): what bloom would spill, for everyone
qhandle_t SLK_Halo( void ) {
	if ( !lk.haloCvar )
		lk.haloCvar = Cvar_Get( "cl_spaceGlow", "1", CVAR_ARCHIVE_ND, "Space: a soft glow round engines, bolts and blasts" );
	if ( !lk.haloCvar->integer )
		return 0;
	SLK_Textures();
	return lk.hGlow;
}

qboolean SLK_Shells( qhandle_t *fill, qhandle_t *rim ) {
	if ( !lk.shipLightCvar )
		lk.shipLightCvar = Cvar_Get( "cl_spaceShipLight", "1", CVAR_ARCHIVE_ND, "Space: ships lit by the nebula's glow and round their edges, as well as by the sun" );
	if ( !lk.shipLightCvar->integer || !re->ext.SpaceShellLight || !re->ext.MakeShader )
		return qfalse;
	if ( !lk.shellReady ) {
		lk.shellReady = qtrue;
		// the fill brightens the hull in its colour (its own colours under it); the rim adds light
		lk.hShellFill = SPP_Shader( "rpmod/shell_fill", "nopicmip\npolygonOffset\nsort nearest\n{\nmap $whiteimage\nblendFunc GL_DST_COLOR GL_ONE\nrgbGen lightingDiffuse\n}" );
		lk.hShellRim = SPP_Shader( "rpmod/shell_rim", "nopicmip\npolygonOffset\nsort nearest\n{\nmap $whiteimage\nblendFunc GL_ONE GL_ONE\nrgbGen lightingDiffuse\n}" );
	}
	if ( !lk.hShellFill || !lk.hShellRim )
		return qfalse;
	if ( fill )
		*fill = lk.hShellFill;
	if ( rim )
		*rim = lk.hShellRim;
	return qtrue;
}

/*
===============================================================================

Dust: motes drifting round the camera, lit by the sun

===============================================================================
*/

void SLK_AddDust( const spSector_t *s, const vec3_t cam ) {
	vec3_t sun, color, fwd;
	unsigned seed = 19937u;
	const float tsec = cls.realtime * 0.001f;

	SLK_Textures();
	if ( !s || !lk.hGlow )
		return;
	SLK_SunOf( s, cam, sun, color );
	{
		vec3_t c, axis[3];
		float fx, fy;

		if ( !SPB_View( c, axis, &fx, &fy ) )
			return;
		VectorCopy( axis[0], fwd );
	}
	// lit from behind (looking toward the sun) they shine; with it behind us, they're faint
	const float back = 0.25f + 0.75f * Q_max( 0.0f, DotProduct( fwd, sun ) );
	const float neb = Com_Clamp( 0.0f, 1.0f, s->nebula );

	for ( int i = 0; i < DUST_COUNT; i++ ) {
		vec3_t at;
		float k;

		// each in its cell of a box that moves with the camera: as we fly they stream past
		for ( int a = 0; a < 3; a++ ) {
			seed = seed * 1664525u + 1013904223u;
			const float base = ( seed >> 8 ) / 16777216.0f * DUST_BOX + tsec * 6.0f * ( a == 2 ? 0.3f : 1.0f );

			at[a] = cam[a] + fmodf( base - cam[a] + DUST_BOX * 1000.0f, DUST_BOX ) - DUST_BOX * 0.5f;
		}
		seed = seed * 1664525u + 1013904223u;
		k = 0.5f + ( seed >> 8 ) / 16777216.0f;
		// fainter near the edge of the box, so they don't pop in
		const float edge = 1.0f - Distance( at, cam ) / ( DUST_BOX * 0.75f );

		if ( edge <= 0.0f )
			continue;
		const byte rgba[4] = {
			(byte)Com_Clampi( 0, 255, (int)( ( color[0] * ( 1.0f - neb * 0.4f ) + s->nebulaColor[0] * neb * 0.4f ) * 110 * back * edge * k ) ),
			(byte)Com_Clampi( 0, 255, (int)( ( color[1] * ( 1.0f - neb * 0.4f ) + s->nebulaColor[1] * neb * 0.4f ) * 110 * back * edge * k ) ),
			(byte)Com_Clampi( 0, 255, (int)( ( color[2] * ( 1.0f - neb * 0.4f ) + s->nebulaColor[2] * neb * 0.4f ) * 110 * back * edge * k ) ), 255 };

		SPB_AddSprite( at, cam, 4.0f + 6.0f * k, lk.hGlow, rgba );
	}
}

/*
===============================================================================

Fine stars: faint points about a pixel across, over the sky's own (its texture blurs them)

===============================================================================
*/

#define FS_COUNT		900

static float SLK_HashF( unsigned *h );

void SLK_AddFineStars( const spSector_t *s, const vec3_t cam ) {
	static struct {
		vec3_t	dir;
		byte	rgb[3];
		float	size, phase;
	} stars[FS_COUNT];
	static unsigned madeFor;
	static qboolean made;
	vec3_t c, axis[3];
	float fx, fy;

	if ( !s || !SPB_View( c, axis, &fx, &fy ) )
		return;
	SLK_Textures();
	if ( !lk.hGlow || cls.glconfig.vidWidth <= 0 )
		return;
	const unsigned seed = ( s->nebulaSeed ? s->nebulaSeed : 7u ) * 2654435761u + 12345u;

	if ( !made || madeFor != seed ) {
		unsigned h = seed;

		made = qtrue;
		madeFor = seed;
		for ( int i = 0; i < FS_COUNT; i++ ) {
			const float z = SLK_HashF( &h ) * 2.0f - 1.0f, a = SLK_HashF( &h ) * 6.2831853f, r = sqrtf( 1.0f - z * z );
			const float b = 0.18f + 0.82f * powf( SLK_HashF( &h ), 3.0f ), hue = SLK_HashF( &h );
			// mostly white, some blue, some warm
			const float tint[3] = { hue < 0.25f ? 0.75f : hue > 0.8f ? 1.0f : 0.95f, hue > 0.8f ? 0.85f : 0.92f, hue < 0.25f ? 1.0f : hue > 0.8f ? 0.65f : 0.95f };

			VectorSet( stars[i].dir, r * cosf( a ), r * sinf( a ), z );
			for ( int k = 0; k < 3; k++ )
				stars[i].rgb[k] = (byte)( 255.0f * b * tint[k] );
			stars[i].size = b > 0.75f ? 1.6f : 1.0f;
			stars[i].phase = SLK_HashF( &h ) * 6.2831853f;
		}
	}
	// a pixel's angle, so they stay that size whatever the screen
	const float far = 1.0e7f, px = far * tanf( DEG2RAD( fx ) / cls.glconfig.vidWidth );
	const float tsec = cls.realtime * 0.001f;

	for ( int i = 0; i < FS_COUNT; i++ ) {
		vec3_t at;
		byte rgba[4];

		// only those in view (a margin for the wide screen's corners)
		if ( DotProduct( stars[i].dir, axis[0] ) < 0.35f )
			continue;
		const float tw = 0.8f + 0.2f * sinf( tsec * ( 1.3f + ( i & 7 ) * 0.4f ) + stars[i].phase );

		VectorMA( cam, far, stars[i].dir, at );
		for ( int k = 0; k < 3; k++ )
			rgba[k] = (byte)( stars[i].rgb[k] * tw );
		rgba[3] = 255;
		SPB_AddSprite( at, cam, px * 1.4f * stars[i].size, lk.hGlow, rgba );
	}
}

/*
===============================================================================

Clouds: the nebula round the ship, soft puffs it flies past and through

===============================================================================
*/

// the puffs' looks: a soft round glow broken up by noise, each kind its own
static void SLK_PuffTextures( void ) {
	std::vector<byte> px;

	if ( lk.puffReady )
		return;
	lk.puffReady = qtrue;
	memset( lk.hPuff, 0, sizeof( lk.hPuff ) );
	if ( !re->ext.CreateImageRGBA || !re->ext.MakeShader )
		return;
	px.assign( CL_PUFF_PX * CL_PUFF_PX * 4, 0 );
	for ( int k = 0; k < CL_PUFF_KINDS; k++ ) {
		const unsigned seed = 4211u + k * 97u;
		char name[64];

		for ( int y = 0; y < CL_PUFF_PX; y++ ) {
			for ( int x = 0; x < CL_PUFF_PX; x++ ) {
				const double u = ( x + 0.5 ) / CL_PUFF_PX * 2.0 - 1.0, v = ( y + 0.5 ) / CL_PUFF_PX * 2.0 - 1.0;
				// the edge pushed in and out by noise, so it isn't round
				const double edge = 0.62 + 0.38 * SPP_Noise( cos( atan2( v, u ) ) * 1.3 + k * 3.0, sin( atan2( v, u ) ) * 1.3, k * 1.7, 3, seed + 5u );
				const double r = sqrt( u * u + v * v ) / edge;
				double a = r < 1.0 ? pow( 1.0 - r, 1.6 ) : 0.0;
				byte *p = &px[( y * CL_PUFF_PX + x ) * 4];

				// billows inside it
				a *= 0.35 + 0.9 * SLK_Smooth( 0.25f, 0.8f, (float)SPP_Noise( u * 2.2 + k * 5.0, v * 2.2, k * 2.3, 4, seed ) );
				// and the edge of the texture black, whatever the noise
				a *= SLK_Smooth( 1.0f, 0.9f, (float)Q_max( fabs( u ), fabs( v ) ) );
				p[0] = p[1] = p[2] = (byte)Com_Clampi( 0, 255, (int)( a * 255.0 ) );
				p[3] = 255;
			}
		}
		Com_sprintf( name, sizeof( name ), "*rpmod_cloud_%i", k );
		re->ext.CreateImageRGBA( name, px.data(), CL_PUFF_PX, CL_PUFF_PX, qtrue );
		lk.hPuff[k] = SPP_Shader( va( "rpmod/cloud_%i", k ), va( "cull none\nnopicmip\n{\nclampmap %s\nblendFunc add\nrgbGen vertex\n}", name ) );
	}
}

static unsigned SLK_Hash( int x, int y, int z, unsigned seed ) {
	unsigned h = seed * 0x9E3779B1u ^ (unsigned)x * 0x85EBCA77u ^ (unsigned)y * 0xC2B2AE3Du ^ (unsigned)z * 0x27D4EB2Fu;

	h ^= h >> 15;
	h *= 0x2C1B3C6Du;
	h ^= h >> 12;
	h *= 0x297A2D39u;
	h ^= h >> 15;
	return h;
}

static float SLK_HashF( unsigned *h ) {
	*h = *h * 1664525u + 1013904223u;
	return ( *h >> 8 ) / 16777216.0f;
}

float SLK_CloudAt( const spSector_t *s, const vec3_t at ) {
	const float amount = s ? Com_Clamp( 0.0f, 1.0f, s->nebula ) : 0.0f;
	const unsigned seed = s && s->nebulaSeed ? s->nebulaSeed : 7u;

	if ( amount <= 0.01f )
		return 0.0f;
	// thicker nebulae: more of the sector clouded, and thicker
	const float n = (float)SPP_Noise( at[0] / CL_SCALE, at[1] / CL_SCALE, at[2] / ( CL_SCALE * 0.6f ), 3, seed + 51u );
	const float from = 0.58f - 0.28f * amount;

	return SLK_Smooth( from, from + 0.2f, n ) * ( 0.4f + 0.6f * amount );
}

void SLK_AddClouds( const spSector_t *s, const vec3_t cam ) {
	struct puff_t {
		vec3_t	at;
		float	radius, rot, d;
		byte	rgba[4];
		int		kind;
	};
	static std::vector<puff_t> puffs;
	vec3_t sun, sunColor, fwd, c, axis[3];
	float fx, fy;
	int base[3];

	if ( !lk.cloudsCvar )
		lk.cloudsCvar = Cvar_Get( "cl_spaceClouds", "1", CVAR_ARCHIVE_ND, "Space: the nebula's clouds round the ship (0 off, for slower PCs)" );
	if ( !s || !lk.cloudsCvar->integer || s->nebula <= 0.01f || !SPB_View( c, axis, &fx, &fy ) )
		return;
	SLK_PuffTextures();
	if ( !lk.hPuff[0] )
		return;
	VectorCopy( axis[0], fwd );
	SLK_SunOf( s, cam, sun, sunColor );
	const unsigned seed = s->nebulaSeed ? s->nebulaSeed : 7u;

	puffs.clear();
	for ( int a = 0; a < 3; a++ )
		base[a] = (int)floorf( cam[a] / CL_CELL );
	for ( int cx = -CL_CELLS; cx <= CL_CELLS; cx++ )
	for ( int cy = -CL_CELLS; cy <= CL_CELLS; cy++ )
	for ( int cz = -CL_CELLS; cz <= CL_CELLS; cz++ ) {
		const int ix = base[0] + cx, iy = base[1] + cy, iz = base[2] + cz;
		const vec3_t mid = { ( ix + 0.5f ) * CL_CELL, ( iy + 0.5f ) * CL_CELL, ( iz + 0.5f ) * CL_CELL };
		vec3_t rel;

		// the cell out of range, or well behind us: none of it shows
		VectorSubtract( mid, cam, rel );
		const float dm = VectorLength( rel );

		if ( dm > CL_RANGE + CL_CELL || ( DotProduct( rel, fwd ) < -CL_CELL * 1.5f ) )
			continue;
		const float thick = SLK_CloudAt( s, mid );

		if ( thick <= 0.02f )
			continue;
		unsigned h = SLK_Hash( ix, iy, iz, seed );
		const int count = 1 + (int)( thick * 2.5f );

		for ( int i = 0; i < count; i++ ) {
			puff_t p;
			vec3_t to;

			for ( int k = 0; k < 3; k++ )
				p.at[k] = ( ( k == 0 ? ix : k == 1 ? iy : iz ) + SLK_HashF( &h ) ) * CL_CELL;
			p.radius = 2600.0f + 4200.0f * SLK_HashF( &h ) * ( 0.6f + 0.4f * thick );
			p.rot = SLK_HashF( &h ) * 360.0f;
			p.kind = (int)( SLK_HashF( &h ) * CL_PUFF_KINDS ) % CL_PUFF_KINDS;
			const float mix = SLK_HashF( &h ), bright = 0.55f + 0.45f * SLK_HashF( &h );

			VectorSubtract( p.at, cam, to );
			p.d = VectorNormalize( to );
			// out at the range's edge they fade in; flown into, they thin away round us
			float k = 1.0f - SLK_Smooth( CL_RANGE * 0.7f, CL_RANGE, p.d );

			k *= SLK_Smooth( p.radius * 0.25f, p.radius * 1.1f, p.d );
			// off the view's side: not drawn (big ones reach in, so a wide margin)
			if ( k <= 0.01f || DotProduct( to, fwd ) * p.d < -p.radius )
				continue;
			// the sun shines through them more than off them
			k *= ( 0.75f + 0.45f * Q_max( 0.0f, DotProduct( to, sun ) ) ) * bright * sqrtf( thick );
			for ( int j = 0; j < 3; j++ ) {
				const float col = s->nebulaColor[j] * ( 1.0f - mix ) + s->nebulaAccent[j] * mix;

				p.rgba[j] = (byte)Com_Clampi( 0, 255, (int)( ( col * 0.85f + sunColor[j] * 0.15f ) * 300.0f * k ) );
			}
			p.rgba[3] = 255;
			puffs.push_back( p );
		}
	}
	// the nearest, if there are too many (the far ones are faint anyway)
	if ( puffs.size() > CL_MAX ) {
		std::nth_element( puffs.begin(), puffs.begin() + CL_MAX, puffs.end(), []( const puff_t &a, const puff_t &b ) { return a.d < b.d; } );
		puffs.resize( CL_MAX );
	}
	for ( const puff_t &p : puffs )
		SPB_AddSpriteTurned( p.at, cam, p.radius, lk.hPuff[p.kind], p.rgba, p.rot );
}

/*
===============================================================================

Over the view: the sun's glare, a planet's haze

===============================================================================
*/

// the ray from cam toward dir meets something solid of the sector, short of the star
static qboolean SLK_Hidden( const spSector_t *s, const vec3_t cam, const vec3_t dir, float starDist ) {
	for ( const spThing_t &t : s->things ) {
		float r = t.kind == SPT_PLANET ? t.size : t.kind == SPT_STAR ? 0.0f : t.solid;
		vec3_t rel;
		float along, miss;

		if ( r <= 0.0f || t.kind == SPT_FIELD )
			continue;
		VectorSubtract( t.pos, cam, rel );
		along = DotProduct( rel, dir );
		if ( along <= 0.0f || along >= starDist )
			continue;
		miss = VectorLengthSquared( rel ) - along * along;
		if ( miss < r * r )
			return qtrue;
	}
	return qfalse;
}

static void SLK_Glow( float x, float y, float h, qhandle_t shader, const vec3_t rgb, float k ) {
	const float w = h * ( cls.glconfig.vidHeight / (float)SCREEN_HEIGHT ) * ( SCREEN_WIDTH / (float)cls.glconfig.vidWidth );
	const vec4_t c = { Q_min( 1.0f, rgb[0] * k ), Q_min( 1.0f, rgb[1] * k ), Q_min( 1.0f, rgb[2] * k ), 1.0f };

	if ( !shader || k <= 0.003f )
		return;
	re->SetColor( c );
	re->DrawStretchPic( x - w * 0.5f, y - h * 0.5f, w, h, 0, 0, 1, 1, shader );
	re->SetColor( NULL );
}

void SLK_Draw2D( const spSector_t *s ) {
	vec3_t cam, axis[3], sun, color;
	float fovX, fovY, dt;

	if ( !s || !SPB_View( cam, axis, &fovX, &fovY ) )
		return;
	SLK_Textures();
	if ( !lk.glareCvar )
		lk.glareCvar = Cvar_Get( "cl_spaceGlare", "1", CVAR_ARCHIVE_ND, "Space: the sun's glare and lens flare when it's in view" );
	dt = Com_Clamp( 0.0f, 0.1f, ( cls.realtime - lk.lastFrame ) * 0.001f );
	lk.lastFrame = cls.realtime;

	// the haze of a planet's atmosphere, flown into: its colour over the view, more the nearer and the more it fills it
	for ( const spThing_t &t : s->things ) {
		vec3_t rel;
		float d, k;

		if ( t.kind != SPT_PLANET || t.size <= 0.0f )
			continue;
		VectorSubtract( t.pos, cam, rel );
		d = VectorNormalize( rel );
		k = 1.0f - ( d - t.size ) / ( t.size * 0.6f );
		if ( k <= 0.0f )
			continue;
		k = Com_Clamp( 0.0f, 1.0f, k ) * ( 0.5f + 0.5f * Q_max( 0.0f, DotProduct( rel, axis[0] ) ) ) * t.atmoStrength;
		{
			const vec4_t c = { t.atmoColor[0], t.atmoColor[1], t.atmoColor[2], 0.25f * k };

			SCR_FillRect( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, c );
		}
	}

	// the sun's glare
	if ( !lk.glareCvar->integer )
		return;
	{
		float starDist = 1e9f, best = -1.0f, f, sx, sy, want;
		const spThing_t *star = NULL;

		for ( const spThing_t &t : s->things ) {
			const float d = Distance( t.pos, cam );

			if ( t.kind == SPT_STAR && ( best < 0.0f || d < best ) ) {
				best = d;
				star = &t;
			}
		}
		if ( !star )
			return;
		VectorSubtract( star->pos, cam, sun );
		starDist = VectorNormalize( sun );
		VectorCopy( star->color, color );
		f = DotProduct( sun, axis[0] );
		want = SLK_Hidden( s, cam, sun, starDist ) ? 0.0f : 1.0f;
		lk.glare += Com_Clamp( -dt * 6.0f, dt * 6.0f, want - lk.glare );
		if ( lk.glare <= 0.01f || f <= 0.05f )
			return;
		// where it is on the screen
		sx = SCREEN_WIDTH * 0.5f * ( 1.0f - DotProduct( sun, axis[1] ) / f / tanf( DEG2RAD( fovX * 0.5f ) ) );
		sy = SCREEN_HEIGHT * 0.5f * ( 1.0f - DotProduct( sun, axis[2] ) / f / tanf( DEG2RAD( fovY * 0.5f ) ) );
		{
			// looking at it: the view washed in its light
			const float wash = powf( Q_max( 0.0f, f ), 24.0f ) * 0.12f * lk.glare;
			const vec4_t c = { color[0] * 0.6f + 0.4f, color[1] * 0.6f + 0.4f, color[2] * 0.6f + 0.4f, wash };

			if ( wash > 0.004f )
				SCR_FillRect( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, c );
		}
		if ( sx < -200 || sx > SCREEN_WIDTH + 200 || sy < -200 || sy > SCREEN_HEIGHT + 200 )
			return;
		{
			const float onScreen = 1.0f - Com_Clamp( 0.0f, 1.0f, ( fabsf( sx - SCREEN_WIDTH * 0.5f ) / SCREEN_WIDTH + fabsf( sy - SCREEN_HEIGHT * 0.5f ) / SCREEN_HEIGHT ) );
			const float k = lk.glare * ( 0.4f + 0.6f * onScreen );
			const vec3_t white = { 1.0f, 1.0f, 1.0f };
			// ghosts along the line from the sun through the middle: (where along it, size, ring or disc, tint)
			static const float ghosts[6][3] = { { 0.4f, 34, 0 }, { 0.75f, 18, 1 }, { 1.2f, 52, 1 }, { 1.45f, 14, 0 }, { 1.8f, 80, 1 }, { 2.2f, 26, 0 } };
			const float mx = SCREEN_WIDTH * 0.5f, my = SCREEN_HEIGHT * 0.5f;

			SLK_Glow( sx, sy, 200.0f, lk.hGlow, color, 0.28f * k );
			SLK_Glow( sx, sy, 70.0f, lk.hGlow, white, 0.45f * k );
			// a streak across, as a lens catches a bright light
			{
				const vec4_t streak = { color[0] * 0.5f + 0.5f, color[1] * 0.5f + 0.5f, color[2] * 0.5f + 0.5f, 0.1f * k };

				SCR_FillRect( sx - 220, sy - 0.75f, 440, 1.5f, streak );
			}
			for ( int i = 0; i < 6; i++ ) {
				const float gx = sx + ( mx - sx ) * ghosts[i][0], gy = sy + ( my - sy ) * ghosts[i][0];
				const vec3_t tint = { color[0] * ( 0.6f + 0.1f * i ), color[1] * 0.75f, 0.5f + color[2] * 0.4f };

				SLK_Glow( gx, gy, ghosts[i][1], ghosts[i][2] ? lk.hRing : lk.hGlow, tint, 0.16f * k * onScreen );
			}
		}
	}
}
