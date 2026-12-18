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

// cl_spacebuild.cpp -- building the sector you fly in (RPMod admins): N while flying
//
// Opened, it's a free camera with the pointer shown, as the model manager's: W/A/S/D fly it, Space and C
// up and down, Shift much faster, Ctrl slower; the right mouse button held looks round. The ship slows
// to a stop meanwhile and waits. A ghost of what's picked sits where the pointer is, out from the
// camera: the mouse wheel takes it nearer or farther, Ctrl+wheel scales it, Q/E turn it, R/G tilt it;
// Mouse1 (off the panel) or Enter puts it there (C1B3R's /v2/space/build, which checks the admin again).
// The thing picked (Things, or clicked on there) has X, Y and Z arrows: one dragged moves it along that
// axis, sent when let go (Esc while dragging puts it back). The panel on the right:
//
//   Place   what to put (asteroid, asteroid field, debris, station, planet, star, NPCs) and its settings
//   Things  what's in the sector: picked, it's ringed; moved (it becomes the ghost), removed, flown to
//   Sector  its name, sky and size, its spawn and hyperspace arrival here, and new sectors
//
// What C1B3R takes is everyone's at once: the sector's version goes up and every game there fetches it.

#include "cl_space.h"
#include "cl_space_local.h"
#include "cl_presence.h"
#include "cl_widgets.h"
#include "cl_gizmo.h"
#include <string>
#include <vector>

#define SB_X			400.0f
#define SB_Y			40.0f
#define SB_W			232.0f
#define SB_ROW			17.0f
#define SB_TEXT			0.62f
#define SB_LIST_ROWS	14

typedef enum { SB_PLACE, SB_THINGS, SB_SECTOR, SB_EVENTS, SB_LOOK } sbTab_t;

// the kinds as the Place tab lists them
static const spKind_t sbKinds[] = { SPT_ASTEROID, SPT_FIELD, SPT_DEBRIS, SPT_STATION, SPT_PLANET, SPT_STAR, SPT_NPC, SPT_BEACON };
static const char *sbKindLabels[] = { "Asteroid", "Asteroid field", "Debris", "Station", "Planet", "Star", "NPC ships", "Beacon" };
static const char *sbBeaconColors[] = { "Blue", "Green", "Yellow", "Orange", "Red", "White" };
static const char *sbBeaconHex[] = { "#40d0ff", "#60ff80", "#ffe060", "#ff9040", "#ff4040", "#ffffff" };
static const char *sbTraffic[] = { "None", "Light (3 ships)", "Busy (7 ships)" };
static const char *sbEvents[] = { "Wave of NPCs", "Distress signal", "Convoy" };
static const char *sbNebulaNames[] = { "Blue", "Violet", "Magenta", "Red", "Orange", "Gold", "Green", "Teal", "Cyan", "Pale" };
static const char *sbNebulaHex[] = { "#3a5cff", "#a040ff", "#ff40a0", "#ff5a3a", "#ff8030", "#ffc040", "#40ff90", "#20c8b0", "#40e0ff", "#c0c0ff" };
#define SB_KINDS	( (int)ARRAY_LEN( sbKinds ) )
static const char *sbShapes[] = { "Ball", "Ring" };
static const char *sbModes[] = { "Aggressive", "Passive" };
static const char *sbSkills[] = { "Mixed", "Rookie", "Veteran", "Ace" };	// its pilots' skill (C1B3R's words, lower case)

static const vec4_t sbBack = { 0.02f, 0.05f, 0.1f, 0.88f }, sbBorder = { 0.3f, 0.6f, 0.85f, 0.7f };
static const vec4_t sbItem = { 0.08f, 0.14f, 0.22f, 0.95f }, sbItemOn = { 0.15f, 0.4f, 0.6f, 0.95f };
static const vec4_t sbHover = { 0.12f, 0.25f, 0.38f, 0.95f }, sbDanger = { 0.45f, 0.1f, 0.08f, 0.95f };
static const vec4_t sbWhite = { 1.0f, 1.0f, 1.0f, 0.95f }, sbDim = { 0.65f, 0.75f, 0.85f, 0.85f };
static const vec4_t sbCyan = { 0.4f, 0.85f, 1.0f, 0.95f };

static struct {
	qboolean	open;
	qboolean	pointer;			// Tab: the mouse moves the panel's pointer, not the ship
	float		cursorX, cursorY;
	qboolean	click;
	float		clickX, clickY;
	int			wheel;
	int			font;
	sbTab_t		tab;

	// Place
	int			kind;				// in sbKinds
	int			pick[SB_KINDS];		// what of that kind (its catalog entries, or the ships)
	float		scale, size, dock, spread, minScale, maxScale, respawn;
	int			count, npcCount, shape, mode, npcSkill;
	qboolean	solid;
	float		distance, yaw, pitch;
	unsigned	seed;
	spThing_t	ghost;				// what's placed, as it would be (its models, a field's rocks)
	vec3_t		camPos, camAng;		// the free camera
	qboolean	camSet;				// placed (at the ship's view) since opened
	qboolean	held[MAX_KEYS];		// the camera's keys held
	gzDrag_t	drag;				// an arrow of the picked thing's held
	float		dragK;				// the arrows' view pulled in by this much (SB_GizmoView)
	vec3_t		dragFrom;			// where the thing was as it was grabbed
	std::string	scaledFor;			// the model the scale was last set for (its own, or the usual)
	qboolean	ownScale;			// it was the model's own
	std::string	ghostKey;			// its settings when it was made: changed, made again

	// Things
	int			picked;				// a thing's number, 0 none
	int			moving;				// the one being moved (the ghost is it), 0 none
	int			scroll;
	int			removeAsked, removeAskedAt;	// Remove clicked once: again to be sure

	// Sector
	char		name[48], newName[48], thingName[33];
	// a planet being placed: its look (its type's to start with: the catalog's)
	float		plClouds, plLights, plAtmo, plRingOuter, plTilt;
	qboolean	plRings;
	unsigned	plSeed;
	std::string	plType;
	int			focus;				// the field typed in: 1 the name, 2 a new sector's, 3 a thing's, 0 none
	int			sky, faction, traffic;
	float		radius, galaxyX, galaxyY;
	int			beaconColor;
	char		placeName[33];		// a planet's landing place (Things), typed in: focus 5

	// Look
	std::string	lookFor;			// the sector the Look form was filled from
	float		nebula, ambient, sun;
	int			nebulaColor, nebulaAccent;
	unsigned	nebulaSeed;

	// Events
	int			event, evShip, evCount, evMode, evAt, evTo;
	float		evMinutes;
	char		evName[33];			// focus 4
	std::string	formFor;			// the sector the form was filled from

	httpRequest_t	http;
	std::string		asked;			// what the request on its way was, for its answer
} sb;

static wgStyle_t SB_Style( const float *fill ) {
	wgStyle_t st;

	memset( &st, 0, sizeof( st ) );
	st.font = sb.font;
	st.scale = SB_TEXT;
	st.lineH = SB_ROW - 2;
	st.padX = 4.0f;
	st.padY = 1.0f;
	st.fill = fill;
	st.border = sbBorder;
	st.text = sbWhite;
	st.dim = sbDim;
	return st;
}

static wgMouse_t SB_Mouse( void ) {
	wgMouse_t m;
	const qboolean over = WG_PopupHover( sb.cursorX, sb.cursorY );

	m.cursorX = sb.pointer && !over ? sb.cursorX : -1.0f;
	m.cursorY = sb.pointer && !over ? sb.cursorY : -1.0f;
	m.click = sb.pointer ? &sb.click : NULL;
	m.clickX = sb.clickX;
	m.clickY = sb.clickY;
	m.wheel = sb.pointer ? &sb.wheel : NULL;
	return m;
}

static void SB_Fill( float x, float y, float w, float h, const float *color ) {
	re->SetColor( color );
	re->DrawStretchPic( x, y, w, h, 0, 0, 0, 0, cls.whiteShader );
	re->SetColor( NULL );
}

static void SB_Box( float x, float y, float w, float h, const float *fill ) {
	SB_Fill( x, y, w, h, fill );
	SB_Fill( x, y, w, 1, sbBorder );
	SB_Fill( x, y + h - 1, w, 1, sbBorder );
	SB_Fill( x, y, 1, h, sbBorder );
	SB_Fill( x + w - 1, y, 1, h, sbBorder );
}

static void SB_Text( float x, float y, float w, const char *text, const float *color, qboolean centred ) {
	WG_TypedText( x, y, w, text, color, sb.font, SB_TEXT, centred, qtrue );
}

static qboolean SB_Over( float x, float y, float w, float h ) {
	return (qboolean)( sb.pointer && !WG_PopupHover( sb.cursorX, sb.cursorY )
		&& sb.cursorX >= x && sb.cursorX < x + w && sb.cursorY >= y && sb.cursorY < y + h );
}

static qboolean SB_Clicked( float x, float y, float w, float h ) {
	if ( !sb.pointer || !sb.click || sb.clickX < x || sb.clickX >= x + w || sb.clickY < y || sb.clickY >= y + h )
		return qfalse;
	sb.click = qfalse;
	return qtrue;
}

static qboolean SB_Button( float x, float y, float w, const char *label, qboolean on, const float *fill ) {
	SB_Box( x, y, w, SB_ROW - 2, on ? sbItemOn : SB_Over( x, y, w, SB_ROW - 2 ) ? sbHover : fill ? fill : sbItem );
	SB_Text( x, y + 1, w, label, sbWhite, qtrue );
	return SB_Clicked( x, y, w, SB_ROW - 2 );
}

// the label, and a control to its right
static void SB_Label( float y, const char *label ) {
	SB_Text( SB_X + 8, y + 1, 84, label, sbDim, qfalse );
}

