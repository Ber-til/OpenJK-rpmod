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

// cl_spacegalaxy.cpp -- the galaxy map (H while flying): where the sectors lie, whose they are, and the jump
//
// The galaxy is made by the client, as the planets are: its haze and arms, its stars and its core, as images
// of our own on a plane seen at a slant (a scene of its own over the HUD), turning very slowly. Each sector
// is a star on that plane, in the colour of its sun, its faction's colour round it and on the space near it.
// The wheel zooms, dragging pans; one picked shows at the right: its main planet turning, whose it is,
// what's there, how long the jump takes. On a renderer without CreateImageRGBA (rend2), marks without a galaxy.

#include "cl_space.h"
#include "cl_space_local.h"
#include "cl_widgets.h"
#include <algorithm>
#include <math.h>
#include <string>
#include <vector>

#define SG_UNIT			100.0f		// the map's 0 to 10, as units on the plane (its middle at 0)
#define SG_DISC			640.0f		// half the galaxy's width there
#define SG_DIST			1250.0f		// the camera from what it looks at, at zoom 1
#define SG_PITCH		54.0f
#define SG_FOV			52.0f
#define SG_HAZE			512
#define SG_STARS		1024
#define SG_CARD_X		454.0f		// the picked one's card
#define SG_CARD_W		172.0f
#define SG_CARD_Y		52.0f
#define SG_CARD_H		352.0f
#define SG_NEAR			13.0f		// the pointer this near a sector is on it

static const vec4_t sgWhite = { 1.0f, 1.0f, 1.0f, 0.95f }, sgDim = { 0.66f, 0.78f, 0.88f, 0.85f };
static const vec4_t sgCyan = { 0.3f, 0.85f, 1.0f, 0.95f }, sgLine = { 0.3f, 0.85f, 1.0f, 0.35f };
static const vec4_t sgBack = { 0.01f, 0.04f, 0.08f, 0.82f };
static const vec3_t sgNoOne = { 0.6f, 0.64f, 0.7f };

static struct {
	qboolean	open;
	std::string	pick;
	float		cursorX, cursorY;
	qboolean	down, dragged;		// Mouse1 held on the map; moved since: a pan, not a click
	float		zoom, zoomTo;
	float		lookX, lookY, lookToX, lookToY;	// the plane's point in the middle of the view
	int			lastFrame;
	float		rect[3][4];			// the buttons, as last drawn: calculate, call off, close

	qboolean	made;
	qhandle_t	hHaze, hStars, hGlow, hRing;
	spSector_t	preview;			// the picked one's main planet, and a sun to light it by
	std::string	previewOf;

	// the view, as last drawn
	vec3_t		org, axis[3];
	float		tanX, tanY;
} sg;

/*
===============================================================================

The galaxy's pictures

===============================================================================
*/

// how thick the galaxy is there (-1 to 1 each way): the core and two arms, each with a fainter one between
static double SG_Density( double x, double y, double *core ) {
	const double r = sqrt( x * x + y * y ) + 1e-6, a = atan2( y, x ) - log( r + 0.04 ) * 2.6;
	const double two = 0.5 + 0.5 * cos( 2.0 * a ), four = 0.5 + 0.5 * cos( 4.0 * a + 1.2 );
	const double edge = r > 1.0 ? 0.0 : pow( 1.0 - r, 0.75 );

	*core = exp( -r * r * 34.0 );
	return *core + edge * ( pow( two, 3.0 ) * 0.75 + pow( four, 5.0 ) * 0.22 + 0.06 );
}

static void SG_Put( std::vector<byte> &px, int n, int x, int y, double r, double g, double b ) {
	if ( x < 0 || y < 0 || x >= n || y >= n )
		return;
	byte *o = &px[( y * n + x ) * 4];

	o[0] = (byte)Q_min( 255.0, o[0] + r * 255.0 );
	o[1] = (byte)Q_min( 255.0, o[1] + g * 255.0 );
	o[2] = (byte)Q_min( 255.0, o[2] + b * 255.0 );
}

static double SG_Rand( unsigned *s ) {
	*s ^= *s << 13;
	*s ^= *s >> 17;
	*s ^= *s << 5;
	return *s / 4294967296.0;
}

