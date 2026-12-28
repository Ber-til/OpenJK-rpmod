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

// cl_spacemap.cpp -- OpenJK-rpmod: the sector map (M), from above, north up
//
// Drawn as the galaxy map is (its glow, ring and starfield): the sector's edge glowing, rings every
// quarter of the way out with their distances, stars as glows in their colour, planets as small lit
// spheres (made as the galaxy map's card makes them), stations, fields, rocks, beacons, admins' markers,
// and the ships as arrows the way they fly. The wheel zooms in on our ship. Names are kept apart.

#include "cl_space.h"
#include "cl_space_local.h"
#include "cl_widgets.h"
#include <map>
#include <string>
#include <vector>

#define SM_HALF			172.0f		// the map's half size (640x480): over the HUD's bars, not on them
#define SM_PLANET		30.0f		// a planet's icon
#define SM_ZOOM_MOST	10.0f

static struct {
	float		zoom, zoomTo;
	int			lastFrame;
	qhandle_t	hGlow, hRing, hStars, hArrow;
	qboolean	made;
	std::map<std::string, spSector_t>	previews;	// a planet's icon: it alone, lit, its maps small
} sm;

static const vec4_t smWhite = { 1.0f, 1.0f, 1.0f, 0.95f }, smDim = { 0.66f, 0.78f, 0.88f, 0.85f };
static const vec4_t smCyan = { 0.3f, 0.85f, 1.0f, 0.95f }, smFaint = { 0.3f, 0.85f, 1.0f, 0.18f };

void SM_Forget( void ) {
	sm.made = qfalse;
	sm.previews.clear();
}

void SM_Wheel( qboolean up ) {
	if ( sm.zoomTo < 1.0f )
		sm.zoomTo = 1.0f;
	sm.zoomTo = Com_Clamp( 1.0f, SM_ZOOM_MOST, sm.zoomTo * ( up ? 1.35f : 1.0f / 1.35f ) );
}

void SM_SetZoom( float zoom ) {
	sm.zoomTo = Com_Clamp( 1.0f, SM_ZOOM_MOST, zoom );
}

static void SM_Make( void ) {
	std::vector<byte> px( 64 * 64 * 4, 0 );

	if ( sm.made )
		return;
	sm.made = qtrue;
	SG_Textures( &sm.hGlow, &sm.hRing, &sm.hStars );
	sm.hArrow = 0;
	if ( !re->ext.CreateImageRGBA )
		return;
	// an arrowhead pointing up, soft edged: a ship the way it flies
	for ( int y = 0; y < 64; y++ ) {
		for ( int x = 0; x < 64; x++ ) {
			const float u = ( x + 0.5f ) / 32.0f - 1.0f, v = ( y + 0.5f ) / 32.0f - 1.0f;		// v -1 at the top
			// inside: below the two sides from the tip, above the notch at the back
			const float side = fabsf( u ) * 1.7f - ( v + 0.9f ) * 0.95f, notch = v - ( 0.75f - fabsf( u ) * 0.6f );
			const float a = Com_Clamp( 0.0f, 1.0f, Q_min( -side, -notch ) * 6.0f );
			byte *p = &px[( y * 64 + x ) * 4];

			p[0] = p[1] = p[2] = 255;
			p[3] = (byte)( a * 255 );
		}
	}
	re->ext.CreateImageRGBA( "*rpmod_map_arrow", px.data(), 64, 64, qtrue );
	sm.hArrow = SPP_Shader( "rpmod/map_arrow", "cull none\nnopicmip\n{\nclampmap *rpmod_map_arrow\nblendFunc blend\nrgbGen vertex\nalphaGen vertex\n}" );
}

// as wide as it's high on any screen
static float SM_Wide( float h ) {
	return h * ( cls.glconfig.vidHeight / (float)SCREEN_HEIGHT ) * ( SCREEN_WIDTH / (float)cls.glconfig.vidWidth );
}

static void SM_Pic( float x, float y, float h, qhandle_t shader, const float *rgb, float k ) {
	const vec4_t c = { Q_min( 1.0f, rgb[0] * k ), Q_min( 1.0f, rgb[1] * k ), Q_min( 1.0f, rgb[2] * k ), 1.0f };
	const float w = SM_Wide( h );

	if ( !shader )
		return;
	re->SetColor( c );
	re->DrawStretchPic( x - w * 0.5f, y - h * 0.5f, w, h, 0, 0, 1, 1, shader );
	re->SetColor( NULL );
}