static qboolean SB_Num( float y, const char *label, float *v, float step, float lo, float hi, const char *shown ) {
	const wgStyle_t st = SB_Style( sbItem );
	const wgMouse_t m = SB_Mouse();

	SB_Label( y, label );
	return WG_Number( &st, &m, SB_X + 92, y, SB_W - 100, SB_ROW - 2, v, step, lo, hi, 1.0f, shown );
}

static qboolean SB_IntNum( float y, const char *label, int *v, int step, int lo, int hi ) {
	float f = (float)*v;
	const wgStyle_t st = SB_Style( sbItem );
	const wgMouse_t m = SB_Mouse();

	SB_Label( y, label );
	if ( WG_NumberAt( v, &st, &m, SB_X + 92, y, SB_W - 100, SB_ROW - 2, &f, (float)step, (float)lo, (float)hi, 1.0f, va( "%i", (int)f ) ) ) {
		*v = (int)f;
		return qtrue;
	}
	return qfalse;
}

static qboolean SB_Pick( float y, const char *label, int *index, const char **names, int count ) {
	const wgStyle_t st = SB_Style( sbItem );
	const wgMouse_t m = SB_Mouse();

	SB_Label( y, label );
	if ( count <= 0 ) {
		SB_Text( SB_X + 92, y + 1, SB_W - 100, "(none)", sbDim, qfalse );
		return qfalse;
	}
	*index = Com_Clampi( 0, count - 1, *index );
	return WG_ChoiceBox( &st, &m, SB_X + 92, y, SB_W - 100, SB_ROW - 2, index, names, count );
}

/*
===============================================================================

What's placed: the catalog's entries for a kind, and the ghost

===============================================================================
*/

static spKind_t SB_Kind( void ) {
	return sbKinds[Com_Clampi( 0, SB_KINDS - 1, sb.kind )];
}

// the catalog's entries for a kind (a field's rocks: the asteroids and the debris)
static void SB_Entries( spKind_t kind, std::vector<const spCatalog_t *> &out ) {
	out.clear();
	for ( const spCatalog_t &c : SPB_Catalog() ) {
		if ( kind == SPT_FIELD ? ( c.kind == "asteroid" || c.kind == "debris" ) : c.kind == spKindNames[kind] )
			out.push_back( &c );
	}
}

static qboolean SB_Ranged( spKind_t kind ) {
	return (qboolean)( kind == SPT_PLANET || kind == SPT_STAR );
}

// the ghost made again when what it is changed (not where it is)
static void SB_UpdateGhost( void ) {
	const spKind_t kind = SB_Kind();
	std::vector<const spCatalog_t *> entries;
	std::vector<std::string> ids, names;
	std::string key;

	if ( sb.moving )
		return;
	SB_Entries( kind, entries );
	SPB_Ships( ids, names );
	spThing_t &g = sb.ghost;
	g.num = 0;
	g.kind = kind;
	g.asset.clear();
	g.models.clear();
	if ( kind == SPT_NPC ) {
		if ( !ids.empty() )
			g.asset = ids[Com_Clampi( 0, (int)ids.size() - 1, sb.pick[sb.kind] )];
	} else if ( kind == SPT_FIELD ) {
		// the first entry: the two asteroids together; then one of the rocks
		const int p = sb.pick[sb.kind];

		if ( p <= 0 ) {
			g.models.push_back( "models/map_objects/mp/asteroid1.md3" );
			g.models.push_back( "models/map_objects/mp/asteroid2.md3" );
		} else if ( p - 1 < (int)entries.size() ) {
			g.models.push_back( entries[p - 1]->path );
		}
	} else if ( !entries.empty() ) {
		const spCatalog_t *c = entries[Com_Clampi( 0, (int)entries.size() - 1, sb.pick[sb.kind] )];

		g.asset = c->path;
		// another model picked: one with a scale of its own (the SWG stations, in metres) starts at it, and
		// the next one without goes back to the usual
		if ( kind != SPT_PLANET && kind != SPT_STAR && g.asset != sb.scaledFor ) {
			if ( c->scale > 0.0f )
				sb.scale = c->scale;
			else if ( sb.ownScale )
				sb.scale = 4.0f;
			sb.ownScale = (qboolean)( c->scale > 0.0f );
			sb.scaledFor = g.asset;
		}
	}
	if ( kind == SPT_PLANET ) {
		// its type's look (the catalog's), then what's set here
		const spCatalog_t *c = entries.empty() ? NULL : entries[Com_Clampi( 0, (int)entries.size() - 1, sb.pick[sb.kind] )];

		SPB_ThingDefaults( g );
		g.kind = kind;
		g.asset = g.type = c ? c->path : "terran";
		if ( c ) {
			for ( const std::string &kv : c->extra ) {
				const size_t eq = kv.find( '=' );

				if ( eq != std::string::npos )
					SPB_ReadExtra( g, kv.substr( 0, eq ), kv.substr( eq + 1 ) );
			}
		}
		if ( sb.plType != g.type ) {
			// another type: its own look to start from
			sb.plType = g.type;
			sb.plClouds = g.clouds;
			sb.plLights = g.lights;
			sb.plAtmo = g.atmoStrength;
			sb.size = c ? c->size : sb.size;
		}
		g.clouds = sb.plClouds;
		g.lights = sb.plLights;
		g.atmoStrength = sb.plAtmo;
		g.rings = sb.plRings;
		g.ringOuter = sb.plRingOuter;
		g.tilt = sb.plTilt;
		g.ringTilt = sb.plTilt;
		g.seed = sb.plSeed;
		g.ringSeed = sb.plSeed;
		g.name = sb.thingName;
	}
	g.scale = sb.scale;
	g.size = sb.size;
	g.dock = sb.dock;
	g.shape = sb.shape ? "ring" : "sphere";
	g.count = sb.count;
	g.spread = sb.spread;
	g.minScale = sb.minScale;
	g.maxScale = sb.maxScale;
	if ( kind != SPT_PLANET )
		g.seed = sb.seed;
	g.solid = sb.solid ? 1.0f : 0.0f;
	key = va( "%i|%s|%s|%g|%i|%g|%g|%g|%u|%i", kind, g.asset.c_str(), g.models.empty() ? "" : g.models[0].c_str(), g.scale,
		g.count, g.spread, g.minScale, g.maxScale, g.seed, sb.shape );
	if ( key != sb.ghostKey ) {
		sb.ghostKey = key;
		VectorClear( g.pos );
		VectorClear( g.ang );
		SPB_RegisterThing( g );
	}
}

// where the ghost is: ahead of the ship, turned by Q/E and tilted by R/G
// where the pointer is, sb.distance out from the camera, turned from the camera's heading
static qboolean SB_GhostPose( vec3_t pos, vec3_t ang ) {
	vec3_t cam, axis[3], dir;
	float fovX, fovY, x, y;

	if ( !sb.camSet || !SPB_View( cam, axis, &fovX, &fovY ) )
		return qfalse;
	x = ( sb.cursorX / ( SCREEN_WIDTH * 0.5f ) - 1.0f ) * tanf( DEG2RAD( fovX * 0.5f ) );
	y = ( 1.0f - sb.cursorY / ( SCREEN_HEIGHT * 0.5f ) ) * tanf( DEG2RAD( fovY * 0.5f ) );
	VectorCopy( axis[0], dir );
	VectorMA( dir, -x, axis[1], dir );		// axis 1 is the left
	VectorMA( dir, y, axis[2], dir );
	VectorNormalize( dir );
	VectorMA( sb.camPos, sb.distance, dir, pos );
	VectorSet( ang, sb.pitch, AngleNormalize360( sb.camAng[YAW] + sb.yaw ), 0.0f );
	return qtrue;
}

// the pointer over the panel (or a list dropped from it): clicks and the wheel are the panel's
static qboolean SB_OverPanel( void ) {
	return (qboolean)( WG_PopupHover( sb.cursorX, sb.cursorY )
		|| ( sb.cursorX >= SB_X && sb.cursorX < SB_X + SB_W && sb.cursorY >= SB_Y - 4 && sb.cursorY < SB_Y + 376 ) );
}

/*
===============================================================================

The free camera

===============================================================================
*/

#define SB_FLY_SPEED	1500.0f		// units a second; Shift x10, Ctrl x0.2

// the camera's keys: letters either case
static int SB_CamKey( int key ) {
	if ( key >= A_LOW_A && key <= A_LOW_Z )
		return key - A_LOW_A + A_CAP_A;
	return key;
}

static qboolean SB_IsCamKey( int key ) {
	key = SB_CamKey( key );
	return (qboolean)( key == A_CAP_W || key == A_CAP_A || key == A_CAP_S || key == A_CAP_D || key == A_CAP_C || key == A_SPACE
		|| key == A_SHIFT || key == A_SHIFT2 || key == A_CTRL || key == A_CTRL2 || key == A_MOUSE2 );
}

// first frame open: the camera where the ship's view is
static void SB_CameraStart( void ) {
	vec3_t cam, axis[3], ang;
	float fovX, fovY;

	if ( sb.camSet || !SPB_View( cam, axis, &fovX, &fovY ) )
		return;
	VectorCopy( cam, sb.camPos );
	vectoangles( axis[0], ang );
	VectorSet( sb.camAng, AngleNormalize180( ang[PITCH] ), ang[YAW], 0.0f );
	sb.camSet = qtrue;
}