static void SG_Make( void ) {
	static const char *body = "cull none\nnopicmip\n{\nclampmap *rpmod_galaxy_%s\nblendFunc add\nrgbGen vertex\n}";
	std::vector<byte> px;
	unsigned seed = 77123u;

	if ( sg.made )
		return;
	sg.made = qtrue;
	sg.hHaze = sg.hStars = sg.hGlow = sg.hRing = 0;
	if ( !re->ext.CreateImageRGBA || !re->ext.MakeShader )
		return;

	// the haze: warm in the middle, blue along the arms, clouds of rose where gas glows, dust through it
	px.assign( SG_HAZE * SG_HAZE * 4, 0 );
	for ( int y = 0; y < SG_HAZE; y++ ) {
		for ( int x = 0; x < SG_HAZE; x++ ) {
			const double u = ( x + 0.5 ) / SG_HAZE * 2.0 - 1.0, v = ( y + 0.5 ) / SG_HAZE * 2.0 - 1.0;
			double core, d, dust, gas, k;

			if ( u * u + v * v >= 1.0 )
				continue;
			d = SG_Density( u, v, &core );
			dust = SPP_Noise( u * 7.0, v * 7.0, 3.7, 4, 901u );
			gas = SPP_Noise( u * 5.0 + 9.0, v * 5.0, 8.1, 3, 733u );
			d -= core * 0.72;		// (its middle kept soft: systems lie there too)
			k = d * ( 0.35 + 0.9 * dust ) * 0.55;
			gas = Q_max( 0.0, gas - 0.55 ) * 1.6 * d;
			SG_Put( px, SG_HAZE, x, y, k * 0.4 + core * 0.14 + gas * 0.5, k * 0.47 + core * 0.1 + gas * 0.15, k * 0.8 + core * 0.02 + gas * 0.33 );
		}
	}
	re->ext.CreateImageRGBA( "*rpmod_galaxy_haze", px.data(), SG_HAZE, SG_HAZE, qtrue );
	sg.hHaze = SPP_Shader( "rpmod/galaxy_haze", va( body, "haze" ) );

	// its stars: scattered, kept where the galaxy's thick
	px.assign( SG_STARS * SG_STARS * 4, 0 );
	for ( int i = 0; i < 90000; i++ ) {
		const double u = SG_Rand( &seed ) * 2.0 - 1.0, v = SG_Rand( &seed ) * 2.0 - 1.0, keep = SG_Rand( &seed ), hue = SG_Rand( &seed );
		double core, d, b;

		if ( u * u + v * v >= 1.0 )
			continue;
		d = SG_Density( u, v, &core );
		d -= core * 0.6;
		if ( keep > d )
			continue;
		b = 0.12 + 0.75 * pow( SG_Rand( &seed ), 5.0 );
		{
			const int x = (int)( ( u * 0.5 + 0.5 ) * SG_STARS ), y = (int)( ( v * 0.5 + 0.5 ) * SG_STARS );
			const double r = hue < 0.2 + core ? 1.0 : 0.72, bl = hue < 0.2 + core ? 0.74 : 1.0;

			SG_Put( px, SG_STARS, x, y, b * r, b * 0.86, b * bl );
			if ( b > 0.6 ) {
				SG_Put( px, SG_STARS, x + 1, y, b * r * 0.5, b * 0.43, b * bl * 0.5 );
				SG_Put( px, SG_STARS, x, y + 1, b * r * 0.5, b * 0.43, b * bl * 0.5 );
			}
		}
	}
	re->ext.CreateImageRGBA( "*rpmod_galaxy_stars", px.data(), SG_STARS, SG_STARS, qtrue );
	sg.hStars = SPP_Shader( "rpmod/galaxy_stars", va( body, "stars" ) );

	// a soft glow, and a thin ring
	px.assign( 128 * 128 * 4, 0 );
	for ( int y = 0; y < 128; y++ )
		for ( int x = 0; x < 128; x++ ) {
			const double r = hypot( ( x + 0.5 ) / 64.0 - 1.0, ( y + 0.5 ) / 64.0 - 1.0 ), a = r < 1.0 ? pow( 1.0 - r, 2.4 ) : 0.0;

			SG_Put( px, 128, x, y, a, a, a );
		}
	re->ext.CreateImageRGBA( "*rpmod_galaxy_glow", px.data(), 128, 128, qtrue );
	sg.hGlow = SPP_Shader( "rpmod/galaxy_glow", va( body, "glow" ) );
	px.assign( 128 * 128 * 4, 0 );
	for ( int y = 0; y < 128; y++ )
		for ( int x = 0; x < 128; x++ ) {
			const double r = hypot( ( x + 0.5 ) / 64.0 - 1.0, ( y + 0.5 ) / 64.0 - 1.0 ), a = Q_max( 0.0, 1.0 - fabs( r - 0.85 ) / 0.07 );

			SG_Put( px, 128, x, y, a, a, a );
		}
	re->ext.CreateImageRGBA( "*rpmod_galaxy_ring", px.data(), 128, 128, qtrue );
	sg.hRing = SPP_Shader( "rpmod/galaxy_ring", va( body, "ring" ) );
}