static void SM_Dot( float x, float y, float size, const float *color ) {
	SCR_FillRect( x - SM_Wide( size ) * 0.5f, y - size * 0.5f, SM_Wide( size ), size, color );
}

// a circle of dots (the edge's, a ring's, a dock's), only what's inside the map
static void SM_Circle( float cx, float cy, float r, int n, float dot, const float *color, float mx, float my ) {
	for ( int i = 0; i < n; i++ ) {
		const float a = i * ( 2.0f * M_PI / n ), x = cx + cosf( a ) * SM_Wide( r ), y = cy + sinf( a ) * r;

		if ( fabsf( x - mx ) < SM_Wide( SM_HALF ) - 2 && fabsf( y - my ) < SM_HALF - 2 )
			SM_Dot( x, y, dot, color );
	}
}

// a planet's icon: a small lit sphere, as the galaxy map's card draws one
static void SM_PlanetIcon( const spSector_t &s, const spThing_t &t, float x, float y, float size ) {
	const std::string key = s.id + va( "|%i|%i", s.version, t.num );
	refdef_t view;
	vec3_t cam;

	if ( !sm.previews.count( key ) ) {
		spSector_t &pv = sm.previews[key];
		spThing_t sun;

		pv.things.push_back( t );
		spThing_t &p = pv.things.back();
		p.small = qtrue;
		p.look.clear();
		SPB_ThingDefaults( sun );
		sun.kind = SPT_STAR;
		VectorSet( sun.pos, p.pos[0] - p.size * 40.0f, p.pos[1] + p.size * 34.0f, p.pos[2] + p.size * 14.0f );
		pv.things.push_back( sun );
	}
	const spSector_t &pv = sm.previews[key];
	const spThing_t &p = pv.things[0];
	const float extent = p.rings ? Q_max( 1.3f, p.ringOuter ) : 1.3f, w = SM_Wide( size ), h = size;

	memset( &view, 0, sizeof( view ) );
	view.x = (int)( ( x - w * 0.5f ) * cls.glconfig.vidWidth / SCREEN_WIDTH );
	view.y = (int)( ( y - h * 0.5f ) * cls.glconfig.vidHeight / SCREEN_HEIGHT );
	view.width = Q_max( 1, (int)( w * cls.glconfig.vidWidth / SCREEN_WIDTH ) );
	view.height = Q_max( 1, (int)( h * cls.glconfig.vidHeight / SCREEN_HEIGHT ) );
	view.fov_y = 34.0f;
	view.fov_x = RAD2DEG( 2.0f * atanf( tanf( DEG2RAD( 17.0f ) ) * view.width / (float)view.height ) );
	view.rdflags = RDF_NOWORLDMODEL;
	view.time = cls.realtime;
	// from above: looking down at it, north up
	VectorSet( view.viewaxis[0], 0, 0, -1 );
	VectorSet( view.viewaxis[1], -1, 0, 0 );
	VectorSet( view.viewaxis[2], 0, 1, 0 );
	VectorCopy( p.pos, cam );
	cam[2] += p.size * extent / sinf( DEG2RAD( 17.0f ) );
	SPP_RenderPlanets( &pv, cam, &view, NULL, vec3_origin, qfalse );
}

typedef struct {
	float		x, y;
	std::string	text;
	const float	*color;
	float		scale;
} smLabel_t;

// names put under what they name, moved down past the ones already there
static void SM_Labels( std::vector<smLabel_t> &labels ) {
	std::vector<std::pair<float, float>> placed;

	for ( smLabel_t &l : labels ) {
		for ( int pass = 0; pass <= (int)placed.size(); pass++ ) {
			qboolean moved = qfalse;

			for ( const auto &p : placed ) {
				if ( fabsf( p.first - l.x ) < 60.0f && fabsf( p.second - l.y ) < 9.5f ) {
					l.y = p.second + 10.0f;
					moved = qtrue;
				}
			}
			if ( !moved )
				break;
		}
		placed.push_back( std::make_pair( l.x, l.y ) );
		WG_TypedText( l.x - 70, l.y, 140, l.text.c_str(), l.color, cls.menuFont, l.scale, qtrue, qtrue );
	}
}