static void SB_Fly( void ) {
	vec3_t forward, right, up, move;
	const float dt = Com_Clamp( 0.0f, 0.1f, cls.frametime * 0.001f );
	float speed = SB_FLY_SPEED;

	if ( !SB_IsOpen() )
		return;
	SB_CameraStart();
	if ( !sb.camSet || sb.focus || CL_Space_BuildTyping() )
		return;
	AngleVectors( sb.camAng, forward, right, up );
	VectorClear( move );
	if ( sb.held[A_CAP_W] )	VectorAdd( move, forward, move );
	if ( sb.held[A_CAP_S] )	VectorSubtract( move, forward, move );
	if ( sb.held[A_CAP_D] )	VectorAdd( move, right, move );
	if ( sb.held[A_CAP_A] )	VectorSubtract( move, right, move );
	if ( sb.held[A_SPACE] )	VectorAdd( move, up, move );
	if ( sb.held[A_CAP_C] )	VectorSubtract( move, up, move );
	if ( VectorNormalize( move ) <= 0.0f )
		return;
	if ( sb.held[A_SHIFT] || sb.held[A_SHIFT2] )
		speed *= 10.0f;
	if ( sb.held[A_CTRL] || sb.held[A_CTRL2] )
		speed *= 0.2f;
	VectorMA( sb.camPos, speed * dt, move, sb.camPos );
}

qboolean SB_Camera( vec3_t org, vec3_t axis[3] ) {
	if ( !SB_IsOpen() || !sb.camSet )
		return qfalse;
	VectorCopy( sb.camPos, org );
	AnglesToAxis( sb.camAng, axis );
	return qtrue;
}

// the camera to a thing (Things, Go to it): out from it, looking at it
static void SB_GoTo( const spThing_t *t ) {
	vec3_t forward, back;
	float d;

	if ( !t || !sb.camSet )
		return;
	if ( t->kind == SPT_PLANET || t->kind == SPT_STAR )
		d = t->size * 2.5f;
	else if ( t->kind == SPT_FIELD )
		d = t->bound > 0.0f ? t->bound * 2.0f : t->spread * 2.0f;
	else
		d = Q_max( t->solid * 2.5f, 1500.0f );
	AngleVectors( sb.camAng, forward, NULL, NULL );
	VectorScale( forward, -d, back );
	VectorAdd( t->pos, back, sb.camPos );
}

static const spThing_t *SB_Thing( int num ) {
	spSector_t *s = SPB_Sector();

	if ( !s || !num )
		return NULL;
	for ( const spThing_t &t : s->things )
		if ( t.num == num )
			return &t;
	return NULL;
}

static spThing_t *SB_ThingMut( int num ) {
	return const_cast<spThing_t *>( SB_Thing( num ) );
}

// the gizmo's view of a thing: the camera's, the thing pulled in toward it along its line of sight (the
// same spot on the screen) so the arrows, sized by how far off they are, can be seen however far it is
static qboolean SB_GizmoView( const vec3_t at, gzView_t *v, vec3_t pivot, float *k ) {
	vec3_t cam, axis[3], rel;
	float fovX, fovY, d;

	if ( !sb.camSet || !SPB_View( cam, axis, &fovX, &fovY ) )
		return qfalse;
	VectorCopy( cam, v->org );
	AxisCopy( axis, v->axis );
	v->fovX = fovX;
	v->fovY = fovY;
	VectorSubtract( at, cam, rel );
	d = VectorLength( rel );
	*k = d > 1500.0f ? d / 1500.0f : 1.0f;
	VectorMA( cam, 1.0f / *k, rel, pivot );
	return qtrue;
}

// a thing put somewhere here only (dragged): a field's rocks go with it
static void SB_SetThingPos( spThing_t *t, const vec3_t pos ) {
	vec3_t delta;

	VectorSubtract( pos, t->pos, delta );
	VectorCopy( pos, t->pos );
	for ( spRock_t &r : t->rocks )
		VectorAdd( r.pos, delta, r.pos );
}

// the arrow under the pointer, -1 none
static int SB_GizmoHit( void ) {
	const spThing_t *t = SB_Thing( sb.picked );
	gzView_t v;
	vec3_t pivot;
	float k;

	if ( !t || sb.moving || !SB_GizmoView( t->pos, &v, pivot, &k ) )
		return -1;
	return GZ_Hit( &v, pivot, sb.cursorX, sb.cursorY );
}

static qboolean SB_GizmoGrab( void ) {
	const spThing_t *t = SB_Thing( sb.picked );
	const int axis = SB_GizmoHit();
	gzView_t v;
	vec3_t pivot;

	if ( axis < 0 || !t || !SB_GizmoView( t->pos, &v, pivot, &sb.dragK ) )
		return qfalse;
	GZ_Begin( &sb.drag, &v, pivot, axis, sb.cursorX, sb.cursorY );
	VectorCopy( t->pos, sb.dragFrom );
	return sb.drag.on;
}

// each frame of a drag: the thing along the arrow, as far as the pointer went
static void SB_GizmoFollow( void ) {
	spThing_t *t = SB_ThingMut( sb.picked );
	vec3_t pos;

	if ( !sb.drag.on )
		return;
	if ( !t ) {
		sb.drag.on = qfalse;
		return;
	}
	VectorCopy( sb.dragFrom, pos );
	pos[sb.drag.axis] += GZ_Amount( &sb.drag, sb.cursorX, sb.cursorY, 0 ) * sb.dragK;
	SB_SetThingPos( t, pos );
}

static void SB_GizmoCancel( void ) {
	spThing_t *t = SB_ThingMut( sb.picked );

	if ( t && sb.drag.on )
		SB_SetThingPos( t, sb.dragFrom );
	sb.drag.on = qfalse;
}

// the thing on the screen nearest the pointer (within 30), 0 none
static int SB_ThingAtPointer( void ) {
	spSector_t *s = SPB_Sector();
	gzView_t v;
	int best = 0;
	float bestD = 30.0f * 30.0f;

	if ( !s )
		return 0;
	for ( const spThing_t &t : s->things ) {
		vec3_t pivot;
		float k, x, y;

		if ( !SB_GizmoView( t.pos, &v, pivot, &k ) || !GZ_Project( &v, t.pos, &x, &y ) )
			continue;
		x -= sb.cursorX;
		y -= sb.cursorY;
		if ( x * x + y * y < bestD ) {
			bestD = x * x + y * y;
			best = t.num;
		}
	}
	return best;
}

/*
===============================================================================

Asking C1B3R

===============================================================================
*/

static qboolean SB_Send( const char *action, const std::string &fields, const char *what ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session ) {
		SPB_Message( "not connected to C1B3R" );
		return qfalse;
	}
	if ( sb.http.state == HTTP_BUSY ) {
		SPB_Message( "a moment: still asking C1B3R" );
		return qfalse;
	}
	CL_Presence_Json( body, session );
	body += ",\"action\":";
	CL_Presence_Json( body, action );
	body += fields;
	body += "}";
	if ( !CL_Presence_Post( &sb.http, "/v2/space/build", body ) ) {
		SPB_Message( "couldn't ask C1B3R" );
		return qfalse;
	}
	sb.asked = what;
	return qtrue;
}

static std::string SB_Vec( const char *name, const vec3_t v ) {
	return va( ",\"%s\":[%.1f,%.1f,%.1f]", name, v[0], v[1], v[2] );
}

// the ghost put where it is: a new thing, or the one being moved
// an arrow let go: where it was dragged to sent (put back if it can't be)
static void SB_GizmoRelease( void ) {
	spThing_t *t = SB_ThingMut( sb.picked );
	vec3_t pos;

	if ( !sb.drag.on )
		return;
	sb.drag.on = qfalse;
	if ( !t || VectorCompare( t->pos, sb.dragFrom ) )
		return;
	VectorCopy( t->pos, pos );
	if ( !SB_Send( "edit", va( ",\"num\":%i", t->num ) + SB_Vec( "pos", pos ), "moved" ) )
		SB_SetThingPos( t, sb.dragFrom );
}