void SG_Textures( qhandle_t *glow, qhandle_t *ring, qhandle_t *stars ) {
	SG_Make();
	*glow = sg.hGlow;
	*ring = sg.hRing;
	*stars = sg.hStars;
}

void SG_Forget( void ) {
	sg.made = qfalse;
	sg.previewOf.clear();
}

/*
===============================================================================

Where things are

===============================================================================
*/

static void SG_Plane( const spSector_t &s, vec3_t out ) {
	VectorSet( out, ( Com_Clamp( 0.0f, 10.0f, s.galaxyX ) - 5.0f ) * SG_UNIT, ( Com_Clamp( 0.0f, 10.0f, s.galaxyY ) - 5.0f ) * SG_UNIT, 0.0f );
}

// a point of the plane on the screen (640x480); qfalse behind the view
static qboolean SG_Screen( const vec3_t p, float *x, float *y ) {
	vec3_t rel;
	float f;

	VectorSubtract( p, sg.org, rel );
	f = DotProduct( rel, sg.axis[0] );
	if ( f < 1.0f )
		return qfalse;
	*x = SCREEN_WIDTH * 0.5f * ( 1.0f - DotProduct( rel, sg.axis[1] ) / f / sg.tanX );
	*y = SCREEN_HEIGHT * 0.5f * ( 1.0f - DotProduct( rel, sg.axis[2] ) / f / sg.tanY );
	return qtrue;
}

// as wide as it's high on any screen
static float SG_Wide( float h ) {
	return h * ( cls.glconfig.vidHeight / (float)SCREEN_HEIGHT ) * ( SCREEN_WIDTH / (float)cls.glconfig.vidWidth );
}

static void SG_Pic( float x, float y, float h, qhandle_t shader, const vec3_t rgb, float k ) {
	const vec4_t c = { Q_min( 1.0f, rgb[0] * k ), Q_min( 1.0f, rgb[1] * k ), Q_min( 1.0f, rgb[2] * k ), 1.0f };
	const float w = SG_Wide( h );

	if ( !shader )
		return;
	re->SetColor( c );
	re->DrawStretchPic( x - w * 0.5f, y - h * 0.5f, w, h, 0, 0, 1, 1, shader );
	re->SetColor( NULL );
}

static const spFaction_t *SG_Faction( const spSector_t &s ) {
	auto it = SPB_Factions().find( s.faction );

	return it == SPB_Factions().end() ? NULL : &it->second;
}

static const spSector_t *SG_Find( const std::string &id ) {
	auto it = SPB_Sectors().find( id );

	return it == SPB_Sectors().end() ? NULL : &it->second;
}

// picked; one off the view, or under the card, is brought into it
static void SG_Pick( const std::string &id ) {
	const spSector_t *s = SG_Find( id );
	vec3_t p;
	float x, y;

	sg.pick = id;
	if ( !s )
		return;
	SG_Plane( *s, p );
	if ( !SG_Screen( p, &x, &y ) || x < 40.0f || x > SG_CARD_X - 30.0f || y < 70.0f || y > SCREEN_HEIGHT - 60.0f ) {
		// a little left of the middle, as the card takes the right
		sg.lookToX = Com_Clamp( -450.0f, 450.0f, p[0] + 0.28f * sg.tanX * SG_DIST / sg.zoom );
		sg.lookToY = Com_Clamp( -450.0f, 450.0f, p[1] );
	}
}

static float SG_Seconds( const spSector_t &a, const spSector_t &b ) {
	const float d = hypotf( a.galaxyX - b.galaxyX, a.galaxyY - b.galaxyY );

	return Q_min( 30.0f, 8.0f + 4.0f * d );		// as C1B3R works it out
}

/*
===============================================================================

Drawing it

===============================================================================
*/