void SM_Draw( void ) {
	static const vec4_t back = { 0.005f, 0.02f, 0.05f, 1.0f };
	static const vec3_t edgeGlow = { 0.25f, 0.6f, 0.9f };
	static const vec4_t rock = { 0.62f, 0.55f, 0.48f, 0.85f }, station = { 0.9f, 0.92f, 1.0f, 0.95f };
	spSector_t *s = SPB_Sector();
	std::vector<smShip_t> ships;
	std::vector<smMark_t> marks;
	std::vector<smLabel_t> labels;
	const float cx = SCREEN_WIDTH * 0.5f, cy = SM_HALF + 44.0f;
	const float dt = Com_Clamp( 0.0f, 0.1f, ( cls.realtime - sm.lastFrame ) * 0.001f );
	float sc, scY, midX = 0.0f, midY = 0.0f;
	vec3_t me = { 0, 0, 0 };

	if ( !s )
		return;
	SM_Make();
	sm.lastFrame = cls.realtime;
	if ( sm.zoomTo < 1.0f )
		sm.zoomTo = sm.zoom = 1.0f;
	sm.zoom += ( sm.zoomTo - sm.zoom ) * ( 1.0f - expf( -dt * 8.0f ) );
	SPB_MapShips( ships );
	CL_SpaceLife_MapMarks( marks );
	for ( const smShip_t &sh : ships )
		if ( sh.me )
			VectorCopy( sh.pos, me );

	// world to screen: the whole sector at 1; zoomed, it comes round to our ship
	scY = ( SM_HALF - 16.0f ) / Q_max( 1.0f, s->radius ) * sm.zoom;
	sc = scY;
	{
		const float k = Com_Clamp( 0.0f, 1.0f, ( sm.zoom - 1.0f ) / 1.5f );

		midX = me[0] * k;
		midY = me[1] * k;
	}
	auto toX = [&]( const vec3_t p ) { return cx + SM_Wide( ( p[0] - midX ) * sc ); };
	auto toY = [&]( const vec3_t p ) { return cy - ( p[1] - midY ) * scY; };
	auto inside = [&]( float x, float y, float m ) { return fabsf( x - cx ) < SM_Wide( SM_HALF ) - m && fabsf( y - cy ) < SM_HALF - m; };

	// the panel: dark, its stars, a frame
	SCR_FillRect( cx - SM_Wide( SM_HALF ), cy - SM_HALF, SM_Wide( SM_HALF ) * 2, SM_HALF * 2, back );
	// a wash of its nebula's colour
	if ( s->nebula > 0.01f ) {
		vec3_t neb;

		VectorScale( s->nebulaColor, 0.6f, neb );
		VectorMA( neb, 0.4f, s->nebulaAccent, neb );
		SM_Pic( cx, cy, SM_HALF * 2.4f, sm.hGlow, neb, 0.35f * s->nebula );
	}
	if ( sm.hStars ) {
		const vec4_t starTint = { 0.55f, 0.6f, 0.7f, 1.0f };

		re->SetColor( starTint );
		re->DrawStretchPic( cx - SM_Wide( SM_HALF ), cy - SM_HALF, SM_Wide( SM_HALF ) * 2, SM_HALF * 2, 0.2f, 0.2f, 0.45f, 0.45f, sm.hStars );
		re->SetColor( NULL );
	}
	SCR_FillRect( cx - SM_Wide( SM_HALF ), cy - SM_HALF, SM_Wide( SM_HALF ) * 2, 1, smCyan );
	SCR_FillRect( cx - SM_Wide( SM_HALF ), cy + SM_HALF - 1, SM_Wide( SM_HALF ) * 2, 1, smCyan );

	// the edge, and rings a quarter of the way out each, with how far they are
	{
		const vec3_t mid = { 0, 0, 0 };
		const float ex = toX( mid ), ey = toY( mid ), er = s->radius * scY;

		if ( er < SM_HALF * 1.6f )
			SM_Pic( ex, ey, er * 2.0f / 0.85f, sm.hRing, edgeGlow, 0.55f );
		SM_Circle( ex, ey, er, 160, 1.6f, smCyan, cx, cy );
		for ( int q = 1; q < 4; q++ ) {
			const float r = er * q / 4.0f;

			SM_Circle( ex, ey, r, 96, 1.0f, smFaint, cx, cy );
			if ( inside( ex + SM_Wide( r * 0.71f ), ey - r * 0.71f, 12 ) )
				WG_TypedText( ex + SM_Wide( r * 0.71f ) + 2, ey - r * 0.71f - 10, 60, va( "%.0fk", s->radius * q / 4000.0f ), smFaint,
					cls.menuFont, 0.36f, qfalse, qfalse );
		}
	}

	// asteroid fields: a haze of their rocks
	for ( const spThing_t &t : s->things ) {
		if ( t.kind == SPT_FIELD ) {
			const float x = toX( t.pos ), y = toY( t.pos ), r = Q_max( 6.0f, t.spread * scY );
			const vec3_t dust = { 0.55f, 0.45f, 0.35f };

			if ( !inside( x, y, -r ) )
				continue;
			SM_Pic( x, y, r * 2.4f, sm.hGlow, dust, 0.35f );
			for ( const spRock_t &rk : t.rocks ) {
				vec3_t at;

				VectorAdd( t.pos, rk.pos, at );
				if ( inside( toX( at ), toY( at ), 2 ) )
					SM_Dot( toX( at ), toY( at ), Com_Clamp( 1.0f, 4.0f, rk.radius * scY * 2.0f + 1.0f ), rock );
			}
			labels.push_back( { x, y + r * 0.6f, "Asteroids", rock, 0.38f } );
		} else if ( t.kind == SPT_ASTEROID || t.kind == SPT_DEBRIS ) {
			const float x = toX( t.pos ), y = toY( t.pos );

			if ( inside( x, y, 2 ) )
				SM_Dot( x, y, Com_Clamp( 2.0f, 9.0f, t.solid * scY * 2.0f ), rock );
		}
	}

	// stars and planets: far ones at the edge, the way they lie
	for ( const spThing_t &t : s->things ) {
		vec3_t at;
		float x, y, d;
		qboolean far = qfalse;

		if ( t.kind != SPT_STAR && t.kind != SPT_PLANET )
			continue;
		VectorCopy( t.pos, at );
		x = toX( at );
		y = toY( at );
		if ( !inside( x, y, 14 ) ) {
			// at the map's edge toward it
			const float dx = x - cx, dy = y - cy, k = Q_min( ( SM_Wide( SM_HALF ) - 18 ) / Q_max( 0.01f, fabsf( dx ) ), ( SM_HALF - 18 ) / Q_max( 0.01f, fabsf( dy ) ) );

			x = cx + dx * k;
			y = cy + dy * k;
			far = qtrue;
		}
		d = Distance( t.pos, me );
		if ( t.kind == SPT_STAR ) {
			SM_Pic( x, y, far ? 40.0f : 64.0f, sm.hGlow, t.color, 0.9f );
			SM_Pic( x, y, far ? 12.0f : 18.0f, sm.hGlow, smWhite, 1.0f );
			labels.push_back( { x, y + 10, t.name.empty() ? "Star" : t.name, smDim, 0.42f } );
		} else {
			const float size = far ? SM_PLANET * 0.75f : SM_PLANET;

			SM_Pic( x, y, size * 1.7f, sm.hGlow, t.atmoColor, t.atmoStrength * 0.5f + 0.1f );
			SM_PlanetIcon( *s, t, x, y, size );
			labels.push_back( { x, y + size * 0.5f + 2, t.name.empty() ? "Planet" : t.name, smWhite, 0.45f } );
			if ( !t.server.empty() )
				labels.push_back( { x, y + size * 0.5f + 12, va( "lands: %s", t.place.empty() ? t.server.c_str() : t.place.c_str() ), smDim, 0.36f } );
		}
		if ( far )
			labels.push_back( { x, y - 22, va( "%.0fk away", d / 1000.0f ), smFaint, 0.34f } );
	}

	// stations: a glow, a mark, how near they dock
	for ( const spThing_t &t : s->things ) {
		const float x = toX( t.pos ), y = toY( t.pos );

		if ( t.kind != SPT_STATION || !inside( x, y, 4 ) )
			continue;
		SM_Pic( x, y, 26.0f, sm.hGlow, station, 0.5f );
		SM_Dot( x, y, 6.0f, station );
		if ( t.dock > 0.0f && t.dock * scY > 6.0f )
			SM_Circle( x, y, t.dock * scY, 48, 1.0f, smFaint, cx, cy );
		labels.push_back( { x, y + 6, va( "%s%s", t.name.empty() ? "Station" : t.name.c_str(), t.dock > 0.0f ? " (dock)" : "" ), station, 0.42f } );
	}

	// beacons: a diamond in their colour, pulsing
	for ( const spThing_t &t : s->things ) {
		const float x = toX( t.pos ), y = toY( t.pos ), pulse = 0.7f + 0.3f * sinf( cls.realtime * 0.004f + t.num );
		const vec4_t c = { t.color[0], t.color[1], t.color[2], 0.95f };

		if ( t.kind != SPT_BEACON || !inside( x, y, 4 ) )
			continue;
		SM_Pic( x, y, 22.0f * pulse, sm.hGlow, t.color, 0.8f );
		re->SetColor( c );
		re->DrawRotatePic2( x, y, SM_Wide( 7 ), 7, 0, 0, 1, 1, 45.0f, cls.whiteShader );
		re->SetColor( NULL );
		labels.push_back( { x, y + 6, t.name.empty() ? va( "Beacon #%i", t.num ) : t.name, c, 0.4f } );
	}

	// markers: distress signals pulsing out in rings, convoys, the waypoint
	for ( const smMark_t &m : marks ) {
		const float x = toX( m.pos ), y = toY( m.pos );
		const vec4_t c = { m.color[0], m.color[1], m.color[2], 0.95f };

		if ( !inside( x, y, 4 ) )
			continue;
		if ( m.kind == 1 ) {
			const float k = ( cls.realtime % 1400 ) / 1400.0f;

			SM_Pic( x, y, 10.0f + 40.0f * k, sm.hRing, m.color, 1.0f - k );
		}
		SM_Pic( x, y, 18.0f, sm.hGlow, m.color, 0.9f );
		SM_Dot( x, y, 5.0f, c );
		labels.push_back( { x, y + 6, m.name, c, 0.4f } );
	}

	// the ships: arrows the way they fly; ours bigger, with where it'll be in a few seconds
	for ( const smShip_t &sh : ships ) {
		const float x = toX( sh.pos ), y = toY( sh.pos ), size = sh.me ? 13.0f : sh.wingmate ? 10.0f : 8.0f;

		if ( !inside( x, y, 4 ) )
			continue;
		if ( sh.me && sh.speed > 1.0f ) {
			// a line ahead: five seconds of flight
			const float yaw = DEG2RAD( sh.yaw ), len = Q_min( 80.0f, sh.speed * 5.0f * scY );

			for ( int i = 1; i <= 8; i++ ) {
				const float f = i / 8.0f;

				SM_Dot( x + SM_Wide( cosf( yaw ) * len * f ), y - sinf( yaw ) * len * f, 1.4f, smDim );
			}
		}
		if ( sh.me || sh.wingmate || sh.target )
			SM_Pic( x, y, size * 2.6f, sm.hGlow, sh.color, sh.me ? 0.5f : 0.4f );
		if ( sm.hArrow ) {
			re->SetColor( sh.color );
			re->DrawRotatePic2( x, y, SM_Wide( size ), size, 0, 0, 1, 1, 90.0f - sh.yaw, sm.hArrow );
			re->SetColor( NULL );
		} else {
			SM_Dot( x, y, size * 0.5f, sh.color );
		}
		if ( sh.target )
			SM_Pic( x, y, size * 2.4f + 2.0f * sinf( cls.realtime * 0.006f ), sm.hRing, smWhite, 0.9f );
		if ( sh.me || sh.wingmate || sh.target || sm.zoom > 2.5f )
			labels.push_back( { x, y + size * 0.6f, sh.name, sh.color, sh.me ? 0.42f : 0.38f } );
	}

	SM_Labels( labels );

	// the title, how far a stretch of the map is, the keys
	WG_TypedText( cx - SM_Wide( SM_HALF ), cy - SM_HALF + 6, SM_Wide( SM_HALF ) * 2, s->name.c_str(), smWhite, cls.menuFont, 0.75f, qtrue, qtrue );
	{
		const float units = s->radius / 4.0f / sm.zoom, bar = units * scY;
		const float bx = cx - SM_Wide( SM_HALF ) + 12, by = cy + SM_HALF - 18;

		SCR_FillRect( bx, by, SM_Wide( bar ), 1, smDim );
		SCR_FillRect( bx, by - 3, 1, 7, smDim );
		SCR_FillRect( bx + SM_Wide( bar ) - 1, by - 3, 1, 7, smDim );
		WG_TypedText( bx, by - 13, 120, units >= 1000.0f ? va( "%.1fk", units / 1000.0f ) : va( "%.0f", units ), smDim, cls.menuFont, 0.38f, qfalse, qtrue );
	}
	WG_TypedText( cx - SM_Wide( SM_HALF ), cy + SM_HALF - 14, SM_Wide( SM_HALF ) * 2 - 10,
		va( "Wheel: zoom (x%.1f)   %s: close", sm.zoom, SPK_Name( SPK_MAP ) ), smDim, cls.menuFont, 0.4f, qtrue, qtrue );
}