static void SB_Place( void ) {
	const spKind_t kind = SB_Kind();
	vec3_t pos, ang;
	std::string f;

	if ( !SB_GhostPose( pos, ang ) )
		return;
	if ( sb.moving ) {
		const spThing_t *t = SB_Thing( sb.moving );

		if ( !t ) {
			sb.moving = 0;
			return;
		}
		// a planet or a star keeps its own tilt; things turn as the ghost does
		f = va( ",\"num\":%i", sb.moving ) + SB_Vec( "pos", pos );
		if ( !SB_Ranged( t->kind ) && t->kind != SPT_FIELD )
			f += SB_Vec( "ang", ang );
		if ( SB_Send( "edit", f, "moved" ) )
			sb.moving = 0;
		return;
	}
	SB_UpdateGhost();
	if ( kind != SPT_FIELD && kind != SPT_BEACON && sb.ghost.asset.empty() ) {
		SPB_Message( "nothing picked to place" );
		return;
	}
	f = ",\"kind\":";
	CL_Presence_Json( f, spKindNames[kind] );
	f += ",\"asset\":";
	CL_Presence_Json( f, sb.ghost.asset.c_str() );
	f += SB_Vec( "pos", pos ) + SB_Vec( "ang", SB_Ranged( kind ) ? vec3_origin : ang );
	if ( kind == SPT_ASTEROID || kind == SPT_DEBRIS || kind == SPT_STATION )
		f += va( ",\"scale\":%g", sb.scale );
	f += va( ",\"solid\":%s", sb.solid && kind != SPT_BEACON ? "\"on\"" : "\"off\"" );
	switch ( kind ) {
	case SPT_STATION:
		f += va( ",\"extra\":{\"dock\":%g,\"name\":", sb.dock );
		CL_Presence_Json( f, sb.thingName );
		f += "}";
		break;
	case SPT_PLANET:
		f += va( ",\"extra\":{\"size\":%g,\"seed\":%u,\"ringSeed\":%u,\"clouds\":%g,\"lights\":%g,\"atmoStrength\":%g,"
			"\"rings\":\"%s\",\"ringOuter\":%g,\"tilt\":%g,\"ringTilt\":%g,\"name\":", sb.size, sb.plSeed, sb.plSeed,
			sb.plClouds, sb.plLights, sb.plAtmo, sb.plRings ? "on" : "off", sb.plRingOuter, sb.plTilt, sb.plTilt );
		CL_Presence_Json( f, sb.thingName );
		f += "}";
		break;
	case SPT_STAR:
		f += va( ",\"extra\":{\"size\":%g,\"name\":", sb.size );
		CL_Presence_Json( f, sb.thingName );
		f += "}";
		break;
	case SPT_FIELD: {
		std::string models;

		for ( const std::string &m : sb.ghost.models )
			models += ( models.empty() ? "" : "," ) + m;
		f += va( ",\"extra\":{\"shape\":\"%s\",\"count\":%i,\"spread\":%g,\"min\":%g,\"max\":%g,\"seed\":%u,\"models\":",
			sb.shape ? "ring" : "sphere", sb.count, sb.spread, sb.minScale, sb.maxScale, sb.seed );
		CL_Presence_Json( f, models.c_str() );
		f += "}";
		break;
	}
	case SPT_NPC:
		f += va( ",\"extra\":{\"mode\":\"%s\",\"count\":%i,\"respawn\":%g,\"skill\":\"%s\"}", sb.mode ? "passive" : "aggressive", sb.npcCount, sb.respawn,
			Q_strlwr( va( "%s", sbSkills[Com_Clampi( 0, 3, sb.npcSkill )] ) ) );
		break;
	case SPT_BEACON:
		f += va( ",\"extra\":{\"color\":\"%s\",\"name\":", sbBeaconHex[Com_Clampi( 0, (int)ARRAY_LEN( sbBeaconHex ) - 1, sb.beaconColor )] );
		CL_Presence_Json( f, sb.thingName );
		f += "}";
		break;
	default:
		break;
	}
	if ( SB_Send( "add", f, va( "%s placed", sbKindLabels[sb.kind] ) ) && kind == SPT_FIELD )
		sb.seed = (unsigned)( Com_Milliseconds() * 2654435761u ) | 1u;		// the next field's rocks lie otherwise
}

void SB_Frame( void ) {
	SB_Fly();
	SB_GizmoFollow();
	if ( !HTTP_Poll( &sb.http ) )
		return;
	if ( sb.http.status == 200 && !strncmp( sb.http.answer, "ok", 2 ) ) {
		SPB_Message( sb.asked.c_str() );
		SPB_Refresh();
	} else {
		char why[160];

		Q_strncpyz( why, sb.http.answer[0] ? sb.http.answer : "C1B3R didn't answer", sizeof( why ) );
		if ( strchr( why, '\n' ) )
			*strchr( why, '\n' ) = '\0';
		SPB_Message( va( "not done: %s", why ) );
		SPB_Refresh();		// what was dragged here put back as C1B3R has it
	}
}

/*
===============================================================================

Opening, keys, the mouse

===============================================================================
*/

qboolean SB_IsOpen( void ) {
	return (qboolean)( sb.open && SPB_Sector() );
}

void SB_Close( void ) {
	if ( !sb.open )
		return;
	WG_PopupClose();
	sb.open = sb.pointer = qfalse;
	sb.moving = 0;
	sb.focus = 0;
	SB_GizmoCancel();
	sb.camSet = qfalse;		// the view goes back to the ship
	memset( sb.held, 0, sizeof( sb.held ) );
}

void SB_Toggle( void ) {
	if ( sb.open ) {
		SB_Close();
		return;
	}
	if ( !SPB_Sector() )
		return;
	// RPMod admins (C1B3R asks RPMod again); the answer, if it's still to come, runs space build again
	if ( !CL_RpAdmin_Allow( "Space building", "space build" ) )
		return;
	sb.open = qtrue;
	sb.pointer = qtrue;		// always shown: the right mouse button held looks round instead
	sb.cursorX = SCREEN_WIDTH * 0.5f;
	sb.cursorY = SCREEN_HEIGHT * 0.5f;
	sb.camSet = qfalse;		// at the ship's view, the first frame
	memset( sb.held, 0, sizeof( sb.held ) );
	SPB_Halt();
	sb.font = re->RegisterFont( "arialnb" );
	if ( !sb.font )
		sb.font = cls.menuFont;
	if ( sb.scale <= 0.0f ) {
		sb.scale = 4.0f;		// the catalog's models are a room's props: scaled up for space
		sb.size = 20000.0f;
		sb.dock = 2000.0f;
		sb.spread = 3000.0f;
		sb.minScale = 0.5f;
		sb.maxScale = 2.0f;
		sb.count = 40;
		sb.npcCount = 1;
		sb.respawn = 120.0f;
		sb.solid = qtrue;
		sb.distance = 2000.0f;
		sb.seed = (unsigned)Com_Milliseconds() | 1u;
		sb.plSeed = sb.seed * 2654435761u;
		sb.plRingOuter = 2.3f;
		sb.plTilt = 15.0f;
	}
	sb.ghostKey.clear();
	SPB_Message( "building: W/A/S/D fly, Shift faster, right mouse looks, Mouse1 places, N closes" );
}

static void SB_DistanceFor( spKind_t kind ) {
	if ( SB_Ranged( kind ) )
		sb.distance = Com_Clamp( 5000.0f, 150000.0f, sb.distance < 5000.0f ? 40000.0f : sb.distance );
	else
		sb.distance = Com_Clamp( 200.0f, 20000.0f, sb.distance > 20000.0f ? 2000.0f : sb.distance );
}

qboolean SB_Wheel( int key ) {
	const qboolean up = (qboolean)( key == A_MWHEELUP );

	if ( !SB_IsOpen() )
		return qfalse;
	if ( SB_OverPanel() ) {
		sb.wheel += up ? -1 : 1;
		return qtrue;
	}
	if ( kg.keys[A_CTRL].down || kg.keys[A_CTRL2].down ) {
		sb.scale = Com_Clamp( 0.05f, 50.0f, sb.scale * ( up ? 1.1f : 1.0f / 1.1f ) );
		if ( SB_Kind() == SPT_PLANET || SB_Kind() == SPT_STAR )
			sb.size = Com_Clamp( 100.0f, 60000.0f, sb.size * ( up ? 1.1f : 1.0f / 1.1f ) );
		if ( SB_Kind() == SPT_FIELD )
			sb.spread = Com_Clamp( 200.0f, 40000.0f, sb.spread * ( up ? 1.1f : 1.0f / 1.1f ) );
		return qtrue;
	}
	sb.distance *= up ? 1.15f : 1.0f / 1.15f;
	SB_DistanceFor( sb.moving && SB_Thing( sb.moving ) ? SB_Thing( sb.moving )->kind : SB_Kind() );
	return qtrue;
}

qboolean SB_MouseEvent( int dx, int dy ) {
	if ( !SB_IsOpen() )
		return qfalse;
	// the right mouse button held: looking round, the pointer where it was
	if ( sb.held[A_MOUSE2] ) {
		sb.camAng[YAW] = AngleNormalize360( sb.camAng[YAW] - dx * cl_sensitivity->value * m_yaw->value );
		sb.camAng[PITCH] = Com_Clamp( -89.0f, 89.0f, sb.camAng[PITCH] + dy * cl_sensitivity->value * m_pitch->value );
		return qtrue;
	}
	sb.cursorX = Com_Clamp( 0.0f, (float)SCREEN_WIDTH, sb.cursorX + dx * 0.6f );
	sb.cursorY = Com_Clamp( 0.0f, (float)SCREEN_HEIGHT, sb.cursorY + dy * 0.6f );
	return qtrue;
}

// the field typed in
static char *SB_FocusBuf( void ) {
	return sb.focus == 1 ? sb.name : sb.focus == 2 ? sb.newName : sb.focus == 4 ? sb.evName : sb.focus == 5 ? sb.placeName : sb.thingName;
}

static int SB_FocusSize( void ) {
	return sb.focus >= 3 ? (int)sizeof( sb.thingName ) : (int)sizeof( sb.name );
}

static qboolean SB_NameChar( int ch ) {
	return (qboolean)( ch >= 32 && ch < 127 && ch != '"' && ch != '\\' );
}