static void SG_Quad( float cx, float cy, float z, float half, float turn, qhandle_t shader, const vec3_t rgb, float k ) {
	polyVert_t v[4];
	static const float corner[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
	const float c = cosf( turn ), s = sinf( turn );

	if ( !shader )
		return;
	for ( int i = 0; i < 4; i++ ) {
		const float x = corner[i][0] * half, y = corner[i][1] * half;

		VectorSet( v[i].xyz, cx + x * c - y * s - sg.org[0], cy + x * s + y * c - sg.org[1], z - sg.org[2] );
		v[i].st[0] = corner[i][0] * 0.5f + 0.5f;
		v[i].st[1] = corner[i][1] * 0.5f + 0.5f;
		for ( int j = 0; j < 3; j++ )
			v[i].modulate[j] = (byte)Com_Clampi( 0, 255, (int)( rgb[j] * k * 255.0f ) );
		v[i].modulate[3] = 255;
	}
	re->AddPolyToScene( shader, 4, v, 1 );
}

static void SG_View( refdef_t *view, float x, float y, float w, float h, float fovY ) {
	memset( view, 0, sizeof( *view ) );
	view->x = (int)( x * cls.glconfig.vidWidth / SCREEN_WIDTH );
	view->y = (int)( y * cls.glconfig.vidHeight / SCREEN_HEIGHT );
	view->width = (int)( w * cls.glconfig.vidWidth / SCREEN_WIDTH );
	view->height = (int)( h * cls.glconfig.vidHeight / SCREEN_HEIGHT );
	view->fov_y = fovY;
	view->fov_x = RAD2DEG( 2.0f * atanf( tanf( DEG2RAD( fovY * 0.5f ) ) * view->width / (float)Q_max( 1, view->height ) ) );
	view->rdflags = RDF_NOWORLDMODEL;
	view->time = cls.realtime;
}

// the galaxy itself, and the factions' colours on it
static void SG_DrawScene( void ) {
	static const vec3_t white = { 1.0f, 1.0f, 1.0f }, warm = { 1.0f, 0.84f, 0.62f };
	const vec3_t ang = { SG_PITCH, 90.0f, 0.0f };
	const float dist = SG_DIST / sg.zoom, turn = cls.realtime * 0.000012f;
	refdef_t view;
	vec3_t at;

	SG_View( &view, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, SG_FOV );
	sg.tanX = tanf( DEG2RAD( view.fov_x * 0.5f ) );
	sg.tanY = tanf( DEG2RAD( view.fov_y * 0.5f ) );
	AnglesToAxis( ang, sg.axis );
	VectorSet( at, sg.lookX, sg.lookY, 0.0f );
	VectorMA( at, -dist, sg.axis[0], sg.org );
	AxisCopy( sg.axis, view.viewaxis );

	re->ClearScene();
	SG_Quad( 0, 0, 0, SG_DISC, turn, sg.hHaze, white, 1.0f );
	SG_Quad( 0, 0, 0, SG_DISC, turn, sg.hStars, white, 0.85f );
	SG_Quad( 0, 0, 14.0f, 120.0f, 0.0f, sg.hGlow, warm, 0.22f );
	for ( auto &it : SPB_Sectors() ) {
		const spFaction_t *f = SG_Faction( it.second );
		vec3_t p;

		if ( !f )
			continue;
		SG_Plane( it.second, p );
		SG_Quad( p[0], p[1], 2.0f, 120.0f, 0.0f, sg.hGlow, f->color, 0.5f );
	}
	re->RenderScene( &view );
	re->ClearScene();
}

// its main planet, turning, lit from the side
static void SG_DrawPlanet( const spSector_t &s, float x, float y, float w, float h ) {
	const std::string key = s.id + va( "|%i", s.version );
	const spThing_t *best = NULL;
	refdef_t view;
	vec3_t cam;

	for ( const spThing_t &t : s.things )
		if ( t.kind == SPT_PLANET && ( !best || t.size > best->size ) )
			best = &t;
	if ( !best ) {
		WG_TypedText( x, y + h * 0.5f - 6, w, "no planet", sgDim, cls.menuFont, 0.5f, qtrue, qtrue );
		return;
	}
	if ( sg.previewOf != key ) {
		spThing_t sun;

		sg.previewOf = key;
		sg.preview.things.clear();
		sg.preview.things.push_back( *best );
		spThing_t &p = sg.preview.things.back();
		p.small = qtrue;			// small maps: made in a moment
		p.look.clear();
		SPB_ThingDefaults( sun );
		sun.kind = SPT_STAR;
		VectorSet( sun.pos, p.pos[0] - p.size * 40.0f, p.pos[1] + p.size * 34.0f, p.pos[2] + p.size * 14.0f );
		sg.preview.things.push_back( sun );
	}
	{
		const spThing_t &p = sg.preview.things[0];
		const float extent = p.rings ? Q_max( 1.3f, p.ringOuter ) : 1.3f;

		SG_View( &view, x, y, w, h, 34.0f );
		AxisCopy( axisDefault, view.viewaxis );
		VectorCopy( p.pos, cam );
		cam[0] -= p.size * extent / sinf( DEG2RAD( Q_min( view.fov_x, view.fov_y ) * 0.5f ) );
	}
	SPP_RenderPlanets( &sg.preview, cam, &view, NULL, vec3_origin, qfalse );
}

static void SG_Button( int i, float y, const char *label, qboolean on ) {
	static const vec4_t fill = { 0.08f, 0.26f, 0.38f, 0.9f }, over = { 0.14f, 0.42f, 0.58f, 0.95f }, off = { 0.05f, 0.08f, 0.11f, 0.8f };
	const float x = SG_CARD_X + 8, w = SG_CARD_W - 16, h = 19.0f;
	const qboolean hot = (qboolean)( on && sg.cursorX >= x && sg.cursorX < x + w && sg.cursorY >= y && sg.cursorY < y + h );

	sg.rect[i][0] = x;
	sg.rect[i][1] = y;
	sg.rect[i][2] = w;
	sg.rect[i][3] = on ? h : 0.0f;
	SCR_FillRect( x, y, w, h, hot ? over : on ? fill : off );
	SCR_FillRect( x, y, 2, h, on ? sgCyan : sgLine );
	WG_TypedText( x, y + 3, w, label, on ? sgWhite : sgDim, cls.menuFont, 0.5f, qtrue, qtrue );
}

static void SG_DrawCard( const sgNow_t &now ) {
	const spSector_t *s = SG_Find( sg.pick );
	const float x = SG_CARD_X, w = SG_CARD_W;
	float y = SG_CARD_Y;

	SCR_FillRect( x, y, w, SG_CARD_H, sgBack );
	SCR_FillRect( x, y, w, 1, sgCyan );
	SCR_FillRect( x, y + SG_CARD_H - 1, w, 1, sgLine );
	if ( !s ) {
		WG_TypedText( x + 8, y + 120, w - 16, "Click a system", sgWhite, cls.menuFont, 0.65f, qtrue, qtrue );
		WG_TypedText( x + 8, y + 140, w - 16, "or Left and Right", sgDim, cls.menuFont, 0.5f, qtrue, qtrue );
	} else {
		const spFaction_t *f = SG_Faction( *s );
		int planets = 0, docks = 0, fields = 0, ships = 0;

		for ( const spThing_t &t : s->things ) {
			planets += t.kind == SPT_PLANET;
			docks += t.kind == SPT_STATION && t.dock > 0.0f;
			fields += t.kind == SPT_FIELD;
			ships += t.kind == SPT_NPC ? t.count : 0;
		}
		SG_DrawPlanet( *s, x + 8, y + 6, w - 16, 130 );
		y += 142;
		WG_TypedText( x + 8, y, w - 16, s->name.c_str(), sgWhite, cls.menuFont, 0.75f, qtrue, qtrue );
		y += 19;
		{
			vec4_t c = { sgNoOne[0], sgNoOne[1], sgNoOne[2], 1.0f };

			if ( f )
				VectorCopy( f->color, c );
			SCR_FillRect( x + 8, y, w - 16, 2, c );
			WG_TypedText( x + 8, y + 5, w - 16, f ? f->name.c_str() : "Unaligned", c, cls.menuFont, 0.55f, qtrue, qtrue );
		}
		y += 26;
		for ( int i = 0; i < 4; i++ ) {
			const int n = i == 0 ? planets : i == 1 ? docks : i == 2 ? fields : ships;
			static const char *what[4] = { "Planets", "Stations to dock at", "Asteroid fields", "Ships about" };

			if ( !n )
				continue;
			WG_TypedText( x + 12, y, w - 50, what[i], sgDim, cls.menuFont, 0.48f, qfalse, qtrue );
			WG_TypedText( x + w - 40, y, 28, va( "%i", n ), sgWhite, cls.menuFont, 0.48f, qfalse, qtrue );
			y += 13;
		}
	}
	y = SG_CARD_Y + SG_CARD_H - 88;
	if ( s && now.here ) {
		const char *line = s == now.here ? "You are here" : now.docked ? va( "Undock first (%s)", SPK_Name( SPK_DOCK ) )
			: va( "Jump: about %i s, then 10", (int)SG_Seconds( *now.here, *s ) );

		WG_TypedText( x + 8, y, w - 16, line, sgCyan, cls.menuFont, 0.5f, qtrue, qtrue );
	}
	y += 18;
	SG_Button( 0, y, "Calculate jump (Enter)", (qboolean)( s && now.here && s != now.here && !now.docked && !now.jumping ) );
	SG_Button( 1, y + 22, "Call off the jump", (qboolean)( now.state != 0 ) );
	SG_Button( 2, y + 44, va( "Close (%s)", SPK_Name( SPK_HYPER ) ), qtrue );
}

// the factions that hold something, and how many systems each
static void SG_DrawLegend( void ) {
	float y = SCREEN_HEIGHT - 24.0f;

	for ( auto &it : SPB_Factions() ) {
		vec4_t c = { it.second.color[0], it.second.color[1], it.second.color[2], 1.0f };
		int n = 0;

		for ( auto &s : SPB_Sectors() )
			n += s.second.faction == it.first;
		if ( !n || y < 300.0f )
			continue;
		SCR_FillRect( 16, y + 3, SG_Wide( 7 ), 7, c );
		WG_TypedText( 30, y, 200, va( "%s  (%i)", it.second.name.c_str(), n ), sgDim, cls.menuFont, 0.48f, qfalse, qtrue );
		y -= 14;
	}
}

// from here to the one picked: a dotted way with a pulse along it; a jump under way fills it
static void SG_DrawRoute( const sgNow_t &now ) {
	const spSector_t *to = SG_Find( now.state ? now.dest : sg.pick );
	const float pulse = ( cls.realtime % 1800 ) / 1800.0f;
	vec3_t a, b;

	if ( !now.here || !to || to == now.here )
		return;
	SG_Plane( *now.here, a );
	SG_Plane( *to, b );
	for ( int i = 1; i < 48; i++ ) {
		const float k = i / 48.0f, lit = now.state ? ( k <= now.done ? 1.0f : 0.25f ) : Q_max( 0.35f, 1.0f - fabsf( k - pulse ) * 8.0f );
		const vec4_t c = { 0.45f, 0.95f, 1.0f, lit };
		vec3_t p;
		float x, y;

		VectorSubtract( b, a, p );
		VectorMA( a, k, p, p );
		p[2] = sinf( k * M_PI ) * 26.0f;		// a low arc over the plane
		if ( SG_Screen( p, &x, &y ) )
			SCR_FillRect( x - SG_Wide( 1 ), y - 1, SG_Wide( 2 ), 2, c );
	}
}

static std::string SG_Under( void ) {
	std::string best;
	float bestD = SG_NEAR;

	if ( sg.cursorX >= SG_CARD_X && sg.cursorY >= SG_CARD_Y && sg.cursorY < SG_CARD_Y + SG_CARD_H )
		return best;
	for ( auto &it : SPB_Sectors() ) {
		vec3_t p;
		float x, y, d;

		SG_Plane( it.second, p );
		if ( !SG_Screen( p, &x, &y ) )
			continue;
		d = hypotf( x - sg.cursorX, y - sg.cursorY );
		if ( d < bestD ) {
			bestD = d;
			best = it.first;
		}
	}
	return best;
}

void SG_Draw( void ) {
	static const vec4_t black = { 0.0f, 0.004f, 0.012f, 1.0f };
	const float dt = Com_Clamp( 0.0f, 0.1f, ( cls.realtime - sg.lastFrame ) * 0.001f );
	const float ease = 1.0f - expf( -dt * 7.0f );
	std::string under;
	std::vector<std::pair<float, float> > labels;
	sgNow_t now;
	unsigned seed = 5151u;

	if ( !sg.open )
		return;
	SG_Make();
	sg.lastFrame = cls.realtime;
	sg.zoom += ( sg.zoomTo - sg.zoom ) * ease;
	sg.lookX += ( sg.lookToX - sg.lookX ) * ease;
	sg.lookY += ( sg.lookToY - sg.lookY ) * ease;
	SPB_GalaxyNow( now );

	SCR_FillRect( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, black );
	for ( int i = 0; i < 220; i++ ) {
		const float x = (float)( SG_Rand( &seed ) * SCREEN_WIDTH ), y = (float)( SG_Rand( &seed ) * SCREEN_HEIGHT ), b = (float)SG_Rand( &seed );
		const vec4_t c = { 0.8f, 0.88f, 1.0f, ( 0.1f + 0.5f * b * b ) * ( 0.8f + 0.2f * sinf( cls.realtime * 0.001f + i ) ) };

		SCR_FillRect( x, y, SG_Wide( 1 ), 1, c );
	}
	SG_DrawScene();
	SG_DrawRoute( now );
	under = SG_Under();
	for ( auto &it : SPB_Sectors() ) {
		const spSector_t &s = it.second;
		const qboolean here = (qboolean)( &s == now.here ), chosen = (qboolean)( it.first == sg.pick ), hot = (qboolean)( it.first == under );
		const spFaction_t *f = SG_Faction( s );
		vec3_t p, core = { 0.9f, 0.95f, 1.0f };
		float x, y;

		SG_Plane( s, p );
		if ( !SG_Screen( p, &x, &y ) )
			continue;
		for ( const spThing_t &t : s.things ) {
			if ( t.kind == SPT_STAR ) {
				VectorCopy( t.color, core );
				break;
			}
		}
		SG_Pic( x, y, hot || chosen ? 46.0f : 36.0f, sg.hGlow, f ? f->color : sgNoOne, 1.0f );
		SG_Pic( x, y, hot || chosen ? 20.0f : 16.0f, sg.hGlow, core, 1.0f );
		{
			const vec4_t c = { core[0], core[1], core[2], 1.0f };

			SCR_FillRect( x - SG_Wide( 1.5f ), y - 1.5f, SG_Wide( 3 ), 3, c );
		}
		if ( chosen )
			SG_Pic( x, y, 26.0f + 1.5f * sinf( cls.realtime * 0.005f ), sg.hRing, sgWhite, 0.9f );
		if ( here ) {
			static const vec3_t green = { 0.4f, 1.0f, 0.55f };

			SG_Pic( x, y, 34.0f, sg.hRing, green, 0.9f );
		}
		// its name under it, below any other it'd be over. Moved by more than what counts as over it: by
		// just that, rounding can leave it still over, and it'd be moved to the same place for ever. A pass
		// for each name is enough, and no more are made
		y += 12.0f;
		for ( size_t pass = 0; pass <= labels.size(); pass++ ) {
			qboolean moved = qfalse;

			for ( const auto &l : labels ) {
				if ( fabsf( l.first - x ) < 70.0f && fabsf( l.second - y ) < 11.0f ) {
					y = l.second + 11.5f;
					moved = qtrue;
				}
			}
			if ( !moved )
				break;
		}
		labels.push_back( std::make_pair( x, y ) );
		WG_TypedText( x - 80, y, 160, here ? va( "%s (you)", s.name.c_str() ) : s.name.c_str(), chosen || hot || here ? sgWhite : sgDim, cls.menuFont, 0.45f, qtrue, qtrue );
	}
	WG_TypedText( 16, 14, 300, "Galaxy map", sgCyan, cls.menuFont, 0.9f, qfalse, qtrue );
	WG_TypedText( 16, 34, 400, "Wheel: zoom   Drag: move about   Click: pick", sgDim, cls.menuFont, 0.42f, qfalse, qtrue );
	if ( now.state )
		WG_TypedText( 16, 48, 400, now.state == 1 ? va( "Calculating the jump: %i%%", (int)( now.done * 100.0f ) ) : "Jumping", sgWhite, cls.menuFont, 0.5f, qfalse, qtrue );
	SG_DrawLegend();
	SG_DrawCard( now );
	// the pointer
	SCR_FillRect( sg.cursorX - SG_Wide( 6 ), sg.cursorY - 0.5f, SG_Wide( 12 ), 1.5f, sgWhite );
	SCR_FillRect( sg.cursorX - 0.5f, sg.cursorY - 6, 1.5f, 12, sgWhite );
}

/*
===============================================================================

Opening it, its keys and mouse

===============================================================================
*/

qboolean SG_IsOpen( void ) {
	return sg.open;
}

void SG_Open( qboolean open ) {
	sgNow_t now;
	vec3_t p;

	sg.down = qfalse;
	if ( !open || sg.open ) {
		sg.open = open;
		return;
	}
	sg.open = qtrue;
	SPB_GalaxyNow( now );
	sg.pick = now.state ? now.dest : "";
	sg.cursorX = SCREEN_WIDTH * 0.4f;
	sg.cursorY = SCREEN_HEIGHT * 0.5f;
	sg.lastFrame = cls.realtime;
	// out from where we are, to all of it (a little left: the card's at the right)
	VectorClear( p );
	if ( now.here )
		SG_Plane( *now.here, p );
	sg.zoom = 4.0f;
	sg.zoomTo = 1.0f;
	sg.lookX = p[0];
	sg.lookY = p[1];
	sg.lookToX = 175.0f;
	sg.lookToY = -10.0f;
}

void SG_Mouse( int dx, int dy ) {
	sg.cursorX = Com_Clamp( 0.0f, (float)SCREEN_WIDTH, sg.cursorX + dx * 0.6f );
	sg.cursorY = Com_Clamp( 0.0f, (float)SCREEN_HEIGHT, sg.cursorY + dy * 0.6f );
	if ( sg.down && ( abs( dx ) + abs( dy ) > 2 || sg.dragged ) ) {
		const float k = 2.0f * ( SG_DIST / sg.zoom ) * sg.tanY / SCREEN_HEIGHT;

		sg.dragged = qtrue;
		sg.lookToX = Com_Clamp( -450.0f, 450.0f, sg.lookToX - dx * 0.6f * k / Q_max( 0.1f, SG_Wide( 1.0f ) ) );
		sg.lookToY = Com_Clamp( -450.0f, 450.0f, sg.lookToY + dy * 0.6f * k / sinf( DEG2RAD( SG_PITCH ) ) );
		sg.lookX = sg.lookToX;
		sg.lookY = sg.lookToY;
	}
}

void SG_Wheel( qboolean up ) {
	sg.zoomTo = Com_Clamp( 0.9f, 5.0f, sg.zoomTo * ( up ? 1.2f : 1.0f / 1.2f ) );
}

// a key while it's open; qtrue: taken (the rest fly the ship as ever)
qboolean SG_Key( int key, qboolean down ) {
	if ( key == A_MOUSE1 ) {
		if ( down ) {
			for ( int i = 0; i < 3; i++ ) {
				const float *r = sg.rect[i];

				if ( r[3] <= 0.0f || sg.cursorX < r[0] || sg.cursorX > r[0] + r[2] || sg.cursorY < r[1] || sg.cursorY > r[1] + r[3] )
					continue;
				if ( i == 0 )
					SPB_HyperAsk( sg.pick.c_str() );
				else if ( i == 1 )
					SPB_HyperAsk( "" );
				else
					SG_Open( qfalse );
				return qtrue;
			}
			sg.down = (qboolean)!( sg.cursorX >= SG_CARD_X && sg.cursorY >= SG_CARD_Y && sg.cursorY < SG_CARD_Y + SG_CARD_H );
			sg.dragged = qfalse;
		} else if ( sg.down ) {
			// let go where it was pressed: a click
			sg.down = qfalse;
			if ( !sg.dragged ) {
				const std::string under = SG_Under();

				if ( !under.empty() )
					SG_Pick( under );
			}
		}
		return qtrue;
	}
	if ( !down )
		return qfalse;
	if ( SPK_Is( key, SPK_HYPER ) ) {
		SG_Open( qfalse );
		return qtrue;
	}
	if ( key == A_ENTER || key == A_KP_ENTER ) {
		if ( !sg.pick.empty() )
			SPB_HyperAsk( sg.pick.c_str() );
		return qtrue;
	}
	if ( key == A_CURSOR_LEFT || key == A_CURSOR_RIGHT ) {
		// round the sectors, west to east
		std::vector<std::pair<float, std::string>> order;
		size_t at = 0;

		for ( auto &it : SPB_Sectors() )
			order.push_back( std::make_pair( it.second.galaxyX, it.first ) );
		if ( order.empty() )
			return qtrue;
		std::sort( order.begin(), order.end() );
		for ( size_t i = 0; i < order.size(); i++ )
			if ( order[i].second == sg.pick )
				at = i;
		at = sg.pick.empty() ? 0 : ( at + ( key == A_CURSOR_RIGHT ? 1 : order.size() - 1 ) ) % order.size();
		SG_Pick( order[at].second );
		return qtrue;
	}
	return qfalse;
}