qboolean SB_KeyEvent( int key, qboolean down ) {
	if ( !SB_IsOpen() )
		return qfalse;
	if ( down && WG_PopupKey( key ) )
		return qtrue;
	// typing a name: every key is the field's
	if ( sb.focus ) {
		char *buf = SB_FocusBuf();

		if ( !down )
			return qtrue;
		if ( key == A_ENTER || key == A_KP_ENTER || key == A_TAB || key == A_MOUSE1 ) {
			if ( key == A_MOUSE1 && sb.pointer ) {
				sb.click = qtrue;
				sb.clickX = sb.cursorX;
				sb.clickY = sb.cursorY;
			}
			sb.focus = 0;
			WG_EditReset();
			return qtrue;
		}
		WG_EditKey( buf, SB_FocusSize(), key, SB_NameChar );
		return qtrue;
	}
	// the free camera's keys: held, flown with in SB_Fly; none of them reach the ship
	if ( SB_IsCamKey( key ) ) {
		sb.held[SB_CamKey( key )] = down;
		return qtrue;
	}
	if ( !down ) {
		if ( key == A_MOUSE1 )
			SB_GizmoRelease();
		return (qboolean)( key == A_MOUSE1 || key == A_TAB );
	}
	if ( key == A_TAB )
		return qtrue;
	if ( key == A_CAP_N || key == A_LOW_N ) {
		SB_Close();
		return qtrue;
	}
	// Mouse1: the panel's click over it, else placed where the pointer is
	if ( key == A_MOUSE1 && SB_OverPanel() ) {
		sb.click = qtrue;
		sb.clickX = sb.cursorX;
		sb.clickY = sb.cursorY;
		return qtrue;
	}
	// off the panel: an arrow of the picked thing grabbed first; on Things, a click picks what's there
	if ( key == A_MOUSE1 && SB_GizmoGrab() )
		return qtrue;
	if ( key == A_MOUSE1 && sb.tab == SB_THINGS && !sb.moving ) {
		sb.picked = SB_ThingAtPointer();
		return qtrue;
	}
	if ( key == A_MOUSE1 || key == A_ENTER || key == A_KP_ENTER ) {
		SB_Place();
		return qtrue;
	}
	if ( key == A_CAP_Q || key == A_LOW_Q || key == A_CAP_E || key == A_LOW_E ) {
		sb.yaw = AngleNormalize180( sb.yaw + ( key == A_CAP_Q || key == A_LOW_Q ? 15.0f : -15.0f ) );
		return qtrue;
	}
	if ( key == A_CAP_R || key == A_LOW_R || key == A_CAP_G || key == A_LOW_G ) {
		sb.pitch = Com_Clamp( -90.0f, 90.0f, sb.pitch + ( key == A_CAP_R || key == A_LOW_R ? -15.0f : 15.0f ) );
		return qtrue;
	}
	return qfalse;
}

void CL_Space_BuildChar( int ch ) {
	if ( !SB_IsOpen() )
		return;
	if ( WG_PopupChar( ch ) )
		return;
	if ( sb.focus )
		WG_EditChar( SB_FocusBuf(), SB_FocusSize(), ch, SB_NameChar );
}

qboolean CL_Space_BuildTyping( void ) {
	return (qboolean)( SB_IsOpen() && ( sb.focus || WG_PopupTyping() ) );
}

qboolean SB_Escape( void ) {
	if ( !SB_IsOpen() )
		return qfalse;
	if ( WG_PopupOpen() ) {
		WG_PopupClose();
		return qtrue;
	}
	if ( sb.focus ) {
		sb.focus = 0;
		return qtrue;
	}
	if ( sb.drag.on ) {
		SB_GizmoCancel();
		SPB_Message( "not moved" );
		return qtrue;
	}
	if ( sb.moving ) {
		sb.moving = 0;
		SPB_Message( "not moved" );
		return qtrue;
	}
	SB_Close();
	return qtrue;
}

qboolean SB_HoldsFire( void ) {
	return SB_IsOpen();
}

/*
===============================================================================

The ghost, in the scene

===============================================================================
*/

void SB_AddScene( const vec3_t cam ) {
	static const byte pickRing[4] = { 80, 200, 255, 70 }, ghostMark[4] = { 255, 220, 120, 120 };
	vec3_t pos, ang;
	const spThing_t *picked = SB_Thing( sb.picked );

	if ( !SB_IsOpen() )
		return;
	if ( picked && picked->num != sb.moving ) {
		const float r = picked->kind == SPT_FIELD ? picked->spread : Q_max( 200.0f, picked->solid > 0.0f ? picked->solid : 300.0f * picked->scale );

		SPB_AddMarker( picked->pos, r * 1.2f, cam, pickRing );
	}
	if ( ( sb.tab == SB_THINGS && !sb.moving ) || !SB_GhostPose( pos, ang ) )
		return;		// Things: no ghost, clicks pick
	if ( sb.moving ) {
		const spThing_t *t = SB_Thing( sb.moving );

		if ( !t ) {
			sb.moving = 0;
			return;
		}
		if ( t->kind == SPT_PLANET || t->kind == SPT_STAR )
			SPB_AddMarker( pos, 300.0f, cam, ghostMark );
		else if ( t->hModel )
			SPB_AddThingModel( *t, pos, ang, t->scale, cam, 130 );
		else
			SPB_AddMarker( pos, 300.0f, cam, ghostMark );
		return;
	}
	SB_UpdateGhost();
	const spThing_t &g = sb.ghost;

	switch ( g.kind ) {
	case SPT_ASTEROID: case SPT_DEBRIS: case SPT_STATION:
		SPB_AddThingModel( g, pos, ang, sb.scale, cam, 130 );
		break;
	case SPT_PLANET:
		break;		// drawn as a planet (SB_GhostPlanet)
	case SPT_STAR: {
		const byte starMark[4] = { 255, 235, 170, 200 };

		SPB_AddMarker( pos, 600.0f, cam, starMark );
		break;
	}
	case SPT_FIELD: {
		// its rocks round where it would go (made round the middle; moved here as drawn)
		const float yaw = DEG2RAD( ang[YAW] ), c = cosf( yaw ), s = sinf( yaw );
		int drawn = 0;

		for ( const spRock_t &r : g.rocks ) {
			vec3_t at;

			if ( r.model >= (int)g.hRocks.size() || drawn++ >= 150 )
				continue;
			at[0] = pos[0] + r.pos[0] * c - r.pos[1] * s;
			at[1] = pos[1] + r.pos[0] * s + r.pos[1] * c;
			at[2] = pos[2] + r.pos[2];
			SPB_AddModel( g.hRocks[r.model], at, vec3_origin, r.scale, cam, 70 );
		}
		SPB_AddMarker( pos, sb.spread, cam, pickRing );
		break;
	}
	default:
		SPB_AddMarker( pos, 300.0f, cam, ghostMark );
		break;
	}
}

/*
===============================================================================

The panel

===============================================================================
*/

static float SB_DrawPlace( float y ) {
	const spKind_t kind = SB_Kind();
	std::vector<const spCatalog_t *> entries;
	std::vector<const char *> names;
	std::vector<std::string> ids, shipNames;
	int k = sb.kind;

	if ( SB_Pick( y, "Place", &k, sbKindLabels, SB_KINDS ) && k != sb.kind ) {
		sb.kind = k;
		SB_DistanceFor( SB_Kind() );
	}
	y += SB_ROW;
	if ( kind == SPT_NPC ) {
		SPB_Ships( ids, shipNames );
		for ( const std::string &n : shipNames )
			names.push_back( n.c_str() );
		SB_Pick( y, "Ship", &sb.pick[sb.kind], names.data(), (int)names.size() );
	} else if ( kind == SPT_BEACON ) {
		SB_Pick( y, "Colour", &sb.beaconColor, sbBeaconColors, (int)ARRAY_LEN( sbBeaconColors ) );
	} else {
		SB_Entries( kind, entries );
		if ( kind == SPT_FIELD )
			names.push_back( "Asteroids (mixed)" );
		for ( const spCatalog_t *c : entries )
			names.push_back( c->label.c_str() );
		SB_Pick( y, kind == SPT_FIELD ? "Rocks" : "Which", &sb.pick[sb.kind], names.data(), (int)names.size() );
	}
	y += SB_ROW;
	if ( kind == SPT_PLANET || kind == SPT_STAR || kind == SPT_STATION || kind == SPT_BEACON ) {
		const wgStyle_t field = SB_Style( sbItem );

		SB_Label( y, "Name" );
		SB_Box( SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.focus == 3 ? sbHover : sbItem );
		WG_Field( &field, SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.thingName, (qboolean)( sb.focus == 3 ), "shown on maps",
			sb.cursorX, sb.cursorY );
		if ( SB_Clicked( SB_X + 92, y, SB_W - 100, SB_ROW - 2 ) ) {
			sb.focus = 3;
			WG_FieldClick( sb.thingName, sb.clickX, sb.clickY );
		}
		y += SB_ROW;
	}
	switch ( kind ) {
	case SPT_ASTEROID: case SPT_DEBRIS: case SPT_STATION:
		SB_Num( y, "Scale", &sb.scale, 0.25f, 0.05f, 50.0f, va( "%.2f", sb.scale ) );
		y += SB_ROW;
		if ( kind == SPT_STATION ) {
			SB_Num( y, "Docks within", &sb.dock, 250.0f, 0.0f, 20000.0f, sb.dock > 0.0f ? va( "%.0f", sb.dock ) : "no docking" );
			y += SB_ROW;
		}
		break;
	case SPT_PLANET:
		SB_Num( y, "Size", &sb.size, 1000.0f, 100.0f, 60000.0f, va( "%.0f", sb.size ) );
		y += SB_ROW;
		SB_Num( y, "Clouds", &sb.plClouds, 0.1f, 0.0f, 1.0f, va( "%.0f%%", sb.plClouds * 100.0f ) );
		y += SB_ROW;
		SB_Num( y, "Night lights", &sb.plLights, 0.1f, 0.0f, 1.0f, va( "%.0f%%", sb.plLights * 100.0f ) );
		y += SB_ROW;
		SB_Num( y, "Atmosphere", &sb.plAtmo, 0.1f, 0.0f, 1.0f, va( "%.0f%%", sb.plAtmo * 100.0f ) );
		y += SB_ROW;
		SB_Label( y, "Rings" );
		if ( SB_Button( SB_X + 92, y, SB_W - 100, sb.plRings ? "Yes" : "No", sb.plRings, NULL ) )
			sb.plRings = (qboolean)!sb.plRings;
		y += SB_ROW;
		if ( sb.plRings ) {
			SB_Num( y, "Ring width", &sb.plRingOuter, 0.1f, 1.6f, 6.0f, va( "%.1fx", sb.plRingOuter ) );
			y += SB_ROW;
		}
		SB_Num( y, "Tilt", &sb.plTilt, 5.0f, -90.0f, 90.0f, va( "%.0f", sb.plTilt ) );
		y += SB_ROW;
		if ( SB_Button( SB_X + 92, y, SB_W - 100, "Another look", qfalse, NULL ) )
			sb.plSeed = sb.plSeed * 1664525u + 1013904223u;
		y += SB_ROW;
		break;
	case SPT_STAR:
		SB_Num( y, "Size", &sb.size, 1000.0f, 100.0f, 60000.0f, va( "%.0f", sb.size ) );
		y += SB_ROW;
		break;
	case SPT_FIELD:
		{
			const wgStyle_t st = SB_Style( sbItem );
			const wgMouse_t m = SB_Mouse();

			SB_Label( y, "Shape" );
			WG_ChoiceList( &st, &m, SB_X + 92, y, SB_W - 100, SB_ROW - 2, &sb.shape, sbShapes, 2, qtrue );
		}
		y += SB_ROW;
		SB_IntNum( y, "Rocks", &sb.count, 5, 1, 150 );
		y += SB_ROW;
		SB_Num( y, "Spread", &sb.spread, 250.0f, 200.0f, 40000.0f, va( "%.0f", sb.spread ) );
		y += SB_ROW;
		SB_Num( y, "Smallest", &sb.minScale, 0.25f, 0.1f, 50.0f, va( "%.2f", sb.minScale ) );
		y += SB_ROW;
		SB_Num( y, "Biggest", &sb.maxScale, 0.25f, 0.1f, 50.0f, va( "%.2f", sb.maxScale ) );
		y += SB_ROW;
		if ( SB_Button( SB_X + 92, y, SB_W - 100, "Other rocks", qfalse, NULL ) )
			sb.seed = sb.seed * 1664525u + 1013904223u;
		y += SB_ROW;
		break;
	case SPT_NPC:
		{
			const wgStyle_t st = SB_Style( sbItem );
			const wgMouse_t m = SB_Mouse();

			SB_Label( y, "Mode" );
			WG_ChoiceList( &st, &m, SB_X + 92, y, SB_W - 100, SB_ROW - 2, &sb.mode, sbModes, 2, qtrue );
		}
		y += SB_ROW;
		{
			const wgStyle_t st = SB_Style( sbItem );
			const wgMouse_t m = SB_Mouse();

			SB_Label( y, "Pilots" );
			WG_ChoiceList( &st, &m, SB_X + 92, y, SB_W - 100, SB_ROW - 2, &sb.npcSkill, sbSkills, 4, qtrue );
		}
		y += SB_ROW;
		SB_IntNum( y, "How many", &sb.npcCount, 1, 1, 10 );
		y += SB_ROW;
		SB_Num( y, "Back after", &sb.respawn, 10.0f, 10.0f, 3600.0f, va( "%.0f s", sb.respawn ) );
		y += SB_ROW;
		break;
	default:
		break;
	}
	if ( kind != SPT_NPC && kind != SPT_BEACON ) {
		SB_Label( y, "Solid" );
		if ( SB_Button( SB_X + 92, y, SB_W - 100, sb.solid ? "Yes: ships bounce off" : "No: flown through", sb.solid, NULL ) )
			sb.solid = (qboolean)!sb.solid;
		y += SB_ROW;
	}
	SB_Num( y, "Distance", &sb.distance, SB_Ranged( kind ) ? 5000.0f : 250.0f, SB_Ranged( kind ) ? 5000.0f : 200.0f,
		SB_Ranged( kind ) ? 150000.0f : 20000.0f, va( "%.0f", sb.distance ) );
	y += SB_ROW;
	if ( !SB_Ranged( kind ) && kind != SPT_NPC && kind != SPT_BEACON ) {
		SB_Num( y, "Turn", &sb.yaw, 15.0f, -180.0f, 180.0f, va( "%.0f", sb.yaw ) );
		y += SB_ROW;
		if ( kind != SPT_FIELD ) {
			SB_Num( y, "Tilt", &sb.pitch, 15.0f, -90.0f, 90.0f, va( "%.0f", sb.pitch ) );
			y += SB_ROW;
		}
	}
	y += 4;
	if ( SB_Button( SB_X + 8, y, SB_W - 16, "Place it (Mouse1 off the panel, or Enter)", qfalse, NULL ) )
		SB_Place();
	return y + SB_ROW;
}

static const char *SB_ThingLabel( const spThing_t &t ) {
	std::string what = t.asset;
	const size_t slash = what.find_last_of( '/' );

	if ( !t.name.empty() && t.kind != SPT_NPC )
		return va( "%s: %s", spKindNames[t.kind], t.name.c_str() );
	for ( const spCatalog_t &c : SPB_Catalog() )
		if ( !Q_stricmp( c.path.c_str(), t.asset.c_str() ) )
			return va( "%s: %s", spKindNames[t.kind], c.label.c_str() );
	if ( t.kind == SPT_FIELD )
		return va( "field: %i rocks", t.count );
	if ( t.kind == SPT_NPC )
		return va( "npc: %i %s", t.count, t.name.empty() ? t.asset.c_str() : t.name.c_str() );
	if ( slash != std::string::npos )
		what = what.substr( slash + 1 );
	return va( "%s: %s", spKindNames[t.kind], what.c_str() );
}

static float SB_DrawThings( float y ) {
	spSector_t *s = SPB_Sector();
	vec3_t me, ang, axis[3];
	int count, first;
	qboolean scrolled;

	if ( !s || !SPB_Pose( me, ang, axis ) )
		return y;
	count = (int)s->things.size();
	if ( !count ) {
		SB_Text( SB_X + 8, y, SB_W - 16, "Nothing here yet: Place something", sbDim, qfalse );
		return y + SB_ROW;
	}
	if ( sb.pointer && sb.wheel && SB_Over( SB_X, y, SB_W, SB_LIST_ROWS * SB_ROW ) ) {
		sb.scroll += sb.wheel;
		sb.wheel = 0;
	}
	sb.scroll = Com_Clampi( 0, Q_max( 0, count - SB_LIST_ROWS ), sb.scroll );
	scrolled = WG_Scrollbar( SB_X + SB_W - 4 - WG_SCROLL_W, y, SB_LIST_ROWS * SB_ROW, count, SB_LIST_ROWS, &sb.scroll,
		sb.pointer ? sb.cursorX : -1.0f, sb.pointer ? sb.cursorY : -1.0f, &sb.click, sb.clickX, sb.clickY );
	first = sb.scroll;
	for ( int i = first; i < count && i < first + SB_LIST_ROWS; i++ ) {
		const spThing_t &t = s->things[i];
		const float ry = y + ( i - first ) * SB_ROW, w = SB_W - 12 - ( scrolled ? WG_SCROLL_W : 0 );
		const qboolean on = (qboolean)( t.num == sb.picked );

		SB_Box( SB_X + 4, ry, w, SB_ROW - 2, on ? sbItemOn : SB_Over( SB_X + 4, ry, w, SB_ROW - 2 ) ? sbHover : sbItem );
		SB_Text( SB_X + 8, ry + 1, w - 60, SB_ThingLabel( t ), sbWhite, qfalse );
		SB_Text( SB_X + w - 56, ry + 1, 56, va( "%.0f", Distance( me, t.pos ) ), sbDim, qfalse );
		if ( SB_Clicked( SB_X + 4, ry, w, SB_ROW - 2 ) )
			sb.picked = on ? 0 : t.num;
	}
	y += SB_LIST_ROWS * SB_ROW + 4;
	{
		const spThing_t *t = SB_Thing( sb.picked );
		const float bw = ( SB_W - 16 - 8 ) / 3.0f;

		if ( !t ) {
			SB_Text( SB_X + 8, y, SB_W - 16, "Pick one to move it, remove it or go to it", sbDim, qfalse );
			return y + SB_ROW;
		}
		if ( SB_Button( SB_X + 8, y, bw, sb.moving == t->num ? "Moving..." : "Move", (qboolean)( sb.moving == t->num ), NULL ) ) {
			// it becomes the ghost, as far ahead as it is now
			sb.moving = sb.moving == t->num ? 0 : t->num;
			if ( sb.moving ) {
				sb.distance = Distance( me, t->pos );
				SB_DistanceFor( t->kind );
				SPB_Message( "moving it: fly or use the wheel, then Mouse1 or Enter; Esc leaves it" );
			}
		}
		if ( SB_Button( SB_X + 12 + bw, y, bw, sb.removeAsked == t->num && cls.realtime - sb.removeAskedAt < 3000 ? "Sure?" : "Remove", qfalse, sbDanger ) ) {
			if ( sb.removeAsked == t->num && cls.realtime - sb.removeAskedAt < 3000 ) {
				if ( SB_Send( "remove", va( ",\"num\":%i", t->num ), "removed" ) )
					sb.picked = sb.moving = 0;
				sb.removeAsked = 0;
			} else {
				sb.removeAsked = t->num;
				sb.removeAskedAt = cls.realtime;
			}
		}
		if ( SB_Button( SB_X + 16 + bw * 2, y, bw, "Go to it", qfalse, NULL ) )
			SB_GoTo( t );
		if ( t->kind == SPT_PLANET ) {
			const wgStyle_t field = SB_Style( sbItem );
			const char *here = NET_AdrToString( &clc.serverAddress );

			y += SB_ROW + 4;
			SB_Text( SB_X + 8, y, SB_W - 16, t->server.empty() ? "Landed on: no server yet" : va( "Landed on: %s%s%s", t->server.c_str(),
				t->place.empty() ? "" : ", ", t->place.c_str() ), sbDim, qfalse );
			y += SB_ROW;
			SB_Label( y, "Place" );
			SB_Box( SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.focus == 5 ? sbHover : sbItem );
			WG_Field( &field, SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.placeName, (qboolean)( sb.focus == 5 ), "e.g. Mos Eisley",
				sb.cursorX, sb.cursorY );
			if ( SB_Clicked( SB_X + 92, y, SB_W - 100, SB_ROW - 2 ) ) {
				sb.focus = 5;
				WG_FieldClick( sb.placeName, sb.clickX, sb.clickY );
			}
			y += SB_ROW;
			{
				const float hw = ( SB_W - 20 ) / 2.0f;

				// landed on, it's this server: an admin links it from the server it goes to
				if ( SB_Button( SB_X + 8, y, hw, "Lands on this server", qfalse, NULL ) ) {
					std::string f = va( ",\"num\":%i,\"extra\":{\"server\":", t->num );

					CL_Presence_Json( f, here );
					f += ",\"place\":";
					CL_Presence_Json( f, sb.placeName[0] ? sb.placeName : cl.mapname[0] ? COM_SkipPath( cl.mapname ) : "" );
					f += "}";
					SB_Send( "edit", f, va( "%s: landed on, it's this server now", t->name.empty() ? "the planet" : t->name.c_str() ) );
				}
				if ( SB_Button( SB_X + 12 + hw, y, hw, "No landing", qfalse, NULL ) )
					SB_Send( "edit", va( ",\"num\":%i,\"extra\":{\"server\":\"\",\"place\":\"\"}", t->num ), "no landing there now" );
			}
		}
	}
	return y + SB_ROW;
}

static float SB_DrawSector( float y ) {
	spSector_t *s = SPB_Sector();
	std::vector<const char *> skies;
	std::vector<std::string> skyPaths;
	vec3_t me, ang, axis[3];
	const wgStyle_t field = SB_Style( sbItem );

	if ( !s || !SPB_Pose( me, ang, axis ) )
		return y;
	for ( const spCatalog_t &c : SPB_Catalog() ) {
		if ( c.kind == "sky" ) {
			skies.push_back( c.label.c_str() );
			skyPaths.push_back( c.path );
		}
	}
	std::vector<const char *> facs( 1, "No one's" );
	std::vector<std::string> facIds( 1, "" );

	for ( auto &it : SPB_Factions() ) {
		facs.push_back( it.second.name.c_str() );
		facIds.push_back( it.first );
	}
	// the form filled from the sector when it's another
	if ( sb.formFor != s->id ) {
		sb.formFor = s->id;
		Q_strncpyz( sb.name, s->name.c_str(), sizeof( sb.name ) );
		sb.radius = s->radius;
		sb.galaxyX = s->galaxyX;
		sb.galaxyY = s->galaxyY;
		sb.traffic = Com_Clampi( 0, 2, s->traffic );
		sb.faction = 0;
		for ( size_t i = 0; i < facIds.size(); i++ )
			if ( facIds[i] == s->faction )
				sb.faction = (int)i;
		sb.sky = 0;
		for ( size_t i = 0; i < skyPaths.size(); i++ )
			if ( !Q_stricmp( skyPaths[i].c_str(), s->sky.c_str() ) )
				sb.sky = (int)i;
	}
	SB_Label( y, "Name" );
	SB_Box( SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.focus == 1 ? sbHover : sbItem );
	WG_Field( &field, SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.name, (qboolean)( sb.focus == 1 ), "its name", sb.cursorX, sb.cursorY );
	if ( SB_Clicked( SB_X + 92, y, SB_W - 100, SB_ROW - 2 ) ) {
		sb.focus = 1;
		WG_FieldClick( sb.name, sb.clickX, sb.clickY );
	}
	y += SB_ROW;
	SB_Pick( y, "Sky", &sb.sky, skies.data(), (int)skies.size() );
	y += SB_ROW;
	SB_Pick( y, "Faction", &sb.faction, facs.data(), (int)facs.size() );
	y += SB_ROW;
	SB_Pick( y, "Traffic", &sb.traffic, sbTraffic, (int)ARRAY_LEN( sbTraffic ) );
	y += SB_ROW;
	SB_Num( y, "Edge at", &sb.radius, 5000.0f, 5000.0f, 100000.0f, va( "%.0f", sb.radius ) );
	y += SB_ROW;
	SB_Num( y, "Galaxy across", &sb.galaxyX, 0.1f, 0.0f, 10.0f, va( "%.1f", sb.galaxyX ) );
	y += SB_ROW;
	SB_Num( y, "Galaxy up", &sb.galaxyY, 0.1f, 0.0f, 10.0f, va( "%.1f", sb.galaxyY ) );
	y += SB_ROW + 2;
	if ( SB_Button( SB_X + 8, y, SB_W - 16, "Save these", qfalse, NULL ) ) {
		std::string f = ",\"name\":";

		CL_Presence_Json( f, sb.name );
		if ( sb.sky < (int)skyPaths.size() ) {
			f += ",\"sky\":";
			CL_Presence_Json( f, skyPaths[sb.sky].c_str() );
		}
		f += ",\"faction\":";
		CL_Presence_Json( f, facIds[Com_Clampi( 0, (int)facIds.size() - 1, sb.faction )].c_str() );
		f += va( ",\"radius\":%g,\"galaxy\":[%g,%g],\"traffic\":%i", sb.radius, sb.galaxyX, sb.galaxyY, sb.traffic );
		SB_Send( "settings", f, "the sector's settings saved" );
		sb.formFor.clear();		// filled again from what comes back
	}
	y += SB_ROW;
	{
		const float bw = ( SB_W - 20 ) / 2.0f;

		if ( SB_Button( SB_X + 8, y, bw, "Spawn here", qfalse, NULL ) )
			SB_Send( "settings", va( ",\"spawn\":[%.0f,%.0f,%.0f,%.0f]", me[0], me[1], me[2], ang[YAW] ), "ships start here now" );
		if ( SB_Button( SB_X + 12 + bw, y, bw, "Arrival here", qfalse, NULL ) )
			SB_Send( "settings", va( ",\"arrive\":[%.0f,%.0f,%.0f,%.0f]", me[0], me[1], me[2], ang[YAW] ), "ships come out of hyperspace here now" );
	}
	y += SB_ROW + 10;
	SB_Text( SB_X + 8, y, SB_W - 16, "A new sector, blank, at the galaxy spot above:", sbCyan, qfalse );
	y += SB_ROW;
	SB_Label( y, "Its name" );
	SB_Box( SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.focus == 2 ? sbHover : sbItem );
	WG_Field( &field, SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.newName, (qboolean)( sb.focus == 2 ), "a new sector", sb.cursorX, sb.cursorY );
	if ( SB_Clicked( SB_X + 92, y, SB_W - 100, SB_ROW - 2 ) ) {
		sb.focus = 2;
		WG_FieldClick( sb.newName, sb.clickX, sb.clickY );
	}
	y += SB_ROW;
	if ( SB_Button( SB_X + 8, y, SB_W - 16, "Make it (then H to jump there)", qfalse, NULL ) ) {
		std::string f = ",\"name\":";

		if ( !sb.newName[0] ) {
			SPB_Message( "name it first" );
		} else {
			CL_Presence_Json( f, sb.newName );
			f += va( ",\"galaxy\":[%g,%g]", sb.galaxyX, sb.galaxyY );
			if ( SB_Send( "create", f, va( "%s made: H, the galaxy map, to jump there", sb.newName ) ) )
				sb.newName[0] = '\0';
		}
	}
	return y + SB_ROW;
}

// the palette's colour nearest c
static int SB_NearestColor( const vec3_t c ) {
	int best = 0;
	float bestD = 1e9f;

	for ( int i = 0; i < (int)ARRAY_LEN( sbNebulaHex ); i++ ) {
		const char *h = sbNebulaHex[i];
		const float r = strtol( std::string( h + 1, 2 ).c_str(), NULL, 16 ) / 255.0f, g = strtol( std::string( h + 3, 2 ).c_str(), NULL, 16 ) / 255.0f,
			b = strtol( std::string( h + 5, 2 ).c_str(), NULL, 16 ) / 255.0f;
		const float d = ( r - c[0] ) * ( r - c[0] ) + ( g - c[1] ) * ( g - c[1] ) + ( b - c[2] ) * ( b - c[2] );

		if ( d < bestD ) {
			bestD = d;
			best = i;
		}
	}
	return best;
}

// how the sector looks: its nebula and its light (each change seen when C1B3R has it)
static float SB_DrawLook( float y ) {
	spSector_t *s = SPB_Sector();

	if ( !s )
		return y;
	if ( sb.lookFor != s->id + va( "|%i", s->version ) ) {
		sb.lookFor = s->id + va( "|%i", s->version );
		sb.nebula = s->nebula;
		sb.ambient = s->ambient;
		sb.sun = s->sun;
		sb.nebulaColor = SB_NearestColor( s->nebulaColor );
		sb.nebulaAccent = SB_NearestColor( s->nebulaAccent );
		sb.nebulaSeed = s->nebulaSeed;
	}
	SB_Text( SB_X + 8, y, SB_W - 16, "The nebula over the stars:", sbCyan, qfalse );
	y += SB_ROW;
	SB_Num( y, "How much", &sb.nebula, 0.05f, 0.0f, 1.0f, sb.nebula > 0.0f ? va( "%.0f%%", sb.nebula * 100.0f ) : "none" );
	y += SB_ROW;
	SB_Pick( y, "Colour", &sb.nebulaColor, sbNebulaNames, (int)ARRAY_LEN( sbNebulaNames ) );
	y += SB_ROW;
	SB_Pick( y, "Accent", &sb.nebulaAccent, sbNebulaNames, (int)ARRAY_LEN( sbNebulaNames ) );
	y += SB_ROW;
	if ( SB_Button( SB_X + 92, y, SB_W - 100, "Another shape", qfalse, NULL ) )
		sb.nebulaSeed = ( sb.nebulaSeed * 1664525u + 1013904223u ) & 0xFFFFFF;
	y += SB_ROW + 4;
	SB_Text( SB_X + 8, y, SB_W - 16, "Its light:", sbCyan, qfalse );
	y += SB_ROW;
	SB_Num( y, "Ambient", &sb.ambient, 0.02f, 0.0f, 0.5f, va( "%.0f%%", sb.ambient * 100.0f ) );
	y += SB_ROW;
	SB_Num( y, "Sun", &sb.sun, 0.1f, 0.3f, 2.0f, va( "x%.1f", sb.sun ) );
	y += SB_ROW + 4;
	if ( SB_Button( SB_X + 8, y, SB_W - 16, "Save the look", qfalse, NULL ) ) {
		SB_Send( "settings", va( ",\"look\":{\"nebula\":%g,\"nebulaColor\":\"%s\",\"nebulaAccent\":\"%s\",\"nebulaSeed\":%u,"
			"\"ambient\":%g,\"sun\":%g}", sb.nebula, sbNebulaHex[Com_Clampi( 0, (int)ARRAY_LEN( sbNebulaHex ) - 1, sb.nebulaColor )],
			sbNebulaHex[Com_Clampi( 0, (int)ARRAY_LEN( sbNebulaHex ) - 1, sb.nebulaAccent )], sb.nebulaSeed, sb.ambient, sb.sun ),
			"the sector's look saved: everyone flying here sees it" );
		sb.lookFor.clear();
	}
	y += SB_ROW + 4;
	SB_Text( SB_X + 8, y, SB_W - 16, "Ambient: the dark sides' light. Sun: its strength", sbDim, qfalse );
	return y + SB_ROW;
}

// an admin's event where they fly (C1B3R's /v2/space/event): its own request, answered by CL_SpaceLife_Frame
static float SB_DrawEvents( float y ) {
	spSector_t *s = SPB_Sector();
	std::vector<std::string> ids, shipNames;
	std::vector<const char *> ships, ats, tos;
	std::vector<int> atNums, toNums;
	const wgStyle_t field = SB_Style( sbItem );

	if ( !s )
		return y;
	SPB_Ships( ids, shipNames );
	for ( const std::string &n : shipNames )
		ships.push_back( n.c_str() );
	ats.push_back( "Ahead of me" );
	atNums.push_back( 0 );
	for ( const spThing_t &t : s->things ) {
		if ( t.kind == SPT_BEACON ) {
			ats.push_back( t.name.empty() ? va( "Beacon #%i", t.num ) : t.name.c_str() );
			atNums.push_back( t.num );
		} else if ( t.kind == SPT_STATION || t.kind == SPT_PLANET ) {
			tos.push_back( t.name.empty() ? va( "%s #%i", spKindNames[t.kind], t.num ) : t.name.c_str() );
			toNums.push_back( t.num );
		}
	}
	SB_Pick( y, "Event", &sb.event, sbEvents, (int)ARRAY_LEN( sbEvents ) );
	y += SB_ROW;
	SB_Label( y, "Name" );
	SB_Box( SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.focus == 4 ? sbHover : sbItem );
	WG_Field( &field, SB_X + 92, y, SB_W - 100, SB_ROW - 2, sb.evName, (qboolean)( sb.focus == 4 ),
		sb.event == 1 ? "what's in distress" : "what they're called", sb.cursorX, sb.cursorY );
	if ( SB_Clicked( SB_X + 92, y, SB_W - 100, SB_ROW - 2 ) ) {
		sb.focus = 4;
		WG_FieldClick( sb.evName, sb.clickX, sb.clickY );
	}
	y += SB_ROW;
	if ( sb.event != 1 ) {
		SB_Pick( y, "Ship", &sb.evShip, ships.data(), (int)ships.size() );
		y += SB_ROW;
		if ( sb.evCount < 1 )
			sb.evCount = 3;
		SB_IntNum( y, "How many", &sb.evCount, 1, 1, sb.event == 2 ? 5 : 10 );
		y += SB_ROW;
	}
	if ( sb.event == 0 ) {
		const wgStyle_t st = SB_Style( sbItem );
		const wgMouse_t m = SB_Mouse();

		SB_Label( y, "Mode" );
		WG_ChoiceList( &st, &m, SB_X + 92, y, SB_W - 100, SB_ROW - 2, &sb.evMode, sbModes, 2, qtrue );
		y += SB_ROW;
	}
	if ( sb.event != 2 ) {
		SB_Pick( y, "Where", &sb.evAt, ats.data(), (int)ats.size() );
		y += SB_ROW;
	} else {
		SB_Pick( y, "Bound for", &sb.evTo, tos.data(), (int)tos.size() );
		y += SB_ROW;
	}
	if ( sb.event == 1 ) {
		if ( sb.evMinutes < 1.0f )
			sb.evMinutes = 10.0f;
		SB_Num( y, "For", &sb.evMinutes, 5.0f, 1.0f, 60.0f, va( "%.0f min", sb.evMinutes ) );
		y += SB_ROW;
	}
	y += 4;
	if ( SB_Button( SB_X + 8, y, SB_W - 16, "Start it", qfalse, NULL ) ) {
		const char *what = sb.event == 0 ? "wave" : sb.event == 1 ? "distress" : "convoy";
		const char *ship = ids.empty() ? "" : ids[Com_Clampi( 0, (int)ids.size() - 1, sb.evShip )].c_str();
		const int at = atNums[Com_Clampi( 0, (int)atNums.size() - 1, sb.evAt )];
		const int to = toNums.empty() ? 0 : toNums[Com_Clampi( 0, (int)toNums.size() - 1, sb.evTo )];

		if ( sb.event == 2 && toNums.empty() )
			SPB_Message( "a convoy needs a station or planet here to go to" );
		else if ( sb.event == 1 && !sb.evName[0] )
			SPB_Message( "name what's in distress first" );
		else
			CL_SpaceLife_Event( what, ship, sb.evCount, sb.evMode ? "passive" : "aggressive", at, to, sb.evMinutes, sb.evName );
	}
	y += SB_ROW;
	if ( SB_Button( SB_X + 8, y, SB_W - 16, "End this sector's events", qfalse, sbDanger ) )
		CL_SpaceLife_Event( "clear", "", 0, "", 0, 0, 0.0f, "" );
	y += SB_ROW + 4;
	SB_Text( SB_X + 8, y, SB_W - 16, "Or /space event, for binds and the Storyteller", sbDim, qfalse );
	return y + SB_ROW;
}

void SB_Draw( void ) {
	static const char *tabs[] = { "Place", "Things", "Sector", "Events", "Look" };
	spSector_t *s = SPB_Sector();
	float y = SB_Y;

	if ( !SB_IsOpen() || !s )
		return;
	{
		wgMouse_t m = SB_Mouse();

		WG_PopupBegin( &m );
	}
	// the picked thing's arrows, under the panel
	{
		const spThing_t *t = SB_Thing( sb.picked );
		gzView_t v;
		vec3_t pivot;
		float k;

		if ( t && !sb.moving && SB_GizmoView( t->pos, &v, pivot, &k ) )
			GZ_Draw( &v, pivot, sb.drag.on ? sb.drag.axis : SB_OverPanel() ? -1 : GZ_Hit( &v, pivot, sb.cursorX, sb.cursorY ) );
	}
	SB_Box( SB_X, SB_Y - 4, SB_W, 380, sbBack );
	SB_Text( SB_X + 6, y, SB_W - 12, va( "Building: %s", s->name.c_str() ), sbCyan, qfalse );
	y += SB_ROW;
	for ( int i = 0; i < 5; i++ ) {
		const float w = ( SB_W - 20 ) / 5.0f;

		if ( SB_Button( SB_X + 6 + i * ( w + 2 ), y, w, tabs[i], (qboolean)( sb.tab == i ), NULL ) ) {
			sb.tab = (sbTab_t)i;
			sb.focus = 0;
		}
	}
	y += SB_ROW + 4;
	if ( sb.tab == SB_PLACE )
		y = SB_DrawPlace( y );
	else if ( sb.tab == SB_THINGS )
		y = SB_DrawThings( y );
	else if ( sb.tab == SB_SECTOR )
		y = SB_DrawSector( y );
	else if ( sb.tab == SB_EVENTS )
		y = SB_DrawEvents( y );
	else
		y = SB_DrawLook( y );
	SB_Text( SB_X + 6, SB_Y + 346, SB_W - 12, "WASD fly   Space/C up/down   Shift fast   Right mouse look", sbDim, qfalse );
	SB_Text( SB_X + 6, SB_Y + 356, SB_W - 12, "Wheel nearer/farther   Ctrl+wheel size   Q/E turn   R/G tilt", sbDim, qfalse );
	SB_Text( SB_X + 6, SB_Y + 366, SB_W - 12, "Mouse1/Enter place   N or Esc close", sbDim, qfalse );
	sb.click = qfalse;
	sb.wheel = 0;
	WG_DrawOverlay();
	if ( !sb.held[A_MOUSE2] ) {
		re->SetColor( NULL );
		re->DrawStretchPic( sb.cursorX, sb.cursorY, 32, 32, 0, 0, 1, 1, cls.cursorShader );
	}
}

// the planet being placed, where it would go (drawn by the planets' passes, as a planet is)
spThing_t *SB_GhostPlanet( vec3_t pos ) {
	vec3_t ang;

	if ( !SB_IsOpen() || sb.moving || SB_Kind() != SPT_PLANET || !SB_GhostPose( pos, ang ) )
		return NULL;
	SB_UpdateGhost();
	VectorCopy( pos, sb.ghost.pos );
	return &sb.ghost;
}
