/*
===========================================================================
Copyright (C) 2026 OpenJK-rpmod contributors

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

// cl_space.cpp -- space travel: flying a ship in a galaxy shared by every server's games
//
// /space launch: the character stays where they are on the ground server, still (their commands
// sent empty), while the game shows them flying a ship. The ships and sectors are C1B3R's
// (/v2/space/content); the flight is launched there (/v2/space/launch, cl_spacenet.cpp), and from
// then on our ship's place goes to C1B3R 30 times a second, and the other ships in the sector come
// back 20 times a second, drawn 100 ms behind so they move smoothly.
//
// The view is all ours while flying: a scene without the world, drawn in two passes (the sector's
// sky and planet, then the station and the ships), round the camera (a floating origin: sector
// distances are past what floats keep precise). Things past SP_NEAR are drawn nearer and smaller,
// the same size on screen, as the renderer sees 2048 units at most in a scene without a world.
//
// Ship maps (S2): a ship file with a map is a ship the crew walks on the ground server. On such a
// map the game asks C1B3R every few seconds whether its ship is in space (/v2/space/mapship); if so
// it's aboard as crew (/v2/space/board: snapshots, no poses), and space is drawn where the map's
// sky is, from where the ship is in the sector, the way a 3D skybox is (CL_Space_SkyScene). Use at
// the helm spot (or /space helm) flies it: the character stays put, the view stays the ship's own
// (out of its windows; V for the view from outside), the poses move the ship for everyone aboard.
//
// Combat (S3): Mouse1 at the helm (or in a free flight) fires the ship's guns along its nose; Use at
// a ship map's turret spot mans it, and Attack fires where the character looks. Shots go to C1B3R,
// which moves the bolts and says what they hit; we only draw what it says (bolts, hits, ships blown
// up), and show the hull and shield it gives for our ship and the others.
//
// The galaxy: H opens the galaxy map, the sectors where they lie; one picked, C1B3R calculates the
// jump (longer the farther), counts down ten seconds, and puts the ship, and everyone aboard a map's
// ship, in that sector (SECTOR), safe from fire for 10 s. The jump is a short cinematic here: the camera
// pulls out, the ship speeds off, a blue vortex round the way into the other
// sector. F near a sector's station, slowly, docks (repaired, out of the fight); M shows the sector's map.

#include "cl_space.h"
#include "cl_space_local.h"
#include <algorithm>
#include "cl_presence.h"
#include "cl_widgets.h"
#include <map>
#include <string>
#include <vector>

#define SP_SCENE		0.125f		// the ships and stations are drawn this much smaller and nearer: the same picture, but
									// with room for true depth out to SP_NEAR / SP_SCENE (a big ship's camera is far back)
#define SP_NEAR			1400.0f		// nearer than this (once smaller), drawn where it is
#define SP_FAR			1950.0f		// everything farther squeezed in before this
#define SP_BOX			900.0f		// the sky's polygons round the camera
#define SP_SHELL_RANGE	15000.0f	// ships nearer than this get their light shells (cl_spaceShipLight)
#define SP_INTERP_MS	100			// other ships drawn this far behind
#define SP_EXTRAP_MS	250			// and run on at most this far past their last word
#define SP_GONE_MS		3000		// not in a snapshot this long: gone
#define SP_LOST_MS		3000		// C1B3R silent this long: "signal lost"
#define SP_GIVEUP_MS	15000		// and this long: back to the ground
#define SP_STATES		16
#define SP_BOLT_LIFE	2000		// ms a bolt is drawn (as long as C1B3R lets one fly)
#define SP_FLASH_MS		300			// a hit's flash
#define SP_BLAST_MS		1400		// a ship blown up
#define SP_TARGET_DOT	0.97f		// a ship within ~14 degrees of the nose is the target
#define SP_HYPER_MS		3800		// the jump's cinematic: from the countdown's end to out of hyperspace
#define SP_DEPART_MS	1300		// of it: the camera out and the ship speeding off, then the tunnel
#define SP_JUMP_WAIT	4500		// C1B3R's SECTOR not in by this long into it: the jump didn't happen
#define SP_DOCK_SPEED	400.0f
#define SP_UNDOCK_SAFE_MS	3000		// C1B3R's: a ship out of its berth can't fire or be hurt this long (space.py dock)
#define SP_DOCK_TOUCH	800.0f		// up against a station: this near its hull docks too (C1B3R's DOCK_TOUCH)
#define SP_PUFFS		700			// smoke, fire, sparks and fireballs at once, at most
#define SP_DUST			90			// the specks of dust round the camera that show we move
#define SP_DUST_BOX		1200.0f		// half the size of the box they're in
#define SP_HEAT_COOLED	0.3f		// an overheated ship fires again from this (as C1B3R has it)
#define SP_MOVE_HEAT	0.15f		// of the guns' bar a maneuver takes (C1B3R's MOVE_HEAT)
#define SP_HEAT_TRUST_MS	400		// after a shot of ours, C1B3R's heat may not have it yet

const char *spKindNames[SPT_KINDS] = { "asteroid", "debris", "station", "field", "planet", "star", "npc", "beacon" };
static const char *spFaces[6] = { "rt", "lf", "bk", "ft", "up", "dn" };	// the renderer's order: +X -X +Y -Y up down

typedef struct {
	float	v[4];					// x y z on the map, how near to man it
	float	yaw, arc;				// the way it faces on the map, and how far round it turns (360: all the way)
} spTurret_t;

// a weapon: one fitted (C1B3R's w1=, w2=: lasers, ions, proton torpedoes, concussion missiles), or a ship
// file's guns (lasers: others' ships, NPCs). Its kind in C1B3R's order (spacecontent.WEAPON_KINDS)
enum { SPW_LASER, SPW_ION, SPW_TORPEDO, SPW_MISSILE, SPW_KINDS };
static const char *spWeaponNames[SPW_KINDS] = { "laser", "ion", "torpedo", "missile" };
static const char *spAmmoNames[SPW_KINDS] = { "", "", "Torpedoes", "Missiles" };

typedef struct {
	int			kind;
	float		damage, speed, refire, homing;	// homing: degrees a second it turns toward its target
	int			ammo;				// shots from full (torpedoes, missiles); 0: fired off the heat bar
} spWeapon_t;

typedef struct {
	std::string	id, name, model;
	float		scale, radius, maxSpeed, boost, accel, turnRate, rollRate, hull, shield;
	qhandle_t	hModel;
	std::string	map;				// a ship map: walked, flown from its helm
	vec3_t		helmOrg;			// the helm on the map, the yaw its nose points along, how near to take it
	float		helmYaw, helmRadius;
	float		weaponDamage, weaponSpeed, weaponRefire;	// its file's guns (no damage: none)
	spWeapon_t	weapons[2];			// what it fires: Mouse1's, Mouse2's (ours: what's fitted, C1B3R says)
	int			numWeapons;
	float		heatShots, heatSeconds, heatDelay;	// the weapons' bar: shots from full, seconds back to full, ms before it starts
	float		boostTime, boostRecharge;	// seconds of boost from full, and back to full
	std::vector<spTurret_t>	turrets;	// a ship map's turret spots
	std::string	engineSound, flybySound;	// its engine's hum (louder with the throttle), and as it passes near
	sfxHandle_t	sEngine, sFlyby;
	std::string	hyperSound;			// its hyperdrive (Imperial ships': hyperstartimp)
	sfxHandle_t	sHyper;
	std::vector<std::string>	skins;	// its model's skins (model_<skin>.skin), for Looks
	CGhoul2Info_v	*g2;			// a Ghoul2 model's (JEDI_Vehicles'): drawn with it, hModel 0
	qhandle_t	hSkin;				// a Ghoul2 model's model_default.skin: its textures (the model's own names aren't)
	float		zMid;				// a Ghoul2 model's middle, up from its origin (vehicles stand on theirs): drawn round its middle
} spShip_t;

// a ship's look (C1B3R's /v2/space/look): its skin, paint over the hull, trim over its parts, parts bolted on
typedef struct {
	std::string	model;
	vec3_t		org, ang;			// on the hull's model, in its own units and axes
	float		scale;
	qhandle_t	hModel;
} spPart_t;

typedef struct {
	int			version;
	std::string	skin;
	qhandle_t	hSkin;
	byte		paint[4], trim[4];	// colour, and how strong (0: none)
	std::vector<spPart_t>	parts;
	qboolean	hasEngine;			// its engine's glow placed by hand: where (model units), its jet's pitch and yaw
	vec3_t		engineOrg;			// from straight back, two glows this far apart (0: one), how big
	float		enginePitch, engineYaw, engineSpread, engineSize;
} spLook_t;

typedef struct {
	int		time;
	vec3_t	pos, ang, vel;
} spState_t;

typedef struct spOther_s {
	spState_t	st[SP_STATES];
	int			count, head;			// head: the newest
	int			lastSeen;
	std::string	ship, name;
	float		hull, shield;			// 0 to 1
	int			kind;					// 0 a player's, 1 a passive NPC, 2 an aggressive one
	int			item, look;				// the ship item it is, and its look's version (0: none)
	qboolean	wingmate;				// in our wing (asked each frame of cl_spacelife)
} spOther_t;

typedef struct {
	vec3_t	pos, dir;				// where its head is now, the way it flies
	float	speed;
	int		born, last;				// last: when it was moved
	int		owner;
	int		kind;					// SPW_*
	int		target;					// a torpedo's or missile's: the ship it turns toward, -1 none
} spBolt_t;

typedef struct {
	vec3_t	pos;
	int		born;
	qboolean	blast;				// a ship blown up, else a hit's flash
	int		kind;					// the weapon that hit (SPW_*)
} spFlash_t;
// the HUD's: a hit of ours (on the reticle, and an X where a ship we blew up was), or one on us (an arc
// on the ring round the middle, the side it came from)
typedef struct {
	int			at;
	vec3_t		pos;				// ours: where it hit; on us: the way it came from
	qboolean	kill, shield;		// shield: its shield took it
} spMark_t;

// a bit of smoke, fire, a fireball or a spark: drawn from born (it may be later) for life ms
typedef struct {
	vec3_t		pos, vel;
	int			born, life;
	float		size0, size1;		// its radius as it starts and ends
	float		rotation;
	float		shaderTime;			// a fireball's animation starts then (the view's time, seconds)
	qhandle_t	shader;
	byte		rgba[4];
	qboolean	line;				// a spark: a streak along its way
} spPuff_t;

typedef enum { SP_OFF, SP_CONTENT, SP_LAUNCHING, SP_FLYING, SP_ABOARD } spMode_t;	// ABOARD: a map's ship, crew or at its helm

static struct {
	spMode_t	mode;
	std::map<std::string, spShip_t>		ships;
	std::map<std::string, spSector_t>	sectors;
	std::vector<spCatalog_t>			catalog;
	std::map<std::string, spFaction_t>	factions;
	qboolean	contentKnown;
	int			listVersion;			// the sector list's, as C1B3R last said
	qboolean	refreshing;				// the content asked again while flying (sectors made or removed)
	std::string	sectorAsked;			// a sector's lines asked for (it changed), and the version that was for
	int			sectorAskedVersion, sectorAskedAt;
	std::string	wantShip, wantSector;

	// our flight
	spShip_t	*ship;
	spSector_t	*sector;
	int			id;
	vec3_t		pos, ang, vel;
	vec3_t		axis[3];
	float		speed, throttle;
	float		pendingYaw, pendingPitch;	// the mouse's turn, given out at the ship's rate
	qboolean	held[MAX_KEYS];
	qboolean	cockpit;				// the view from the cockpit, else from behind
	int			lastFrame;

	std::map<int, spOther_t>	others;

	// combat
	float		hull, shield;			// our own ship's, 0 to 1, as C1B3R says
	int			lastShot;				// a shot off the heat bar
	int			lastShots[2];			// each weapon's last shot
	int			ammo[2];				// each weapon's shots left (C1B3R's, run on here), -1 not one with shots
	int			ionizedUntil;			// an ion bolt hit us: sluggish till then (half the turn, no boost)
	int			shakeUntil;				// a torpedo or missile hit us: the view shakes till then
	int			noWeaponSaid;			// when "no weapon fitted" was last said
	spShip_t	own;					// the ship we fly: its file's, by the numbers its fitted components make (C1B3R's)
	int			ownItem, ownLook;		// the ship item we fly, and its look's version
	float		boostLeft;				// the boost bar, 0 to 1; at 0 no boost till it's back to a quarter
	qboolean	boostSpent, boostHeld;	// boostHeld: /space boost on (a bind's, as Shift held)
	float		zoom;					// the outside views' distance, times this (the mouse wheel)
	float		heat;					// the weapons' bar, 0 to 1 (C1B3R's, run on between snapshots); -1 no weapon
	qboolean	overheated;				// at 0: nothing fires till it's back to SP_HEAT_COOLED
	std::vector<spBolt_t>	bolts;
	std::vector<spFlash_t>	flashes;
	// the HUD's
	std::vector<spMark_t>	marks, hurts;	// hits of ours; hits on us
	std::map<int, std::pair<int, int>>	hitBy;	// each ship's last hit: whose bolt, and when (a kill's credit)
	float		pain;					// the red at the screen's edges, as it was at painAt
	int			painAt;
	int			targetFlashAt;			// our bolt hit the target: its box flashes (white, blue on its shield)
	qboolean	targetFlashShield;
	float		pipX, pipY;				// the lead pip, smoothed
	int			pipAt;
	int			hudFont;
	int			turret;					// manning this turret of the map's ship (1 on), 0 none
	qboolean	attackHeld;
	int			target;					// the ship nearest the nose, -1 none
	float		fovX, fovY;				// the last view's, for the target box
	qhandle_t	hBoltCore, hBoltGlow, hFlash, hIonCore, hIonGlow;
	sfxHandle_t	sFire, sHit, sBlast, sDebris, sIon, sTorpedo, sMissile;

	// the look of it: engines, smoke, fireballs, sparks, the dust we fly through
	std::vector<spPuff_t>	puffs;
	std::map<int, int>		smokeNext, flybyAt;	// a ship's next puff of smoke; when its fly-by was last heard
	int			ownSmokeNext;
	vec3_t		dust[SP_DUST];
	qboolean	dustSet;
	vec3_t		camPos, camAxis[3];		// the last view's, for the sounds
	int			viewTime, viewAt;		// the last view's time, and when (for fireballs' animations)
	qhandle_t	hExplosion[3], hSmoke, hEngine, hFire, hSpark, hShield;

	// ships' looks, by item: asked of C1B3R once a version, one at a time
	std::map<int, spLook_t>	looks;
	std::vector<int>		lookWanted;
	int			lookAsking;				// the item asked about now, 0 none
	qhandle_t	hPaint;					// rpmod/paint: the model again, multiplied by a colour
	qboolean	standInSaid;			// a ship drawn as a stand-in: said once

	// the galaxy
	int			jumpAt;					// the jump's cinematic began and C1B3R's SECTOR isn't in yet (no poses meanwhile)
	int			hyperStart, hyperEnd;	// hyperspace's streaks and tunnel: from, to
	int			lastJump;				// the number of the last SECTOR news taken
	int			safeUntil;				// out of hyperspace or just undocked: no fire till then
	qboolean	safeUndocked;			// that's from undocking, not hyperspace
	qboolean	docked;
	qboolean	mapOpen;
	int			course;					// the autopilot's heading: 2 the station, 3 coursePos, 4 our wing slot, 0 off
	int			lightsAdded;			// the objects' pass's dynamic lights, this frame
	float		followSpeed;			// following: the leader's speed
	vec3_t		coursePos;
	qhandle_t	hHyper, hTunnel;
	sfxHandle_t	sHyperEnd, sBeep, sMove;

	// maneuvers (every pilot has them all, as C1B3R says at the launch)
	unsigned	moves;					// those the pilot may fly: a bit each (SMV_*)
	int			move;					// the one being flown, -1 none
	qboolean	moveRight;
	int			moveStart;
	smvPose_t	moveDone;				// as much of it as is flown
	vec3_t		moveSide;				// its right, as it was when it began
	int			moveReady[SMV_COUNT];	// when each may be flown again

	// a jump from the galaxy map, as C1B3R says: being calculated (1) or counted down (2)
	int			hyperState, hyperLeft, hyperHeard;	// ms left when heard, and when
	int			hyperTotal;				// the calculation's whole length, for its bar
	std::string	hyperDest;
	int			lastBeep;				// the countdown's last second beeped
	qboolean	cineEndHeard;			// the drop out of hyperspace's sound played

	// the character left on the ground
	int			groundHealth;
	vec3_t		groundOrigin;

	char		message[160];
	int			messageTime;

	// the ship map we're on
	char		mapName[MAX_QPATH];
	spShip_t	*mapShip;				// &mapShipData while this map is a ship's inside (in space, or a ship of ours parked)
	spShip_t	mapShipData;			// its type, with its helm and turret spots (C1B3R's, from the ship item)
	qboolean	mapInSpace;				// its ship is in space (else parked: its helm takes it up)
	int			mapItem;				// the ship item it is
	int			nextPoll;
	int			pollAt, boardedAt;		// when the last look was asked for, and when we came aboard
	qboolean	atHelm, chase;			// flying the map's ship; the view from outside
	int			pendingRole;			// what the request on its way makes us: 1 crew, 2 the pilot
	qboolean	useHeld;
	qboolean	skyShown;
	int			nextContent;
} sp;

static void SP_RegisterLook( spLook_t &look );
static void SP_LookFrame( void );
static void SP_HyperAsk( const char *sector );

static httpRequest_t spContentHttp, spMapHttp, spLandHttp, spLookHttp, spSectorHttp;

static qboolean SP_Piloting( void ) {
	return (qboolean)( sp.mode == SP_FLYING || ( sp.mode == SP_ABOARD && sp.atHelm ) );
}

// the view all ours: a free flight, or the helm's view from outside
// B held while flying: the ship seen from outside, from behind (or the way back, from behind already)
static qboolean SP_Act( int action );

static qboolean SP_LookBack( void ) {
	return (qboolean)( ( sp.mode == SP_FLYING || ( sp.mode == SP_ABOARD && sp.atHelm ) ) && SP_Act( SPK_LOOK_BACK ) );
}

static qboolean SP_ViewOurs( void ) {
	return (qboolean)( sp.mode == SP_FLYING || ( sp.mode == SP_ABOARD && ( ( sp.atHelm && ( sp.chase || SP_LookBack() ) ) || sp.turret ) ) );
}

static void SP_MapToShip( const vec3_t v, const vec3_t shipAxis[3], vec3_t out );
static qboolean SP_OtherAt( const struct spOther_s &o, vec3_t pos, vec3_t ang );

// a gunner's view: out over the ship, where the character looks (carried from the map to the ship's
// frame, as the shots are); qfalse when the ship isn't drawn yet
static qboolean SP_TurretView( vec3_t org, vec3_t axis[3], vec3_t aim ) {
	auto it = sp.others.find( sp.id );
	vec3_t pos, ang, shipAxis[3], look, va;
	const float r = sp.ship ? sp.ship->radius : 300.0f;

	if ( !sp.turret || !sp.mapShip || it == sp.others.end() || !SP_OtherAt( it->second, pos, ang ) )
		return qfalse;
	AnglesToAxis( ang, shipAxis );
	AngleVectors( cl.viewangles, look, NULL, NULL );
	SP_MapToShip( look, shipAxis, aim );
	// behind and a little above, so the ship's in the foreground and the crosshair is where the shots go
	VectorMA( pos, -r * 3.0f * ( sp.zoom > 0.0f ? sp.zoom : 1.0f ), aim, org );
	VectorMA( org, r * 0.7f, shipAxis[2], org );
	vectoangles( aim, va );
	AnglesToAxis( va, axis );
	return qtrue;
}

static void SP_Message( const char *text );

void CL_Space_Message( const char *text ) {
	SP_Message( text );
}

const char *CL_Space_MapName( void ) {
	return sp.mapName;
}

static void SP_Message( const char *text ) {
	Q_strncpyz( sp.message, text, sizeof( sp.message ) );
	sp.messageTime = cls.realtime;
	Com_Printf( "space: %s\n", text );
}

// a flight action's key held (cl_spacekeys.cpp's: either of its keys, however it comes)
static qboolean SP_Act( int action ) {
	int keys[2];

	SPK_Keys( action, keys );
	for ( int i = 0; i < 2; i++ ) {
		const int twin = keys[i] >= 0 ? SPK_Twin( keys[i] ) : -1;

		if ( keys[i] >= 0 && ( sp.held[keys[i]] || ( twin >= 0 && sp.held[twin] ) ) )
			return qtrue;
	}
	return qfalse;
}

/*
===============================================================================

Content: C1B3R's ships and sectors

===============================================================================
*/

// an asteroid field's rocks: C1B3R's xorshift32 and its order of numbers (spacesectors.rocks), so the rocks
// are where C1B3R has them solid
static unsigned SP_XorShift( unsigned x ) {
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return x;
}

static double SP_FieldRand( unsigned *x ) {
	*x = SP_XorShift( *x );
	return *x / 4294967296.0;
}

static float SP_CatalogSize( const std::string &path, float fallback ) {
	for ( const spCatalog_t &c : sp.catalog )
		if ( !Q_stricmp( c.path.c_str(), path.c_str() ) )
			return c.size;
	return fallback;
}

static void SP_FieldRocks( spThing_t &t ) {
	unsigned x = t.seed ? t.seed : 0x9E3779B9u;
	const double yaw = DEG2RAD( t.ang[YAW] ), cy = cos( yaw ), sy = sin( yaw );
	const double lo = Q_min( t.minScale, t.maxScale ), hi = Q_max( t.minScale, t.maxScale );
	const int models = Q_max( 1, (int)t.models.size() );

	t.rocks.clear();
	t.bound = 0.0f;
	for ( int i = 0; i < t.count; i++ ) {
		double rx = 0.0, ry = 0.0, rz = 0.0, scale;
		spRock_t r;

		if ( t.shape == "ring" ) {
			const double a = SP_FieldRand( &x ) * 2.0 * M_PI, d = t.spread * ( 0.7 + 0.3 * SP_FieldRand( &x ) );

			rx = cos( a ) * d;
			ry = sin( a ) * d;
			rz = ( SP_FieldRand( &x ) * 2.0 - 1.0 ) * t.spread * 0.06;
		} else {
			// a point in the ball: tries in its cube, at most 8
			for ( int k = 0; k < 8; k++ ) {
				rx = SP_FieldRand( &x ) * 2.0 - 1.0;
				ry = SP_FieldRand( &x ) * 2.0 - 1.0;
				rz = SP_FieldRand( &x ) * 2.0 - 1.0;
				if ( rx * rx + ry * ry + rz * rz <= 1.0 )
					break;
			}
			rx *= t.spread;
			ry *= t.spread;
			rz *= t.spread;
		}
		scale = lo + ( hi - lo ) * SP_FieldRand( &x );
		{
			const int pick = (int)( SP_FieldRand( &x ) * models );	// (not inside Q_min: a macro, it'd draw twice)

			r.model = pick < models - 1 ? pick : models - 1;
		}
		r.pos[0] = t.pos[0] + (float)( rx * cy - ry * sy );
		r.pos[1] = t.pos[1] + (float)( rx * sy + ry * cy );
		r.pos[2] = t.pos[2] + (float)rz;
		r.scale = (float)scale;
		r.radius = t.models.empty() ? 0.0f : SP_CatalogSize( t.models[r.model], 64.0f ) * r.scale * 0.8f;
		// its own slow turn (ours only: C1B3R's rocks are spheres)
		VectorSet( r.spin, (float)( ( i * 37 ) % 21 ) - 10.0f, (float)( ( i * 53 ) % 17 ) - 8.0f, (float)( ( i * 71 ) % 13 ) - 6.0f );
		t.bound = Q_max( t.bound, Distance( r.pos, t.pos ) + r.radius + 64.0f * r.scale );
		t.rocks.push_back( r );
	}
}

void SPB_RegisterThing( spThing_t &t ) {
	{
		t.hModel = t.hShader = 0;
		t.hParts.clear();
		t.hRocks.clear();
		switch ( t.kind ) {
		case SPT_ASTEROID: case SPT_DEBRIS: case SPT_STATION: {
			const spCatalog_t *c = SPB_CatalogEntry( t.asset );

			t.hModel = re->RegisterModel( t.asset.c_str() );
			if ( c ) {
				for ( const std::string &part : c->parts )
					t.hParts.push_back( re->RegisterModel( part.c_str() ) );
			}
			break;
		}
		case SPT_PLANET:
			t.look.clear();		// its maps made when it's first drawn (cl_spaceplanet.cpp)
			break;
		case SPT_FIELD:
			for ( const std::string &m : t.models )
				t.hRocks.push_back( re->RegisterModel( m.c_str() ) );
			SP_FieldRocks( t );
			break;
		default:
			break;
		}
	}
}

static void SP_RegisterSector( spSector_t &s ) {
	s.hSky = re->RegisterShader( s.sky.empty() ? "textures/skies/rpmod_stars" : s.sky.c_str() );
	for ( spThing_t &t : s.things )
		SPB_RegisterThing( t );
}

static void SP_Register( void ) {
	for ( auto &it : sp.ships ) {
		spShip_t &s = it.second;

		// a Ghoul2 model (JEDI_Vehicles'): an instance of it; 0 and none without the pack (a stand-in then)
		CL_G2_FreeLater( &s.g2 );		// drawn this frame perhaps (our own copy points at it too)
		s.hModel = 0;
		if ( s.model.empty() )
			continue;
		if ( !Q_stricmp( COM_GetExtension( s.model.c_str() ), "glm" ) ) {
			if ( FS_ReadFile( s.model.c_str(), NULL ) <= 0 || re->G2API_InitGhoul2Model( &s.g2, s.model.c_str(), 0, 0, 0, 0, 0 ) < 0 )
				s.g2 = NULL;
			else {
				char dir[MAX_QPATH];

				Q_strncpyz( dir, s.model.c_str(), sizeof( dir ) );
				*( strrchr( dir, '/' ) ? strrchr( dir, '/' ) : dir ) = '\0';
				s.hSkin = CL_Space_DefaultSkin( s.model.c_str() );
				{
					vec3_t mins, maxs;

					s.zMid = CL_GlmBounds( s.model.c_str(), mins, maxs ) ? 0.0f : ( mins[2] + maxs[2] ) * 0.5f;
				}
			}
		} else {
			s.hModel = re->RegisterModel( s.model.c_str() );
		}
	}
	sp.hPaint = re->RegisterShader( "rpmod/paint" );
	for ( auto &it : sp.looks )
		SP_RegisterLook( it.second );
	for ( auto &it : sp.sectors )
		SP_RegisterSector( it.second );
	sp.hBoltCore = re->RegisterShader( "gfx/effects/sabers/red_line" );
	sp.hBoltGlow = re->RegisterShader( "gfx/effects/sabers/red_glow" );
	sp.hFlash = re->RegisterShader( "gfx/effects/sabers/orange_glow" );
	sp.hIonCore = re->RegisterShader( "gfx/effects/sabers/blue_line" );
	sp.hIonGlow = re->RegisterShader( "gfx/effects/sabers/blue_glow" );
	sp.sFire = S_RegisterSound( "sound/weapons/blaster/fire.mp3" );
	sp.sIon = S_RegisterSound( "sound/weapons/demp2/fire.mp3" );
	sp.sTorpedo = S_RegisterSound( "sound/weapons/rocket/fire.mp3" );
	sp.sMissile = S_RegisterSound( "sound/weapons/concussion/fire.mp3" );
	sp.sHit = S_RegisterSound( "sound/weapons/blaster/hit_wall.mp3" );
	sp.sBlast = S_RegisterSound( "sound/weapons/explosions/explosion_huge1.mp3" );
	sp.hHyper = re->RegisterShader( "gfx/effects/sabers/blue_line" );
	for ( int i = 0; i < 3; i++ )
		sp.hExplosion[i] = re->RegisterShader( va( "gfx/exp/explosion%i", i + 1 ) );
	sp.hSmoke = re->RegisterShader( "gfx/misc/black_smoke" );
	sp.hEngine = re->RegisterShader( "gfx/effects/engine" );
	sp.hFire = re->RegisterShader( "gfx/effects/fire2" );
	sp.hSpark = re->RegisterShader( "gfx/misc/spark" );
	sp.hShield = re->RegisterShader( "gfx/effects/sabers/blue_glow" );
	sp.sDebris = S_RegisterSound( "sound/weapons/explosions/debris1.wav" );
	for ( auto &it : sp.ships ) {
		it.second.sEngine = S_RegisterSound( it.second.engineSound.empty() ? "sound/vehicles/shuttle/loop.wav" : it.second.engineSound.c_str() );
		it.second.sFlyby = it.second.flybySound.empty() ? 0 : S_RegisterSound( it.second.flybySound.c_str() );
		it.second.sHyper = S_RegisterSound( it.second.hyperSound.empty() ? "sound/vehicles/common/hyperstartreb.wav" : it.second.hyperSound.c_str() );
	}
	// our own copy of the ship we fly: its models and sounds anew too
	if ( sp.ship == &sp.own ) {
		auto it = sp.ships.find( sp.own.id );

		if ( it != sp.ships.end() ) {
			sp.own.hModel = it->second.hModel;
			sp.own.g2 = it->second.g2;
			sp.own.hSkin = it->second.hSkin;
			sp.own.zMid = it->second.zMid;
			sp.own.sEngine = it->second.sEngine;
			sp.own.sFlyby = it->second.sFlyby;
			sp.own.sHyper = it->second.sHyper;
		}
	}
	// w_ship's hyperspace, shipped in openjk-rpmod.pk3 (else w_ship.pk3's own; neither: glowing strands)
	sp.hTunnel = re->RegisterShader( "rpmod/hyperspace" );
	if ( !sp.hTunnel )
		sp.hTunnel = re->RegisterShader( "textures/mantell/hyper01" );
	sp.sHyperEnd = S_RegisterSound( "sound/vehicles/common/hyperend.mp3" );
	sp.sBeep = S_RegisterSound( "sound/vehicles/common/lockalarm1.mp3" );
	sp.sMove = S_RegisterSound( "sound/vehicles/shuttle/flyby.mp3" );
}

static void SP_SectorDefaults( spSector_t &s, const std::string &id ) {
	s.id = id;
	s.name = id;
	s.sky.clear();
	s.faction.clear();
	s.radius = 40000.0f;
	s.galaxyX = s.galaxyY = 5.0f;
	s.version = 0;
	VectorSet4( s.spawn, 0.0f, 0.0f, 0.0f, 0.0f );
	s.things.clear();
	s.hSky = 0;
	s.traffic = 0;
	// its look, until C1B3R says (an older one says nothing: no nebula, the usual light)
	s.nebula = 0.0f;
	s.ambient = 0.12f;
	s.sun = 1.0f;
	VectorSet( s.nebulaColor, 0.23f, 0.36f, 1.0f );
	VectorSet( s.nebulaAccent, 0.75f, 0.25f, 1.0f );
	s.nebulaSeed = 7;
}

// a thing's setting, key=value (its line's, or the catalog's for a planet type)
void SPB_ReadExtra( spThing_t &t, const std::string &k, const std::string &v ) {
	if ( k == "dock" ) t.dock = (float)atof( v.c_str() );
	else if ( k == "size" ) t.size = (float)atof( v.c_str() );
	else if ( k == "shape" ) t.shape = v;
	else if ( k == "count" ) t.count = Com_Clampi( 0, 1000, atoi( v.c_str() ) );
	else if ( k == "seed" ) t.seed = (unsigned)strtoul( v.c_str(), NULL, 10 );
	else if ( k == "spread" ) t.spread = (float)atof( v.c_str() );
	else if ( k == "min" ) t.minScale = (float)atof( v.c_str() );
	else if ( k == "max" ) t.maxScale = (float)atof( v.c_str() );
	else if ( k == "name" ) t.name = v;
	else if ( k == "type" ) t.type = v;
	else if ( k == "colors" ) {
		size_t at = 0;

		t.numColors = 0;
		while ( at < v.size() && t.numColors < 3 ) {
			size_t comma = v.find( ',', at );

			if ( comma == std::string::npos )
				comma = v.size();
			SPP_ReadColor( v.substr( at, comma - at ), t.colors[t.numColors++] );
			at = comma + 1;
		}
	}
	else if ( k == "clouds" ) t.clouds = (float)atof( v.c_str() );
	else if ( k == "cloudColor" ) SPP_ReadColor( v, t.cloudColor );
	else if ( k == "atmosphere" ) SPP_ReadColor( v, t.atmoColor );
	else if ( k == "atmoStrength" ) t.atmoStrength = (float)atof( v.c_str() );
	else if ( k == "atmoSize" ) t.atmoSize = (float)atof( v.c_str() );
	else if ( k == "lights" ) t.lights = (float)atof( v.c_str() );
	else if ( k == "rings" ) t.rings = (qboolean)( v == "on" );
	else if ( k == "ringInner" ) t.ringInner = (float)atof( v.c_str() );
	else if ( k == "ringOuter" ) t.ringOuter = (float)atof( v.c_str() );
	else if ( k == "ringColor" ) SPP_ReadColor( v, t.ringColor );
	else if ( k == "ringTilt" ) t.ringTilt = (float)atof( v.c_str() );
	else if ( k == "ringSeed" ) t.ringSeed = (unsigned)strtoul( v.c_str(), NULL, 10 );
	else if ( k == "tilt" ) t.tilt = (float)atof( v.c_str() );
	else if ( k == "spin" ) t.spin = (float)atof( v.c_str() );
	else if ( k == "color" ) SPP_ReadColor( v, t.color );
	else if ( k == "corona" ) t.corona = (float)atof( v.c_str() );
	else if ( k == "rays" ) t.rays = (float)atof( v.c_str() );
	else if ( k == "mode" ) t.npcMode = v;
	else if ( k == "server" ) t.server = v;
	else if ( k == "place" ) t.place = v;
	else if ( k == "respawn" ) t.respawn = (float)atof( v.c_str() );
	else if ( k == "models" ) {
		size_t at = 0;

		while ( at <= v.size() ) {
			size_t comma = v.find( ',', at );

			if ( comma == std::string::npos )
				comma = v.size();
			if ( comma > at )
				t.models.push_back( v.substr( at, comma - at ) );
			at = comma + 1;
		}
	}
}

// a thing's line: thing <num> <kind> <asset> x y z pitch yaw roll scale solid <key=value>... (f[3] on)
static void SP_ReadThing( spSector_t &s, const std::vector<std::string> &f ) {
	spThing_t t;
	int kind;

	// sector <id> thing <num> <kind> <asset> x y z pitch yaw roll scale solid <key=value>...
	if ( f.size() < 14 )
		return;
	for ( kind = 0; kind < SPT_KINDS && f[4] != spKindNames[kind]; kind++ )
		;
	if ( kind == SPT_KINDS )
		return;
	t.num = atoi( f[3].c_str() );
	t.kind = (spKind_t)kind;
	t.asset = f[5] == "-" ? "" : f[5];
	for ( int k = 0; k < 3; k++ ) {
		t.pos[k] = (float)atof( f[6 + k].c_str() );
		t.ang[k] = (float)atof( f[9 + k].c_str() );
	}
	t.scale = (float)atof( f[12].c_str() );
	t.solid = (float)atof( f[13].c_str() );
	SPB_ThingDefaults( t );
	for ( size_t i = 14; i < f.size(); i++ ) {
		const size_t eq = f[i].find( '=' );

		if ( eq != std::string::npos )
			SPB_ReadExtra( t, f[i].substr( 0, eq ), f[i].substr( eq + 1 ) );
	}
	s.things.push_back( t );
}

// a thing's settings as they are till its line says otherwise
void SPB_ThingDefaults( spThing_t &t ) {
	t.dock = t.size = 0.0f;
	t.shape = "sphere";
	t.count = 1;
	t.seed = 1;
	t.spread = 1000.0f;
	t.minScale = t.maxScale = 1.0f;
	t.respawn = 0.0f;
	t.hModel = t.hShader = 0;
	t.bound = 0.0f;
	t.type = "terran";
	t.numColors = 0;
	t.clouds = t.lights = t.atmoStrength = 0.0f;
	t.atmoSize = 0.08f;
	VectorSet( t.cloudColor, 1, 1, 1 );
	VectorSet( t.atmoColor, 0.45f, 0.7f, 1.0f );
	t.rings = qfalse;
	t.ringInner = 1.4f;
	t.ringOuter = 2.3f;
	t.ringTilt = t.tilt = 0.0f;
	t.spin = 1.0f;
	t.ringSeed = 1;
	VectorSet( t.ringColor, 0.78f, 0.72f, 0.6f );
	VectorSet( t.color, 1.0f, 0.92f, 0.66f );
	t.corona = 4.0f;
	t.rays = 0.5f;
	t.hSurface = t.hClouds = t.hLights = t.hRing = t.hAtmo = 0;
	t.small = qfalse;
	t.look.clear();
}

// the content's lines: <ship|sector|component> <id> <key> <values...>, a sector's things, the catalog;
// tab-separated. what: 0 all of it (not while flying: the ships are made anew), 1 the sectors and the
// catalog (sectors made or removed since), 2 one sector's (/v2/space/sector: it changed)
static void SP_ReadContent( const char *answer, int what ) {
	const char *p = strchr( answer, '\n' );
	std::map<std::string, qboolean> seen;

	if ( what == 0 )
		sp.ships.clear();
	if ( what != 2 ) {
		sp.catalog.clear();
		sp.factions.clear();
	}
	while ( p && *p ) {
		const char *end = strchr( ++p, '\n' );
		std::string line( p, end ? end - p : strlen( p ) );
		std::vector<std::string> f;
		size_t at = 0;

		p = end;
		while ( at <= line.size() ) {
			size_t tab = line.find( '\t', at );

			if ( tab == std::string::npos )
				tab = line.size();
			f.push_back( line.substr( at, tab - at ) );
			at = tab + 1;
		}
		if ( f.size() < 2 )
			continue;
		if ( f[0] == "version" ) {
			sp.listVersion = atoi( f[1].c_str() );
			continue;
		}
		if ( f[0] == "faction" ) {
			if ( f.size() >= 4 ) {
				spFaction_t &fac = sp.factions[f[1]];

				fac.name = f[2];
				SPP_ReadColor( f[3], fac.color );
			}
			continue;
		}
		if ( f[0] == "catalog" ) {
			if ( f.size() >= 5 ) {
				spCatalog_t c;

				c.kind = f[1];
				c.label = f[2];
				c.path = f[3];
				c.size = (float)atof( f[4].c_str() );
				c.extra.assign( f.begin() + 5, f.end() );	// a planet type's look: key=value
				c.scale = 0.0f;
				for ( const std::string &kv : c.extra ) {
					if ( !Q_stricmpn( kv.c_str(), "scale=", 6 ) ) {
						c.scale = (float)atof( kv.c_str() + 6 );
					} else if ( !Q_stricmpn( kv.c_str(), "parts=", 6 ) ) {
						for ( size_t at = 6; at < kv.size(); ) {
							size_t comma = kv.find( ',', at );

							if ( comma == std::string::npos )
								comma = kv.size();
							if ( comma > at )
								c.parts.push_back( kv.substr( at, comma - at ) );
							at = comma + 1;
						}
					}
				}
				sp.catalog.push_back( c );
			}
			continue;
		}
		if ( f[0] == "ship" ) {
			if ( what != 0 )
				continue;
			spShip_t &s = sp.ships[f[1]];

			if ( f.size() == 2 ) {
				s.id = f[1];
				s.name = f[1];
				s.scale = 1.0f; s.radius = 128.0f; s.maxSpeed = 800.0f; s.boost = 1.5f; s.accel = 400.0f;
				s.turnRate = 60.0f; s.rollRate = 90.0f; s.hull = 1000.0f; s.shield = 0.0f; s.hModel = 0;
				s.map.clear();
				VectorClear( s.helmOrg );
				s.helmYaw = s.helmRadius = 0.0f;
				s.weaponDamage = s.weaponSpeed = s.weaponRefire = 0.0f;
				s.numWeapons = 0;
				memset( s.weapons, 0, sizeof( s.weapons ) );
				s.engineSound.clear();
				s.flybySound.clear();
				s.hyperSound.clear();
				s.sEngine = s.sFlyby = s.sHyper = 0;
				s.skins.clear();
				CL_G2_FreeLater( &s.g2 );	// read anew below (SP_Register): the old one was left behind
				s.hSkin = 0;
				s.zMid = 0.0f;
				s.heatShots = 20.0f; s.heatSeconds = 4.0f; s.heatDelay = 500.0f;
				s.boostTime = 5.0f; s.boostRecharge = 8.0f;
				s.turrets.clear();
				continue;
			}
			const std::string &k = f[2];
			const float v = f.size() > 3 ? (float)atof( f[3].c_str() ) : 0.0f;

			if ( k == "name" && f.size() > 3 ) s.name = f[3];
			else if ( k == "model" && f.size() > 3 ) s.model = f[3];
			else if ( k == "scale" ) s.scale = v;
			else if ( k == "radius" ) s.radius = v;
			else if ( k == "maxSpeed" ) s.maxSpeed = v;
			else if ( k == "boost" ) s.boost = v;
			else if ( k == "accel" ) s.accel = v;
			else if ( k == "turnRate" ) s.turnRate = v;
			else if ( k == "rollRate" ) s.rollRate = v;
			else if ( k == "hull" ) s.hull = v;
			else if ( k == "shield" ) s.shield = v;
			else if ( k == "boostTime" ) s.boostTime = v;
			else if ( k == "boostRecharge" ) s.boostRecharge = v;
			else if ( k == "map" && f.size() > 3 ) s.map = Q_strlwr( (char *)va( "%s", f[3].c_str() ) );
			else if ( k == "weapon" && f.size() > 5 ) {
				s.weaponDamage = (float)atof( f[3].c_str() );
				s.weaponSpeed = (float)atof( f[4].c_str() );
				s.weaponRefire = (float)atof( f[5].c_str() );
				// its file's guns: lasers (what others' ships and NPCs fire)
				memset( s.weapons, 0, sizeof( s.weapons ) );
				s.weapons[0].kind = SPW_LASER;
				s.weapons[0].damage = s.weaponDamage;
				s.weapons[0].speed = s.weaponSpeed;
				s.weapons[0].refire = s.weaponRefire;
				s.numWeapons = s.weaponDamage > 0.0f ? 1 : 0;
			} else if ( k == "skins" ) {
				s.skins.clear();
				for ( size_t i = 3; i < f.size(); i++ )
					if ( !f[i].empty() )
						s.skins.push_back( f[i] );
			} else if ( k == "hyperSound" && f.size() > 3 ) {
				s.hyperSound = f[3];
			} else if ( k == "engineSound" && f.size() > 3 ) {
				s.engineSound = f[3];
			} else if ( k == "flybySound" && f.size() > 3 ) {
				s.flybySound = f[3];
			} else if ( k == "heat" && f.size() > 5 && atof( f[3].c_str() ) >= 1.0 && atof( f[4].c_str() ) > 0.0 ) {
				s.heatShots = (float)atof( f[3].c_str() );
				s.heatSeconds = (float)atof( f[4].c_str() );
				s.heatDelay = (float)atof( f[5].c_str() );
			} else if ( k == "turret" && f.size() > 6 ) {
				spTurret_t t = { { (float)atof( f[3].c_str() ), (float)atof( f[4].c_str() ), (float)atof( f[5].c_str() ), (float)atof( f[6].c_str() ) },
					f.size() > 7 ? (float)atof( f[7].c_str() ) : 0.0f, f.size() > 8 ? (float)atof( f[8].c_str() ) : 360.0f };

				s.turrets.push_back( t );
			}
			else if ( k == "helm" && f.size() > 7 ) {
				VectorSet( s.helmOrg, (float)atof( f[3].c_str() ), (float)atof( f[4].c_str() ), (float)atof( f[5].c_str() ) );
				s.helmYaw = (float)atof( f[6].c_str() );
				s.helmRadius = (float)atof( f[7].c_str() );
			}
		} else if ( f[0] == "sector" ) {
			// the map's entries stay where they are (sp.sector points at one): changed in place
			spSector_t &s = sp.sectors[f[1]];

			if ( f.size() == 2 ) {
				SP_SectorDefaults( s, f[1] );
				seen[f[1]] = qtrue;
				continue;
			}
			const std::string &k = f[2];

			if ( k == "name" && f.size() > 3 ) s.name = f[3];
			else if ( k == "sky" && f.size() > 3 ) s.sky = f[3];
			else if ( k == "radius" && f.size() > 3 ) s.radius = (float)atof( f[3].c_str() );
			else if ( k == "faction" && f.size() > 3 ) s.faction = f[3];
			else if ( k == "traffic" && f.size() > 3 ) s.traffic = atoi( f[3].c_str() );
			else if ( k == "look" ) {
				for ( size_t i = 3; i < f.size(); i++ ) {
					const size_t eq = f[i].find( '=' );
					const std::string key = f[i].substr( 0, eq ), v = eq == std::string::npos ? "" : f[i].substr( eq + 1 );

					if ( key == "nebula" ) s.nebula = (float)atof( v.c_str() );
					else if ( key == "ambient" ) s.ambient = (float)atof( v.c_str() );
					else if ( key == "sun" ) s.sun = (float)atof( v.c_str() );
					else if ( key == "nebulaSeed" ) s.nebulaSeed = (unsigned)strtoul( v.c_str(), NULL, 10 );
					else if ( key == "nebulaColor" ) SPP_ReadColor( v, s.nebulaColor );
					else if ( key == "nebulaAccent" ) SPP_ReadColor( v, s.nebulaAccent );
				}
			}
			else if ( k == "version" && f.size() > 3 ) s.version = atoi( f[3].c_str() );
			else if ( k == "galaxy" && f.size() > 4 ) {
				s.galaxyX = (float)atof( f[3].c_str() );
				s.galaxyY = (float)atof( f[4].c_str() );
			} else if ( k == "spawn" && f.size() > 6 ) {
				VectorSet4( s.spawn, (float)atof( f[3].c_str() ), (float)atof( f[4].c_str() ), (float)atof( f[5].c_str() ), (float)atof( f[6].c_str() ) );
			} else if ( k == "thing" ) {
				SP_ReadThing( s, f );
			}
		}
	}
	// sectors C1B3R no longer has: gone (not the one we're in: C1B3R moves us out of it)
	if ( what != 2 ) {
		for ( auto it = sp.sectors.begin(); it != sp.sectors.end(); ) {
			if ( !seen.count( it->first ) && &it->second != sp.sector )
				it = sp.sectors.erase( it );
			else
				++it;
		}
	}
	if ( what == 0 ) {
		sp.contentKnown = qtrue;
		sp.mapShip = NULL;
		sp.mapName[0] = '\0';		// looked for again
		SP_Register();
	} else {
		for ( auto &it : sp.sectors )
			if ( what == 1 || seen.count( it.first ) )
				SP_RegisterSector( it.second );
	}
}

// a sector's lines asked for: it changed (the ROSTER's version), or we're in one we don't know yet
static void SP_AskSector( const std::string &id, int version ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session || spSectorHttp.state == HTTP_BUSY
		|| ( id == sp.sectorAsked && version == sp.sectorAskedVersion && cls.realtime - sp.sectorAskedAt < 10000 ) )
		return;
	CL_Presence_Json( body, session );
	body += ",\"id\":";
	CL_Presence_Json( body, id.c_str() );
	body += "}";
	if ( CL_Presence_Post( &spSectorHttp, "/v2/space/sector", body ) ) {
		sp.sectorAsked = id;
		sp.sectorAskedVersion = version;
		sp.sectorAskedAt = cls.realtime;
	}
}

static void SP_AskContent( void );

// the ROSTER's versions: the sector list's and the one we're in; older copies here are fetched again
void CL_Space_Versions( int listVersion, int sectorVersion ) {
	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	if ( sp.contentKnown && listVersion != sp.listVersion && spContentHttp.state != HTTP_BUSY ) {
		sp.refreshing = qtrue;
		sp.listVersion = listVersion;		// asked once; the answer says again
		SP_AskContent();
	}
	if ( sp.sector && sectorVersion && sectorVersion != sp.sector->version )
		SP_AskSector( sp.sector->id, sectorVersion );
}

/*
===============================================================================

Launching and leaving

===============================================================================
*/

static void SP_AskContent( void ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session || spContentHttp.state == HTTP_BUSY )
		return;
	CL_Presence_Json( body, session );
	body += "}";
	CL_Presence_Post( &spContentHttp, "/v2/space/content", body );
}

static void SP_Launch( const char *ship, const char *sector ) {
	if ( sp.mode != SP_OFF ) {
		SP_Message( "already flying (/space leave first)" );
		return;
	}
	if ( cls.state != CA_ACTIVE || !CL_Presence_Session() ) {
		SP_Message( "join a server first: space is reached through C1B3R" );
		return;
	}
	// only a ship of your own (or one you crew), picked in the Inventory: no public shuttle
	if ( !ship || !ship[0] ) {
		SP_Message( "pick a ship in your Inventory and Launch it (or take a ship map's helm)" );
		Cbuf_AddText( "inventory ships\n" );
		return;
	}
	sp.wantShip = ship;
	sp.wantSector = sector ? sector : "";
	if ( !sp.contentKnown ) {
		sp.mode = SP_CONTENT;
		SP_AskContent();
		return;
	}
	sp.mode = SP_LAUNCHING;
	CL_SpaceNet_Launch( sp.wantShip.c_str(), sp.wantSector.c_str() );
}

static void SP_Stop( void ) {
	SB_Close();
	Key_SetCatcher( Key_GetCatcher() & ~KEYCATCH_SPACE );
	sp.mode = SP_OFF;
	sp.atHelm = sp.chase = qfalse;
	sp.pendingRole = 0;
	sp.move = -1;
	sp.turret = 0;
	sp.target = -1;
	sp.jumpAt = 0;
	sp.docked = qfalse;
	sp.mapOpen = qfalse;
	sp.course = 0;
	sp.hyperEnd = 0;
	sp.hyperStart = 0;
	sp.hyperState = 0;
	SG_Open( qfalse );
	sp.others.clear();
	sp.bolts.clear();
	sp.flashes.clear();
	sp.marks.clear();
	sp.hurts.clear();
	sp.hitBy.clear();
	sp.pain = 0.0f;
	sp.targetFlashAt = sp.pipAt = 0;
	sp.puffs.clear();
	sp.smokeNext.clear();
	sp.flybyAt.clear();
	memset( sp.held, 0, sizeof( sp.held ) );
}

static void SP_Leave( void ) {
	if ( sp.mode == SP_OFF )
		return;
	CL_SpaceNet_Leave( qtrue );
	if ( sp.mode == SP_ABOARD && sp.atHelm ) {
		// off the helm: the ship stays in space, and we're crew again at the next look
		SP_Stop();
		sp.nextPoll = 0;
		SP_Message( "you left the helm" );
		return;
	}
	SP_Stop();
	SP_Message( "back on the ground" );
}

// a weapon C1B3R says is fitted: kind/damage/speed/refire/ammo/homing/blast/life
static void SP_ReadWeapon( spWeapon_t *w, const char *text ) {
	char kind[16];
	const char *slash = strchr( text, '/' );
	float damage = 0.0f, speed = 0.0f, refire = 0.0f, homing = 0.0f;
	int ammo = 0;

	memset( w, 0, sizeof( *w ) );
	Q_strncpyz( kind, text, Q_min( (int)sizeof( kind ), slash ? (int)( slash - text ) + 1 : (int)sizeof( kind ) ) );
	for ( int k = 0; k < SPW_KINDS; k++ )
		if ( !Q_stricmp( kind, spWeaponNames[k] ) )
			w->kind = k;
	if ( slash )
		sscanf( slash + 1, "%f/%f/%f/%d/%f", &damage, &speed, &refire, &ammo, &homing );
	w->damage = damage;
	w->speed = speed;
	w->refire = refire;
	w->ammo = ammo;
	w->homing = homing;
}

// fires anything off the heat bar (lasers, ions)
static qboolean SP_HeatWeapon( const spShip_t *s ) {
	for ( int i = 0; s && i < s->numWeapons; i++ )
		if ( s->weapons[i].ammo <= 0 )
			return qtrue;
	return qfalse;
}

// the numbers C1B3R says the ship flies by, its components fitted: key=value, comma-separated. Its weapons
// are only those it says (w1=, w2=): none, it fires nothing
static void SP_ApplyStats( spShip_t *s, const char *stats ) {
	char buf[1024], *p, *next;

	if ( !stats || !*stats )
		return;
	s->numWeapons = 0;
	memset( s->weapons, 0, sizeof( s->weapons ) );
	Q_strncpyz( buf, stats, sizeof( buf ) );
	for ( p = buf; p && *p; p = next ) {
		char *eq;
		float a = 0.0f, b = 0.0f, c = 0.0f;

		next = strchr( p, ',' );
		if ( next )
			*next++ = '\0';
		if ( !( eq = strchr( p, '=' ) ) )
			continue;
		*eq++ = '\0';
		if ( ( !Q_stricmp( p, "w1" ) || !Q_stricmp( p, "w2" ) ) ) {
			const int i = p[1] - '1';

			SP_ReadWeapon( &s->weapons[i], eq );
			s->numWeapons = Q_max( s->numWeapons, i + 1 );
		} else if ( !Q_stricmp( p, "weapon" ) && sscanf( eq, "%f/%f/%f", &a, &b, &c ) == 3 ) {
			// an older C1B3R's: its one gun, a laser
			s->weapons[0].kind = SPW_LASER;
			s->weapons[0].damage = a; s->weapons[0].speed = b; s->weapons[0].refire = c;
			s->numWeapons = Q_max( s->numWeapons, 1 );
		} else if ( !Q_stricmp( p, "heat" ) && sscanf( eq, "%f/%f/%f", &a, &b, &c ) == 3 ) {
			s->heatShots = a; s->heatSeconds = b; s->heatDelay = c;
		} else {
			const float v = (float)atof( eq );

			if ( !Q_stricmp( p, "maxSpeed" ) ) s->maxSpeed = v;
			else if ( !Q_stricmp( p, "boost" ) ) s->boost = v;
			else if ( !Q_stricmp( p, "accel" ) ) s->accel = v;
			else if ( !Q_stricmp( p, "turnRate" ) ) s->turnRate = v;
			else if ( !Q_stricmp( p, "rollRate" ) ) s->rollRate = v;
			else if ( !Q_stricmp( p, "hull" ) ) s->hull = v;
			else if ( !Q_stricmp( p, "shield" ) ) s->shield = v;
			else if ( !Q_stricmp( p, "boostTime" ) ) s->boostTime = v;
			else if ( !Q_stricmp( p, "boostRecharge" ) ) s->boostRecharge = v;
		}
	}
}

// fitted anew while docked: the ship we fly takes the new numbers
void CL_Space_Refit( const char *stats ) {
	if ( ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) && sp.ship == &sp.own ) {
		SP_ApplyStats( &sp.own, stats );
		if ( sp.heat < 0.0f && SP_HeatWeapon( &sp.own ) )
			sp.heat = 1.0f;
		else if ( !SP_HeatWeapon( &sp.own ) )
			sp.heat = -1.0f;
		for ( int i = 0; i < 2; i++ )
			sp.ammo[i] = i < sp.own.numWeapons && sp.own.weapons[i].ammo > 0 ? sp.own.weapons[i].ammo : -1;
	}
}

void CL_Space_Launched( const char *sector, const char *ship, int id, const vec3_t pos, float yaw, qboolean docked, const char *name, const char *stats, int item, int look,
		const char *role, const char *moves ) {
	auto sh = sp.ships.find( ship );
	auto se = sp.sectors.find( sector );

	if ( sh == sp.ships.end() || se == sp.sectors.end() ) {
		CL_SpaceNet_Leave( qtrue );
		SP_Stop();
		SP_Message( "C1B3R's ship or sector isn't one this game knows" );
		return;
	}
	// our own copy, by C1B3R's numbers (its fitted components); the file's when it sends none
	sp.own = sh->second;
	SP_ApplyStats( &sp.own, stats );
	sp.ship = &sp.own;
	sp.ownItem = item;
	sp.ownLook = look;
	sp.boostLeft = 1.0f;
	sp.boostSpent = qfalse;
	sp.sector = &se->second;
	sp.id = id;
	VectorCopy( pos, sp.pos );
	VectorSet( sp.ang, 0.0f, yaw, 0.0f );
	AnglesToAxis( sp.ang, sp.axis );
	VectorClear( sp.vel );
	sp.speed = 0.0f;
	sp.throttle = 0.0f;
	sp.pendingYaw = sp.pendingPitch = 0.0f;
	sp.others.clear();
	sp.bolts.clear();
	sp.flashes.clear();
	sp.marks.clear();
	sp.hurts.clear();
	sp.hitBy.clear();
	sp.pain = 0.0f;
	sp.targetFlashAt = sp.pipAt = 0;
	sp.puffs.clear();
	sp.smokeNext.clear();
	sp.flybyAt.clear();
	sp.hull = sp.shield = 1.0f;
	sp.heat = SP_HeatWeapon( sp.ship ) ? 1.0f : -1.0f;
	for ( int i = 0; i < 2; i++ ) {
		sp.ammo[i] = i < sp.ship->numWeapons && sp.ship->weapons[i].ammo > 0 ? sp.ship->weapons[i].ammo : -1;
		sp.lastShots[i] = 0;
	}
	sp.ionizedUntil = sp.shakeUntil = 0;
	sp.overheated = qfalse;
	sp.turret = 0;
	sp.target = -1;
	sp.jumpAt = 0;
	sp.hyperState = 0;
	SG_Open( qfalse );
	sp.hyperStart = 0;
	sp.lastJump = -1;
	sp.safeUntil = 0;
	sp.hyperEnd = 0;
	sp.docked = docked;
	sp.lastFrame = cls.realtime;
	sp.groundHealth = cl.snap.ps.stats[STAT_HEALTH];
	VectorCopy( cl.snap.ps.origin, sp.groundOrigin );
	memset( sp.held, 0, sizeof( sp.held ) );
	// the maneuvers our pilot may fly (C1B3R's launch answer: all of them)
	sp.moves = 0;
	sp.move = -1;
	memset( sp.moveReady, 0, sizeof( sp.moveReady ) );
	if ( moves && moves[0] && strcmp( moves, "-" ) ) {
		char list[256];

		Q_strncpyz( list, moves, sizeof( list ) );
		for ( char *tok = strtok( list, "," ); tok; tok = strtok( NULL, "," ) ) {
			const int m = SMV_Find( tok );

			if ( m >= 0 )
				sp.moves |= 1u << m;
		}
	}
	// launched from the map that's its inside: at its helm, the map aboard
	if ( !sp.pendingRole && role && !Q_stricmp( role, "pilot" ) ) {
		sp.pendingRole = 2;
		sp.nextPoll = 0;
	}
	if ( sp.pendingRole ) {
		// a map's ship: crew listen; the pilot flies it
		sp.mode = SP_ABOARD;
		sp.boardedAt = cls.realtime;
		sp.atHelm = (qboolean)( sp.pendingRole == 2 );
		sp.chase = qfalse;
		sp.pendingRole = 0;
		if ( sp.atHelm ) {
			Key_SetCatcher( Key_GetCatcher() | KEYCATCH_SPACE );
			SP_Message( va( "at the helm of the %s, %s%s", name && name[0] ? name : sp.ship->name.c_str(), sp.sector->name.c_str(),
				docked ? va( ": docked (%s to undock)", SPK_Name( SPK_DOCK ) ) : "" ) );
		}
		return;
	}
	sp.mode = SP_FLYING;
	Key_SetCatcher( Key_GetCatcher() | KEYCATCH_SPACE );
	if ( name && name[0] )
		SP_Message( va( "%s^7 (%s), %s%s", name, sp.ship->name.c_str(), sp.sector->name.c_str(), docked ? va( ": docked (%s to undock)", SPK_Name( SPK_DOCK ) ) : "" ) );
	else
		SP_Message( va( "%s, %s%s", sp.ship->name.c_str(), sp.sector->name.c_str(), docked ? va( ": docked (%s to undock)", SPK_Name( SPK_DOCK ) ) : "" ) );
}

void CL_Space_LaunchFailed( const char *why ) {
	const qboolean quiet = (qboolean)( sp.pendingRole == 1 );		// boarding by itself: no need to say

	if ( sp.mode == SP_LAUNCHING )
		sp.mode = SP_OFF;
	sp.pendingRole = 0;
	if ( !quiet )
		SP_Message( va( "not done: %s", why ) );
	// asked to pick which ship of yours: the Inventory, to pick it
	// or told it lacks the gear to fly: there too, to put it in
	if ( ( !Q_stricmpn( why, "Pick", 4 ) || !Q_stricmpn( why, "It has no", 9 ) ) && !( Key_GetCatcher() & KEYCATCH_INVENTORY ) )
		Cbuf_AddText( "inventory ships\n" );
}

// a disconnect: the flight's gone with the session
void CL_Space_Ended( void ) {
	CL_SpaceLife_Ended();
	SP_Stop();
}

// this map's ship is in space: its helm is taken, not a ship launched
qboolean CL_Space_OnShipMap( void ) {
	return (qboolean)( sp.mapShip != NULL && sp.mapInSpace );
}

// item: the ship of yours this map is the inside of (0: the one in space already, or ours parked here)
static void SP_TakeHelm( int item ) {
	if ( !sp.mapShip ) {
		SP_Message( "this map isn't the inside of a ship of yours" );
		return;
	}
	if ( SP_Piloting() || CL_SpaceNet_Busy() || !CL_Presence_Session() )
		return;
	if ( !item && !sp.mapInSpace )
		item = sp.mapItem;		// parked: ours, up from here
	sp.pendingRole = 2;
	CL_SpaceNet_Aboard( "/v2/space/helm", sp.mapName, item );
}

static void SP_Land( void ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( sp.mode != SP_ABOARD || !session || spLandHttp.state == HTTP_BUSY ) {
		SP_Message( "only aboard a ship in space" );
		return;
	}
	CL_Presence_Json( body, session );
	body += ",\"map\":";
	CL_Presence_Json( body, sp.mapName );
	body += "}";
	CL_Presence_Post( &spLandHttp, "/v2/space/land", body );
}

static void SP_Dock( void );

// the weapons' bar: whether the guns may fire; a shot taken off it (run on here, C1B3R's word as it comes)
static qboolean SP_CanFire( void ) {
	return (qboolean)( !sp.overheated && sp.heat != 0.0f );
}

static void SP_Shot( const spShip_t *ship ) {
	sp.lastShot = cls.realtime;
	if ( sp.heat < 0.0f || !ship )
		return;
	sp.heat -= 1.0f / Q_max( 1.0f, ship->heatShots );
	if ( sp.heat < 1e-4f ) {
		sp.heat = 0.0f;
		sp.overheated = qtrue;
		SP_Message( "weapons overheated" );
	}
}

static void SP_Cool( int ms ) {
	const spShip_t *ship = sp.mode == SP_ABOARD ? sp.mapShip : sp.ship;

	if ( !ship || sp.heat < 0.0f || sp.heat >= 1.0f || cls.realtime - sp.lastShot < (int)ship->heatDelay )
		return;
	sp.heat = Q_min( 1.0f, sp.heat + ms / ( 1000.0f * Q_max( 0.1f, ship->heatSeconds ) ) );
	if ( sp.overheated && sp.heat >= SP_HEAT_COOLED )
		sp.overheated = qfalse;
}

static sfxHandle_t SP_FireSound( int kind ) {
	return kind == SPW_ION ? sp.sIon : kind == SPW_TORPEDO ? sp.sTorpedo : kind == SPW_MISSILE ? sp.sMissile : sp.sFire;
}

// a shot of ship's weapon i along dir, if it's ready: off the heat bar, or one of its shots; a torpedo or
// missile homes in on our target
static qboolean SP_TryFire( const spShip_t *ship, int i, const vec3_t dir ) {
	if ( !ship || i < 0 || i >= ship->numWeapons || ship->weapons[i].damage <= 0.0f )
		return qfalse;
	const spWeapon_t &w = ship->weapons[i];

	if ( cls.realtime - sp.lastShots[i] < (int)w.refire )
		return qfalse;
	if ( w.ammo > 0 ) {
		if ( sp.ammo[i] == 0 )
			return qfalse;
		if ( sp.ammo[i] > 0 )
			sp.ammo[i]--;
	} else {
		if ( !SP_CanFire() )
			return qfalse;
		SP_Shot( ship );
	}
	sp.lastShots[i] = cls.realtime;
	CL_SpaceNet_Fire( dir, i, w.homing > 0.0f ? sp.target : -1 );
	S_StartLocalSound( SP_FireSound( w.kind ), CHAN_AUTO );
	return qtrue;
}

// Mouse1 or Mouse2 with nothing fitted there: said, now and then
static void SP_NoWeapon( int i ) {
	if ( cls.realtime - sp.noWeaponSaid < 3000 )
		return;
	sp.noWeaponSaid = cls.realtime;
	SP_Message( i == 0 ? "no weapon: Inventory, the ship, Gear" : sp.ship && sp.ship->numWeapons == 1
		? "nothing for the right mouse button: a second weapon slot's (Weapon 2) isn't filled, or this ship has none"
		: "no weapon: Inventory, the ship, Gear" );
}

static int SP_NearTurret( void );
static void SP_Sound( sfxHandle_t sfx, const vec3_t where, float range );

// /space move <name> [left|right]: a maneuver, if our pilot has it, it's ready and the guns have room for it
static void SP_Maneuver( const char *name, const char *side ) {
	const int m = SMV_Find( name );

	if ( !SP_Piloting() ) {
		SP_Message( "fly first: maneuvers are flown at the helm" );
		return;
	}
	if ( m < 0 ) {
		SP_Message( "maneuvers: juke, roll, break, cartwheel, koiogran, dive (left or right)" );
		return;
	}
	if ( !( sp.moves & ( 1u << m ) ) ) {
		SP_Message( va( "C1B3R doesn't let this flight fly the %s", SMV_Label( m ) ) );
		return;
	}
	if ( sp.docked || sp.jumpAt || sp.move >= 0 )
		return;
	if ( cls.realtime < sp.moveReady[m] ) {
		SP_Message( va( "%s: ready in %i s", SMV_Label( m ), ( sp.moveReady[m] - cls.realtime + 999 ) / 1000 ) );
		return;
	}
	if ( sp.heat >= 0.0f && sp.heat < SP_MOVE_HEAT ) {
		SP_Message( "too hot for that: let the guns cool" );
		return;
	}
	if ( sp.heat >= 0.0f ) {
		sp.heat -= SP_MOVE_HEAT;
		sp.lastShot = cls.realtime;
	}
	sp.move = m;
	sp.moveRight = (qboolean)Q_stricmp( side, "left" );
	sp.moveStart = cls.realtime;
	memset( &sp.moveDone, 0, sizeof( sp.moveDone ) );
	VectorScale( sp.axis[1], -1.0f, sp.moveSide );		// its right (axis 1 is its left); the pose says which way
	sp.moveReady[m] = cls.realtime + SMV_Cooldown( m );
	sp.course = 0;
	CL_SpaceNet_Move( m, sp.moveRight );
	S_StartLocalSound( sp.sMove, CHAN_AUTO );
}

// another ship flying a maneuver: its whoosh, from where it is
void CL_Space_Moved( int id, int move, qboolean right ) {
	auto it = sp.others.find( id );
	vec3_t pos, ang;

	if ( id == sp.id || it == sp.others.end() || !SP_OtherAt( it->second, pos, ang ) )
		return;
	SP_Sound( sp.sMove, pos, 5000.0f );
}

void CL_Space_Command( const char *what, const char *arg1, const char *arg2 ) {
	if ( CL_SpaceLife_Command( what ) )
		return;
	if ( !Q_stricmp( what, "launch" ) )
		SP_Launch( arg1, arg2 );
	else if ( !Q_stricmp( what, "leave" ) )
		SP_Leave();
	else if ( !Q_stricmp( what, "fire" ) && SP_Piloting() && sp.ship ) {
		// one shot along the nose of the first weapon, or the second (/space fire 2): Mouse1 and Mouse2 hold them down
		const int i = atoi( arg1 ) == 2 ? 1 : 0;

		if ( i >= sp.ship->numWeapons )
			SP_NoWeapon( i );
		else if ( !sp.docked && cls.realtime >= sp.safeUntil )
			SP_TryFire( sp.ship, i, sp.axis[0] );
	} else if ( !Q_stricmp( what, "hyper" ) && SP_Piloting() ) {
		if ( !*arg1 )
			SG_Open( (qboolean)!SG_IsOpen() );
		else if ( !Q_stricmp( arg1, "cancel" ) )
			CL_SpaceNet_Hyper( "" );
		else
			SP_HyperAsk( Q_strlwr( (char *)va( "%s", arg1 ) ) );
	} else if ( !Q_stricmp( what, "throttle" ) && SP_Piloting() )
		sp.throttle = Com_Clamp( 0.0f, 1.0f, (float)atof( arg1 ) );
	else if ( !Q_stricmp( what, "view" ) && SP_Piloting() ) {
		if ( sp.mode == SP_ABOARD )
			sp.chase = (qboolean)!sp.chase;
		else
			sp.cockpit = (qboolean)!sp.cockpit;
	} else if ( !Q_stricmp( what, "boost" ) ) {
		// /space boost on|off: boosting as Shift held does (for a bind)
		sp.boostHeld = (qboolean)( !Q_stricmp( arg1, "on" ) || !Q_stricmp( arg1, "1" ) );
	} else if ( !Q_stricmp( what, "turret" ) ) {
		// /space turret: man the turret you stand at, or let it go (Use at the spot does the same)
		const int t = SP_NearTurret();

		if ( sp.turret ) {
			sp.turret = 0;
			SP_Message( "you left the turret" );
		} else if ( !sp.mapShip ) {
			SP_Message( "this map isn't a ship" );
		} else if ( sp.mode != SP_ABOARD ) {
			SP_Message( "the ship isn't in space: someone takes the helm first" );
		} else if ( !t ) {
			SP_Message( sp.mapShip->turrets.empty() ? "this ship has no turret spots yet" : "stand at a turret spot first" );
		} else {
			sp.turret = t;
			SP_Message( "at the turret: Attack fires, Use lets go" );
		}
	} else if ( !Q_stricmp( what, "helm" ) )
		SP_TakeHelm( atoi( arg1 ) );		// /space helm [ship]: the ship of yours this map is
	else if ( !Q_stricmp( what, "dock" ) )
		SP_Dock();
	else if ( !Q_stricmp( what, "course" ) && SP_Piloting() ) {
		sp.course = !Q_stricmp( arg1, "station" ) ? 2 : 0;
		SP_Message( sp.course == 2 ? "course set: the station" : "course off (hyperspace: H, the galaxy map)" );
	}
	else if ( !Q_stricmp( what, "map" ) && ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) ) {
		// space map zoom <1 to 10>: open, zoomed in on our ship
		if ( !Q_stricmp( arg1, "zoom" ) ) {
			sp.mapOpen = qtrue;
			SM_SetZoom( (float)atof( arg2 ) );
		} else {
			sp.mapOpen = (qboolean)!sp.mapOpen;
		}
	}
	else if ( !Q_stricmp( what, "build" ) ) {
		// an admin building the sector (N)
		if ( SP_Piloting() )
			SB_Toggle();
		else
			SP_Message( "fly first: you build the sector you fly in" );
	}
	else if ( !Q_stricmp( what, "land" ) )
		SP_Land();
	else if ( !Q_stricmp( what, "move" ) )
		SP_Maneuver( arg1, arg2 );
}

/*
===============================================================================

Other ships: their states as C1B3R says them, drawn SP_INTERP_MS behind

===============================================================================
*/

void CL_Space_Other( int id, const vec3_t pos, const vec3_t ang, const vec3_t vel, float hull, float shield ) {
	spState_t *s;

	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	spOther_t &o = sp.others[id];
	o.head = ( o.head + 1 ) % SP_STATES;
	if ( o.count < SP_STATES )
		o.count++;
	s = &o.st[o.head];
	s->time = cls.realtime;
	VectorCopy( pos, s->pos );
	VectorCopy( ang, s->ang );
	VectorCopy( vel, s->vel );
	o.lastSeen = cls.realtime;
	o.hull = hull;
	o.shield = shield;
}

void CL_Space_Status( float hull, float shield, float heat, qboolean overheated, int ammo1, int ammo2 ) {
	const int ammo[2] = { ammo1, ammo2 };

	sp.hull = hull;
	sp.shield = shield;
	// shots left: C1B3R's, but ours a moment after we fired (it may not have taken the shot yet)
	for ( int i = 0; i < 2; i++ ) {
		if ( ammo[i] < 0 || sp.ammo[i] < 0 || cls.realtime - sp.lastShots[i] >= SP_HEAT_TRUST_MS )
			sp.ammo[i] = ammo[i];
		else
			sp.ammo[i] = Q_min( sp.ammo[i], ammo[i] );
	}
	if ( heat < 0.0f ) {
		sp.heat = -1.0f;
		sp.overheated = qfalse;
	} else if ( cls.realtime - sp.lastShot < SP_HEAT_TRUST_MS ) {
		// our last shots may not be in it yet: the lower of the two
		sp.heat = sp.heat < 0.0f ? heat : Q_min( sp.heat, heat );
		sp.overheated = (qboolean)( sp.overheated || overheated );
	} else {
		sp.heat = heat;
		sp.overheated = overheated;
	}
}

int CL_Space_TargetId( void ) {
	return sp.target;
}

// how loud something this far off is heard (space carries no sound: this is for the game's sake)
static void SP_Sound( sfxHandle_t sfx, const vec3_t where, float range ) {
	vec3_t me;

	if ( !sfx )
		return;
	VectorCopy( sp.pos, me );
	if ( !SP_Piloting() ) {
		auto it = sp.others.find( sp.id );

		if ( it != sp.others.end() )
			VectorCopy( it->second.st[it->second.head].pos, me );
	}
	if ( Distance( where, me ) < range )
		S_StartLocalSound( sfx, CHAN_AUTO );
}

// the view's time now (fireballs' animations run on it)
static float SP_ShaderTime( int delay ) {
	return ( sp.viewTime + ( cls.realtime - sp.viewAt ) + delay ) * 0.001f;
}

static spPuff_t *SP_Puff( const vec3_t pos, const vec3_t vel, int delay, int life, float size0, float size1, qhandle_t shader,
	byte r, byte g, byte b, byte a ) {
	spPuff_t p;

	if ( !shader || (int)sp.puffs.size() >= SP_PUFFS )
		return NULL;
	memset( &p, 0, sizeof( p ) );
	VectorCopy( pos, p.pos );
	VectorCopy( vel, p.vel );
	p.born = cls.realtime + delay;
	p.life = life;
	p.size0 = size0;
	p.size1 = size1;
	p.rotation = (float)( rand() % 360 );
	p.shaderTime = SP_ShaderTime( delay );
	p.shader = shader;
	p.rgba[0] = r; p.rgba[1] = g; p.rgba[2] = b; p.rgba[3] = a;
	sp.puffs.push_back( p );
	return &sp.puffs.back();
}

static float SP_Rand( void ) {
	return ( rand() & 0x7fff ) / 16383.5f - 1.0f;		// -1 to 1
}

static void SP_RandDir( vec3_t out ) {
	VectorSet( out, SP_Rand(), SP_Rand(), SP_Rand() );
	if ( VectorNormalize( out ) < 0.01f )
		VectorSet( out, 0.0f, 0.0f, 1.0f );
}

// sparks flying out from where
static void SP_Sparks( const vec3_t where, int count, float speed ) {
	for ( int i = 0; i < count; i++ ) {
		vec3_t dir;
		spPuff_t *p;

		SP_RandDir( dir );
		VectorScale( dir, speed * ( 0.4f + 0.6f * ( rand() & 255 ) / 255.0f ), dir );
		if ( ( p = SP_Puff( where, dir, 0, 300 + rand() % 400, 2.0f, 1.0f, sp.hSpark, 255, 200, 120, 255 ) ) != NULL )
			p->line = qtrue;
	}
}

// a hit: on a shield, its shimmer; on the hull, a small fireball and sparks
static void SP_HitLook( const vec3_t where, float radius, qboolean shield ) {
	if ( shield ) {
		SP_Puff( where, vec3_origin, 0, 250, radius * 0.5f, radius * 0.9f, sp.hShield, 120, 180, 255, 255 );
		return;
	}
	SP_Puff( where, vec3_origin, 0, 900, radius * 0.3f, radius * 0.45f, sp.hExplosion[rand() % 3], 255, 255, 255, 255 );
	SP_Sparks( where, 6, 500.0f );
}

// a ship blown up: fireballs one after another over it, sparks and debris flying, then a cloud of smoke
static void SP_Explode( const vec3_t where, const vec3_t vel, float radius ) {
	vec3_t drift;

	VectorScale( vel, 0.3f, drift );
	for ( int i = 0; i < 7; i++ ) {
		vec3_t at, dir;

		SP_RandDir( dir );
		VectorMA( where, i ? radius * 0.7f * ( rand() & 255 ) / 255.0f : 0.0f, dir, at );
		SP_Puff( at, drift, i * 90 + rand() % 60, 1000, radius * ( i ? 0.7f : 1.2f ), radius * ( i ? 1.0f : 1.6f ),
			sp.hExplosion[rand() % 3], 255, 255, 255, 255 );
	}
	SP_Sparks( where, 24, 1400.0f );
	for ( int i = 0; i < 8; i++ ) {
		vec3_t dir;

		SP_RandDir( dir );
		VectorMA( drift, 60.0f + rand() % 80, dir, dir );
		SP_Puff( where, dir, 300 + rand() % 400, 3500 + rand() % 1500, radius * 0.6f, radius * 2.2f, sp.hSmoke, 25, 25, 25, 235 );
	}
}

// a damaged ship trailing smoke (under half its hull), and burning (under a quarter)
static void SP_Smoke( int *next, const vec3_t pos, const vec3_t vel, float radius, float hull ) {
	vec3_t at, dir, drift;

	if ( hull >= 0.5f || hull <= 0.0f || cls.realtime < *next )
		return;
	*next = cls.realtime + ( hull < 0.25f ? 45 : 110 ) + rand() % 40;
	SP_RandDir( dir );
	VectorMA( pos, radius * 0.35f, dir, at );
	VectorScale( vel, 0.15f, drift );
	VectorMA( drift, 40.0f, dir, drift );
	SP_Puff( at, drift, 0, 1600 + rand() % 900, radius * 0.25f, radius * ( hull < 0.25f ? 1.1f : 0.8f ), sp.hSmoke, 30, 30, 30,
		(byte)( hull < 0.25f ? 210 : 150 ) );
	if ( hull < 0.25f && ( rand() & 1 ) )
		SP_Puff( at, drift, 0, 260 + rand() % 120, radius * 0.25f, radius * 0.1f, sp.hFire, 255, 170, 90, 255 );
}

void CL_Space_Bolt( int owner, const vec3_t pos, const vec3_t dir, float speed, int kind, int target ) {
	spBolt_t b;

	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	VectorCopy( pos, b.pos );
	VectorCopy( dir, b.dir );
	b.speed = speed;
	b.born = b.last = cls.realtime;
	b.owner = owner;
	b.kind = Com_Clampi( 0, SPW_KINDS - 1, kind );
	b.target = b.kind == SPW_TORPEDO || b.kind == SPW_MISSILE ? target : -1;
	if ( sp.bolts.size() < 256 )
		sp.bolts.push_back( b );
	if ( owner != sp.id )
		SP_Sound( SP_FireSound( b.kind ), pos, 4000.0f );
}

// how long a bolt flies, and how sharply a homing one turns (degrees a second: C1B3R's, a little sharper
// for its pilot's Gunnery; ours only shows it)
static int SP_BoltLife( int kind ) {
	return kind == SPW_TORPEDO ? 5000 : kind == SPW_MISSILE ? 4000 : SP_BOLT_LIFE;
}

static float SP_BoltHoming( int kind ) {
	return kind == SPW_TORPEDO ? 60.0f : kind == SPW_MISSILE ? 110.0f : 0.0f;
}

static void SP_OwnPos( vec3_t out );

// the bolts flown on this frame: a homing one turned toward where its target is shown
static void SP_MoveBolts( void ) {
	for ( spBolt_t &b : sp.bolts ) {
		const float dt = Com_Clamp( 0.0f, 0.2f, ( cls.realtime - b.last ) * 0.001f );
		vec3_t at, ang, to;
		qboolean seen = qfalse;

		b.last = cls.realtime;
		if ( b.target >= 0 ) {
			auto it = sp.others.find( b.target );

			if ( b.target == sp.id ) {
				SP_OwnPos( at );
				seen = qtrue;
			}
			else if ( it != sp.others.end() )
				seen = SP_OtherAt( it->second, at, ang );
		}
		if ( seen ) {
			float angle, most;

			VectorSubtract( at, b.pos, to );
			if ( VectorNormalize( to ) > 1.0f ) {
				angle = RAD2DEG( acosf( Com_Clamp( -1.0f, 1.0f, DotProduct( b.dir, to ) ) ) );
				most = SP_BoltHoming( b.kind ) * dt;
				if ( angle <= most ) {
					VectorCopy( to, b.dir );
				} else {
					for ( int k = 0; k < 3; k++ )
						b.dir[k] += ( to[k] - b.dir[k] ) * ( most / angle );
					VectorNormalize( b.dir );
				}
			}
		}
		VectorMA( b.pos, b.speed * dt, b.dir, b.pos );
	}
}

#define SP_MARKS_KEPT	8

// the red at the screen's edges now: fading over 1.2 s
static float SP_Pain( void ) {
	return sp.pain * Com_Clamp( 0.0f, 1.0f, 1.0f - ( cls.realtime - sp.painAt ) / 1200.0f );
}

// a hit, for the HUD: ours on another ship (a kill: whoever hit it last within 5 s), or another's on us
static void SP_HudHit( int target, const vec3_t pos, qboolean down, int by, const vec3_t dir ) {
	spMark_t m;

	memset( &m, 0, sizeof( m ) );
	m.at = cls.realtime;
	if ( target < 0 )
		return;
	if ( target == sp.id ) {
		if ( down || !SP_Piloting() )
			return;
		m.shield = (qboolean)( sp.shield > 0.03f );
		if ( VectorLengthSquared( dir ) > 0.01f ) {
			VectorScale( dir, -1.0f, m.pos );
		} else {
			vec3_t me;

			SP_OwnPos( me );
			VectorSubtract( pos, me, m.pos );
		}
		VectorNormalize( m.pos );
		if ( sp.hurts.size() >= SP_MARKS_KEPT )
			sp.hurts.erase( sp.hurts.begin() );
		sp.hurts.push_back( m );
		if ( !m.shield ) {
			sp.pain = Q_min( 1.0f, SP_Pain() + 0.35f );
			sp.painAt = cls.realtime;
		}
		return;
	}
	qboolean ours = (qboolean)( by >= 0 && by == sp.id );

	if ( down ) {
		auto it = sp.hitBy.find( target );

		ours = (qboolean)( it != sp.hitBy.end() && it->second.first == sp.id && cls.realtime - it->second.second < 5000 );
		sp.hitBy.erase( target );
	} else if ( by >= 0 ) {
		sp.hitBy[target] = std::make_pair( by, cls.realtime );
	}
	if ( !ours )
		return;
	auto o = sp.others.find( target );

	m.kill = down;
	m.shield = (qboolean)( !down && o != sp.others.end() && o->second.shield > 0.03f );
	VectorCopy( pos, m.pos );
	if ( sp.marks.size() >= SP_MARKS_KEPT )
		sp.marks.erase( sp.marks.begin() );
	sp.marks.push_back( m );
	if ( target == sp.target && !down ) {
		sp.targetFlashAt = cls.realtime;
		sp.targetFlashShield = m.shield;
	}
}

void CL_Space_Hit( int target, const vec3_t pos, qboolean down, int kind ) {
	spFlash_t f;

	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	VectorCopy( pos, f.pos );
	f.born = cls.realtime;
	f.blast = down;
	f.kind = Com_Clampi( 0, SPW_KINDS - 1, kind );
	// our ship hit: an ion bolt leaves it sluggish a moment; a torpedo or missile shakes it
	if ( target == sp.id && !down && SP_Piloting() ) {
		if ( f.kind == SPW_ION ) {
			if ( cls.realtime >= sp.ionizedUntil )
				SP_Message( "ionized: your ship is sluggish for a moment" );
			sp.ionizedUntil = cls.realtime + 2000;
		} else if ( f.kind == SPW_TORPEDO || f.kind == SPW_MISSILE ) {
			sp.shakeUntil = cls.realtime + ( f.kind == SPW_TORPEDO ? 700 : 450 );
		}
	}
	if ( sp.flashes.size() < 64 )
		sp.flashes.push_back( f );
	// the bolt that hit is spent: the nearest one drawn to where it hit (whose it was, and its way, for the HUD)
	int hitBy = -1;
	vec3_t hitDir = { 0.0f, 0.0f, 0.0f };

	if ( !down ) {
		int best = -1;
		float bestD = 1e9f;

		for ( size_t i = 0; i < sp.bolts.size(); i++ ) {
			const spBolt_t &b = sp.bolts[i];
			const float d = Distance( b.pos, pos );

			if ( d < bestD ) {
				bestD = d;
				best = (int)i;
			}
		}
		if ( best >= 0 && bestD < 1500.0f ) {
			hitBy = sp.bolts[best].owner;
			VectorCopy( sp.bolts[best].dir, hitDir );
			sp.bolts.erase( sp.bolts.begin() + best );
		}
	}
	SP_HudHit( target, pos, down, hitBy, hitDir );
	SP_Sound( down ? sp.sBlast : sp.sHit, pos, down ? 30000.0f : 5000.0f );
	{
		// the ship hit: how big, whether its shield took it, where it's going
		float radius = 120.0f, shield = 0.0f;
		vec3_t vel = { 0.0f, 0.0f, 0.0f };
		auto it = sp.others.find( target );

		if ( target == sp.id && SP_Piloting() && sp.ship ) {
			radius = sp.ship->radius;
			shield = sp.shield;
			VectorCopy( sp.vel, vel );
		} else if ( it != sp.others.end() ) {
			auto ship = sp.ships.find( it->second.ship.empty() ? "shuttle" : it->second.ship );

			if ( ship != sp.ships.end() )
				radius = ship->second.radius;
			shield = it->second.shield;
			VectorCopy( it->second.st[it->second.head].vel, vel );
		}
		if ( down ) {
			SP_Explode( pos, vel, radius );
			SP_Sound( sp.sDebris, pos, 8000.0f );
		} else if ( f.kind == SPW_TORPEDO || f.kind == SPW_MISSILE ) {
			// a burst: a fireball of its own, bigger for a torpedo
			SP_Explode( pos, vel, radius * ( f.kind == SPW_TORPEDO ? 0.6f : 0.35f ) );
		} else {
			SP_HitLook( pos, radius, (qboolean)( shield > 0.03f ) );
		}
	}
	if ( down ) {
		auto it = sp.others.find( target );

		// blown up and back at the spawn: not smoothed across the sector
		if ( it != sp.others.end() )
			it->second.count = 0;
		if ( target == sp.id )
			SP_Message( sp.mode == SP_ABOARD ? "the ship was blown up: back at the sector's spawn, repaired"
				: "your ship was blown up: back at the sector's spawn, repaired" );
	}
}

void CL_Space_Roster( int id, const char *ship, const char *name, int kind, int item, int look ) {
	auto it = sp.others.find( id );

	if ( it != sp.others.end() ) {
		it->second.ship = ship;
		it->second.name = name;
		it->second.kind = kind;
		it->second.item = item;
		it->second.look = look;
	}
}

static void SP_StartJump( void );

// out of hyperspace: another sector, where the ship is in it now
void CL_Space_Sector( int number, int id, const char *sector, const vec3_t pos, float yaw ) {
	auto se = sp.sectors.find( sector );

	if ( ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD ) || number == sp.lastJump || !sector[0] )
		return;
	// one made since we had the content: blank till its lines are in
	if ( se == sp.sectors.end() ) {
		SP_SectorDefaults( sp.sectors[sector], sector );
		se = sp.sectors.find( sector );
		SP_RegisterSector( se->second );
		SP_AskSector( sector, -1 );
	}
	sp.lastJump = number;
	sp.sector = &se->second;
	sp.id = id;
	if ( SP_Piloting() ) {
		VectorCopy( pos, sp.pos );
		VectorSet( sp.ang, 0.0f, yaw, 0.0f );
		AnglesToAxis( sp.ang, sp.axis );
		VectorScale( sp.axis[0], sp.speed, sp.vel );
		sp.pendingYaw = sp.pendingPitch = 0.0f;
	}
	sp.others.clear();
	sp.bolts.clear();
	sp.flashes.clear();
	sp.marks.clear();
	sp.hurts.clear();
	sp.hitBy.clear();
	sp.pain = 0.0f;
	sp.targetFlashAt = sp.pipAt = 0;
	sp.puffs.clear();
	sp.smokeNext.clear();
	sp.flybyAt.clear();
	sp.target = -1;
	// the cinematic began as the countdown ended; else (C1B3R ahead of our count) it begins now
	if ( !sp.jumpAt )
		SP_StartJump();
	sp.hyperEnd = Q_max( cls.realtime + 600, sp.hyperStart + SP_HYPER_MS );
	sp.jumpAt = 0;
	sp.hyperState = 0;
	sp.course = 0;
	sp.safeUntil = cls.realtime + 10000;
	sp.safeUndocked = qfalse;
	SP_Message( va( "%s: out of hyperspace, no fire either way for 10 seconds", sp.sector->name.c_str() ) );
}

void CL_Space_Docked( qboolean docked, int why ) {
	static const char *whys[] = { "", "", "too far from the station to dock", "too fast to dock: slow down", "there's no station to dock at here" };

	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	if ( docked != sp.docked )
		SP_Message( docked ? va( "docked at the station: repaired. %s to undock", SPK_Name( SPK_DOCK ) ) : "undocked: no fire either way for 3 seconds" );
	else if ( why > 0 && why < (int)ARRAY_LEN( whys ) )
		SP_Message( whys[why] );
	// C1B3R keeps a ship just out of its berth from firing or being hurt for 3 seconds (SP_UNDOCK_SAFE_MS)
	if ( !docked && sp.docked && cls.realtime + SP_UNDOCK_SAFE_MS > sp.safeUntil ) {
		sp.safeUntil = cls.realtime + SP_UNDOCK_SAFE_MS;
		sp.safeUndocked = qtrue;
	}
	sp.docked = docked;
	if ( docked ) {
		sp.throttle = sp.speed = 0.0f;
		VectorClear( sp.vel );
	}
}

// the station nearest pos: one ships dock at (docking), or any (the autopilot); NULL none
static const spThing_t *SP_NearestStation( const vec3_t pos, qboolean docking ) {
	const spThing_t *best = NULL;
	float bestD = 0.0f;

	if ( !sp.sector )
		return NULL;
	for ( const spThing_t &t : sp.sector->things ) {
		const float d = Distance( pos, t.pos );

		if ( t.kind == SPT_STATION && ( !docking || t.dock > 0.0f ) && ( !best || d < bestD ) ) {
			best = &t;
			bestD = d;
		}
	}
	return best;
}

// how near a station's middle a ship docks from: within its docking distance (and a fifth), or up against
// its hull, whichever is further (a station scaled up past its docking distance is still docked at); C1B3R's
static float SP_DockReach( const spThing_t *st ) {
	return Q_max( st->dock * 1.2f, st->solid + SP_DOCK_TOUCH ) + ( sp.ship ? sp.ship->radius : 0.0f );
}

static void SP_Dock( void ) {
	const spThing_t *st = SP_NearestStation( sp.pos, qtrue );

	if ( !SP_Piloting() ) {
		SP_Message( "only from the helm, or in a ship of your own" );
		return;
	}
	if ( !sp.docked && st && Distance( sp.pos, st->pos ) > SP_DockReach( st ) ) {
		SP_Message( va( "fly to the station first (it's on the sector map: %s)", SPK_Name( SPK_MAP ) ) );
		return;
	}
	CL_SpaceNet_Dock( (qboolean)!sp.docked );
}

void CL_Space_Correct( const vec3_t pos, const vec3_t ang, const vec3_t vel ) {
	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	VectorCopy( pos, sp.pos );
	VectorCopy( ang, sp.ang );
	AnglesToAxis( sp.ang, sp.axis );
	VectorCopy( vel, sp.vel );
	sp.speed = VectorLength( sp.vel );
}

static float SP_LerpAngle( float a, float b, float f ) {
	float d = AngleNormalize180( b - a );

	return a + d * f;
}

// where another ship is now, to draw: between the two states round the time drawn, by their
// velocities (Hermite), or run on from the last for a little
static qboolean SP_OtherAt( const spOther_t &o, vec3_t pos, vec3_t ang ) {
	const int t = cls.realtime - SP_INTERP_MS;
	const spState_t *older = NULL, *newer = NULL;

	if ( !o.count )
		return qfalse;
	for ( int i = 0; i < o.count; i++ ) {
		const spState_t *s = &o.st[( o.head - i + SP_STATES ) % SP_STATES];

		if ( s->time > t ) {
			newer = s;
		} else {
			older = s;
			break;
		}
	}
	if ( older && newer && newer->time > older->time ) {
		const float span = ( newer->time - older->time ) * 0.001f;
		const float f = ( t - older->time ) * 0.001f / span;
		const float f2 = f * f, f3 = f2 * f;
		const float h00 = 2 * f3 - 3 * f2 + 1, h10 = f3 - 2 * f2 + f, h01 = -2 * f3 + 3 * f2, h11 = f3 - f2;

		for ( int k = 0; k < 3; k++ ) {
			pos[k] = h00 * older->pos[k] + h10 * span * older->vel[k] + h01 * newer->pos[k] + h11 * span * newer->vel[k];
			ang[k] = SP_LerpAngle( older->ang[k], newer->ang[k], f );
		}
		return qtrue;
	}
	// past the newest: run on, a little
	{
		const spState_t *last = &o.st[o.head];
		const float ahead = Com_Clamp( 0.0f, SP_EXTRAP_MS * 0.001f, ( t - last->time ) * 0.001f );

		VectorMA( last->pos, ahead, last->vel, pos );
		VectorCopy( last->ang, ang );
	}
	return qtrue;
}

/*
===============================================================================

Flying

===============================================================================
*/

// the ship's axes turned about one of their own: axis[a] stays, the other two turn by deg
static void SP_Turn( int a, float deg ) {
	const int b = ( a + 1 ) % 3, c = ( a + 2 ) % 3;
	const float r = DEG2RAD( deg ), cs = cosf( r ), sn = sinf( r );
	vec3_t nb, nc;

	for ( int k = 0; k < 3; k++ ) {
		nb[k] = sp.axis[b][k] * cs + sp.axis[c][k] * sn;
		nc[k] = sp.axis[c][k] * cs - sp.axis[b][k] * sn;
	}
	VectorCopy( nb, sp.axis[b] );
	VectorCopy( nc, sp.axis[c] );
}

// the axes back as angles, as AnglesToAxis made them (forward, left, up)
static void SP_AxisAngles( void ) {
	VectorNormalize( sp.axis[0] );
	CrossProduct( sp.axis[2], sp.axis[0], sp.axis[1] );
	VectorNormalize( sp.axis[1] );
	CrossProduct( sp.axis[0], sp.axis[1], sp.axis[2] );
	sp.ang[PITCH] = RAD2DEG( -asinf( Com_Clamp( -1.0f, 1.0f, sp.axis[0][2] ) ) );
	sp.ang[YAW] = RAD2DEG( atan2f( sp.axis[0][1], sp.axis[0][0] ) );
	sp.ang[ROLL] = RAD2DEG( atan2f( sp.axis[1][2], sp.axis[2][2] ) );
}

// the autopilot: the mouse's turn set toward the nearest gate or the station (SP_Fly turns at the ship's rate)
static void SP_Course( void ) {
	vec3_t target, rel;
	float best = 1e30f;

	if ( !sp.course || !sp.sector )
		return;
	(void)best;
	if ( sp.course == 4 ) {
		// our wing slot, beside and behind the leader: steered to, the throttle kept to their speed (SP_Fly)
		float speed;

		if ( !CL_SpaceLife_FollowSlot( target, &speed ) ) {
			sp.course = 0;
			SP_Message( "follow off: no wing leader to follow" );
			return;
		}
		sp.followSpeed = speed;
	} else if ( sp.course == 3 ) {
		VectorCopy( sp.coursePos, target );
		if ( Distance( target, sp.pos ) < 1500.0f ) {
			sp.course = 0;
			SP_Message( "there" );
			return;
		}
	} else {
		const spThing_t *st = SP_NearestStation( sp.pos, qtrue );

		if ( !st )
			st = SP_NearestStation( sp.pos, qfalse );
		if ( sp.course != 2 || !st ) {
			sp.course = 0;
			return;
		}
		VectorCopy( st->pos, target );
	}
	VectorSubtract( target, sp.pos, rel );
	// near the slot: the leader's heading, not the slot's point (else it circles it)
	if ( sp.course == 4 && VectorLength( rel ) < SPB_Radius() * 2.0f ) {
		vec3_t ang, pos;
		const int lead = CL_SpaceLife_Leader();

		if ( lead > 0 && SPB_OtherPose( lead, pos, ang, NULL ) ) {
			vec3_t fwd;

			AngleVectors( ang, fwd, NULL, NULL );
			VectorScale( fwd, 1000.0f, rel );
		}
	}
	{
		const float f = DotProduct( rel, sp.axis[0] ), l = DotProduct( rel, sp.axis[1] ), u = DotProduct( rel, sp.axis[2] );

		sp.pendingYaw = RAD2DEG( atan2f( l, f ) );
		sp.pendingPitch = -RAD2DEG( atan2f( u, sqrtf( f * f + l * l ) ) );
	}
}

// our ship out of a solid sphere it's in: at its surface, most of its speed gone
static void SP_PushOut( const vec3_t at, float touch ) {
	vec3_t off;
	float d;

	VectorSubtract( sp.pos, at, off );
	d = VectorNormalize( off );
	if ( d >= touch )
		return;
	if ( d < 0.001f )
		VectorSet( off, 0.0f, 0.0f, 1.0f );
	VectorMA( at, touch + 1.0f, off, sp.pos );
	if ( sp.speed > 0.0f && DotProduct( sp.axis[0], off ) < 0.0f ) {
		sp.speed *= 0.3f;
		if ( cls.realtime - sp.messageTime > 2000 )
			SP_Message( "collision!" );
	}
}

static void SP_Fly( float dt ) {
	const spShip_t *s = sp.ship;
	// building: the ship is held, slowing hard to a stop, whatever binds or the autopilot would have it do
	const qboolean building = SB_IsOpen();

	if ( building ) {
		sp.throttle = 0.0f;
		sp.course = 0;
		sp.boostHeld = qfalse;
		sp.pendingYaw = sp.pendingPitch = 0.0f;
	}
	// an ion bolt hit us: half the turn, no boost, for a moment
	const qboolean ionized = (qboolean)( cls.realtime < sp.ionizedUntil );
	// a ship that doesn't boost (its own numbers): none at all
	const qboolean wantBoost = (qboolean)( ( SP_Act( SPK_BOOST ) || sp.boostHeld ) && sp.throttle > 0.0f && !ionized
		&& s->boost > 1.0f && s->boostTime > 0.0f );
	const qboolean boost = (qboolean)( wantBoost && !sp.boostSpent );
	float turn = s->turnRate * dt * ( ionized ? 0.5f : 1.0f ), take, target, sideSpeed = 0.0f, moveSpeed = 0.0f;

	if ( sp.move >= 0 ) {
		// a maneuver: flown as it's shaped, the mouse and the roll keys let go meanwhile
		const float p = Com_Clamp( 0.0f, 1.0f, ( cls.realtime - sp.moveStart ) / (float)Q_max( 1, SMV_Ms( sp.move ) ) );
		smvPose_t now;

		SMV_Pose( sp.move, p, sp.moveRight, &now );
		SP_Turn( 0, now.roll - sp.moveDone.roll );
		SP_Turn( 1, now.pitch - sp.moveDone.pitch );
		SP_Turn( 2, now.yaw - sp.moveDone.yaw );
		VectorMA( sp.pos, now.side - sp.moveDone.side, sp.moveSide, sp.pos );
		sideSpeed = dt > 0.0f ? ( now.side - sp.moveDone.side ) / dt : 0.0f;
		moveSpeed = now.speed;
		sp.moveDone = now;
		sp.pendingYaw = sp.pendingPitch = 0.0f;
		if ( p >= 1.0f ) {
			// out of it: no faster than the ship goes (C1B3R's slack ends soon after)
			sp.move = -1;
			moveSpeed = 0.0f;
			sp.speed = Q_min( sp.speed, s->maxSpeed * s->boost );
		}
	} else {
		// the mouse's turn, at most the ship's rate (the rest waits); yaw about the ship's up, pitch its left
		take = Com_Clamp( -turn, turn, sp.pendingYaw );
		sp.pendingYaw -= take;
		SP_Turn( 2, take );
		take = Com_Clamp( -turn, turn, sp.pendingPitch );
		sp.pendingPitch -= take;
		SP_Turn( 1, take );
		// roll (A and D, unless rebound)
		if ( SP_Act( SPK_ROLL_LEFT ) )
			SP_Turn( 0, -s->rollRate * dt * ( ionized ? 0.5f : 1.0f ) );
		if ( SP_Act( SPK_ROLL_RIGHT ) )
			SP_Turn( 0, s->rollRate * dt * ( ionized ? 0.5f : 1.0f ) );
	}
	SP_AxisAngles();
	// what the mouse asked more than a second's turn is let go
	sp.pendingYaw = Com_Clamp( -s->turnRate, s->turnRate, sp.pendingYaw );
	sp.pendingPitch = Com_Clamp( -s->turnRate, s->turnRate, sp.pendingPitch );

	// throttle (W and S, X stops, unless rebound)
	if ( SP_Act( SPK_THROTTLE_UP ) )
		sp.throttle = Com_Clamp( 0.0f, 1.0f, sp.throttle + 0.6f * dt );
	if ( SP_Act( SPK_THROTTLE_DOWN ) )
		sp.throttle = Com_Clamp( 0.0f, 1.0f, sp.throttle - 0.6f * dt );
	if ( SP_Act( SPK_STOP ) )
		sp.throttle = 0.0f;
	// following the wing's leader: W, S or X take over; else the throttle keeps to their speed and how far the slot is
	if ( sp.course == 4 ) {
		if ( SP_Act( SPK_THROTTLE_UP ) || SP_Act( SPK_THROTTLE_DOWN ) || SP_Act( SPK_STOP ) ) {
			sp.course = 0;
			SP_Message( "follow off" );
		} else {
			vec3_t slot, rel;
			float lead;

			if ( CL_SpaceLife_FollowSlot( slot, &lead ) ) {
				VectorSubtract( slot, sp.pos, rel );
				const float ahead = DotProduct( rel, sp.axis[0] );
				const float want = Com_Clamp( 0.0f, s->maxSpeed, lead + Com_Clamp( -lead, s->maxSpeed, ahead * 0.6f ) );

				sp.throttle += Com_Clamp( -1.5f * dt, 1.5f * dt, want / Q_max( 1.0f, s->maxSpeed ) - sp.throttle );
				sp.throttle = Com_Clamp( 0.0f, 1.0f, sp.throttle );
			}
		}
	}
	// the boost bar: drains while boosting, refills while not; run dry, none till it's back to a quarter
	if ( boost ) {
		sp.boostLeft -= dt / Q_max( 0.5f, s->boostTime );
		if ( sp.boostLeft <= 0.0f ) {
			sp.boostLeft = 0.0f;
			sp.boostSpent = qtrue;
		}
	} else {
		sp.boostLeft = Q_min( 1.0f, sp.boostLeft + dt / Q_max( 0.5f, s->boostRecharge ) );
		if ( sp.boostSpent && sp.boostLeft >= 0.25f )
			sp.boostSpent = qfalse;
	}
	target = sp.throttle * s->maxSpeed * ( boost ? s->boost : 1.0f );
	if ( moveSpeed > 0.0f ) {
		// the dive: twice the boost at once, the boost bar untouched
		target = s->maxSpeed * moveSpeed;
		sp.speed = Q_min( target, sp.speed + s->accel * 4.0f * dt );
	} else if ( sp.speed < target )
		sp.speed = Q_min( target, sp.speed + s->accel * dt );
	else
		sp.speed = Q_max( target, sp.speed - s->accel * ( building ? 6.0f : 1.5f ) * dt );
	VectorScale( sp.axis[0], sp.speed, sp.vel );
	VectorMA( sp.pos, dt, sp.vel, sp.pos );
	// a sidestep's own speed, for C1B3R to see (the ship's already there)
	VectorMA( sp.vel, sideSpeed, sp.moveSide, sp.vel );

	// what's solid: out of it, slowed (C1B3R does the same, and hurts the ship by how hard it hit)
	if ( sp.sector ) {
		const float size = s->radius * 0.85f;

		for ( const spThing_t &t : sp.sector->things ) {
			if ( t.kind == SPT_FIELD ) {
				if ( t.solid <= 0.0f || Distance( sp.pos, t.pos ) > t.bound + size )
					continue;
				for ( const spRock_t &r : t.rocks )
					SP_PushOut( r.pos, r.radius + size );
			} else if ( t.solid > 0.0f && t.kind != SPT_NPC ) {
				SP_PushOut( t.pos, t.solid + size );
			}
		}
	}

	// the sector's edge
	if ( sp.sector && VectorLength( sp.pos ) > sp.sector->radius * 0.995f ) {
		VectorNormalize( sp.pos );
		VectorScale( sp.pos, sp.sector->radius * 0.995f, sp.pos );
		sp.speed *= 0.5f;
		if ( cls.realtime - sp.messageTime > 3000 )
			SP_Message( "the sector's edge: turn back" );
	}
}

// the ship this map is the inside of, as C1B3R says it: ok none | ok parked <item> <type> | ok <type> <sector> <id> <x> <y>
// <z> <yaw> <pilot>; then its helm and turret spots (helm x y z yaw reach; turret x y z reach facing arc)
static void SP_ReadMapShip( const char *answer ) {
	std::string all( answer );
	size_t at = 0;
	qboolean first = qtrue;

	while ( at < all.size() ) {
		size_t nl = all.find( '\n', at );
		const std::string line = all.substr( at, nl == std::string::npos ? std::string::npos : nl - at );
		std::vector<std::string> f;
		size_t a = 0;

		at = nl == std::string::npos ? all.size() : nl + 1;
		while ( a <= line.size() ) {
			size_t tab = line.find( '\t', a );

			f.push_back( line.substr( a, tab == std::string::npos ? std::string::npos : tab - a ) );
			if ( tab == std::string::npos )
				break;
			a = tab + 1;
		}
		if ( first ) {
			first = qfalse;
			if ( f.size() < 2 || f[0] != "ok" || f[1] == "none" ) {
				sp.mapShip = NULL;
				sp.mapInSpace = qfalse;
				return;
			}
			const qboolean parked = (qboolean)( f[1] == "parked" );
			const std::string type = parked ? ( f.size() > 3 ? f[3] : "" ) : f[1];
			auto sh = sp.ships.find( type );

			if ( sh == sp.ships.end() ) {
				sp.mapShip = NULL;
				sp.mapInSpace = qfalse;
				return;
			}
			sp.mapShipData = sh->second;
			sp.mapShipData.turrets.clear();
			sp.mapShipData.helmRadius = 0.0f;
			sp.mapShip = &sp.mapShipData;
			sp.mapInSpace = (qboolean)!parked;
			sp.mapItem = parked && f.size() > 2 ? atoi( f[2].c_str() ) : 0;
		} else if ( f[0] == "helm" && f.size() > 5 ) {
			VectorSet( sp.mapShipData.helmOrg, (float)atof( f[1].c_str() ), (float)atof( f[2].c_str() ), (float)atof( f[3].c_str() ) );
			sp.mapShipData.helmYaw = (float)atof( f[4].c_str() );
			sp.mapShipData.helmRadius = (float)atof( f[5].c_str() );
		} else if ( f[0] == "turret" && f.size() > 6 ) {
			spTurret_t tu = { { (float)atof( f[1].c_str() ), (float)atof( f[2].c_str() ), (float)atof( f[3].c_str() ), (float)atof( f[4].c_str() ) },
				(float)atof( f[5].c_str() ), (float)atof( f[6].c_str() ) };

			sp.mapShipData.turrets.push_back( tu );
		}
	}
}

// the map we're on: whether it's the inside of a ship (any ship item an admin gave it as its inside), that ship in
// space (aboard, then), or one of ours parked (its helm takes it up)
static void SP_MapFrame( void ) {
	char map[MAX_QPATH];
	const char *session = CL_Presence_Session();

	// the content, once, to know the ships
	if ( !sp.contentKnown && session && cls.state == CA_ACTIVE && cls.realtime >= sp.nextContent && spContentHttp.state != HTTP_BUSY ) {
		sp.nextContent = cls.realtime + 30000;
		SP_AskContent();
	}
	COM_StripExtension( COM_SkipPath( cl.mapname ), map, sizeof( map ) );
	Q_strlwr( map );
	if ( cls.state != CA_ACTIVE )
		map[0] = '\0';
	if ( strcmp( map, sp.mapName ) ) {
		// another map: off the last one's ship
		if ( sp.mode == SP_ABOARD ) {
			CL_SpaceNet_Leave( qfalse );
			SP_Stop();
		}
		Q_strncpyz( sp.mapName, map, sizeof( sp.mapName ) );
		sp.mapShip = NULL;
		sp.mapInSpace = qfalse;
		sp.nextPoll = 0;
	}
	// (an answer asked for before we came aboard says nothing of now)
	if ( HTTP_Poll( &spMapHttp ) && spMapHttp.status == 200 && sp.pollAt >= sp.boardedAt && sp.contentKnown ) {
		const std::string name = sp.mapShip ? sp.mapShip->name : std::string();

		SP_ReadMapShip( spMapHttp.answer );
		if ( !sp.mapInSpace ) {
			if ( sp.mode == SP_ABOARD ) {
				CL_SpaceNet_Leave( qfalse );
				SP_Stop();
				SP_Message( va( "the %s has landed", name.empty() ? "ship" : name.c_str() ) );
			}
		} else if ( sp.mode == SP_OFF && !CL_SpaceNet_Busy() ) {
			// in space: aboard, as crew
			sp.pendingRole = 1;
			CL_SpaceNet_Aboard( "/v2/space/board", sp.mapName, 0 );
		}
	}
	if ( HTTP_Poll( &spLandHttp ) ) {
		if ( spLandHttp.status == 200 ) {
			CL_SpaceNet_Leave( qfalse );
			SP_Stop();
			SP_Message( "landed" );
			sp.nextPoll = 0;
		} else {
			SP_Message( spLandHttp.answer[0] ? spLandHttp.answer : "C1B3R didn't answer" );
		}
	}
	// asked every 3 seconds while it's a ship's inside, every 10 while it isn't (an admin may make it one)
	if ( map[0] && sp.contentKnown && session && cls.realtime >= sp.nextPoll && spMapHttp.state != HTTP_BUSY ) {
		std::string body = "{\"session\":";

		sp.nextPoll = cls.realtime + ( sp.mapShip ? 3000 : 10000 );
		sp.pollAt = cls.realtime;
		CL_Presence_Json( body, session );
		body += ",\"map\":";
		CL_Presence_Json( body, sp.mapName );
		body += "}";
		CL_Presence_Post( &spMapHttp, "/v2/space/mapship", body );
	}
}

/*
===============================================================================

Hyperspace: the galaxy map's jump, as C1B3R calculates and counts it down, and its cinematic

===============================================================================
*/

// the ship we jump in: ours, or the map's we're aboard
static const spShip_t *SP_JumpShip( void ) {
	return sp.mode == SP_ABOARD && sp.mapShip ? sp.mapShip : sp.ship;
}

static int SP_HyperLeft( void ) {
	return sp.hyperLeft - ( cls.realtime - sp.hyperHeard );
}

static qboolean SP_InCinematic( void ) {
	return (qboolean)( sp.hyperStart && cls.realtime >= sp.hyperStart && cls.realtime < sp.hyperEnd + 300 );
}

// the countdown's over: the hyperdrive, the camera out, the ship off (C1B3R's SECTOR follows)
static void SP_StartJump( void ) {
	const spShip_t *ship = SP_JumpShip();

	sp.jumpAt = sp.hyperStart = cls.realtime;
	sp.hyperEnd = cls.realtime + SP_HYPER_MS;
	sp.cineEndHeard = qfalse;
	sp.hyperState = 0;
	SG_Open( qfalse );
	sp.mapOpen = qfalse;
	if ( ship && ship->sHyper )
		S_StartLocalSound( ship->sHyper, CHAN_AUTO );
}

void CL_Space_Hyper( int state, int msLeft, const char *sector ) {
	auto se = sp.sectors.find( sector );

	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	if ( state == 1 && ( sp.hyperState != 1 || sp.hyperDest != sector ) ) {
		sp.hyperTotal = Q_max( 1000, msLeft );
		SP_Message( va( "calculating the jump to %s", se != sp.sectors.end() ? se->second.name.c_str() : sector ) );
	}
	if ( state == 0 && sp.hyperState != 0 && !sp.jumpAt )
		SP_Message( sp.docked ? "the jump called off: docked" : "the jump called off" );
	if ( state == 2 && sp.hyperState != 2 )
		sp.lastBeep = 11;
	sp.hyperState = state;
	sp.hyperLeft = msLeft;
	sp.hyperHeard = cls.realtime;
	sp.hyperDest = sector;
}

static void SP_HyperFrame( void ) {
	if ( sp.hyperState == 2 && !sp.jumpAt ) {
		const int left = SP_HyperLeft(), second = ( left + 999 ) / 1000;

		if ( left <= 0 ) {
			SP_StartJump();
		} else if ( second < sp.lastBeep ) {
			sp.lastBeep = second;
			S_StartLocalSound( sp.sBeep, CHAN_AUTO );
		}
	}
	// C1B3R never said we're there: back to where we were
	if ( sp.jumpAt && cls.realtime - sp.jumpAt > SP_JUMP_WAIT ) {
		sp.jumpAt = 0;
		sp.hyperEnd = cls.realtime;
		SP_Message( "the jump didn't happen" );
	}
	// out of hyperspace: its sound
	if ( sp.hyperStart && !sp.jumpAt && !sp.cineEndHeard && cls.realtime >= sp.hyperEnd - 150 ) {
		sp.cineEndHeard = qtrue;
		if ( cls.realtime - sp.hyperEnd < 1000 )
			S_StartLocalSound( sp.sHyperEnd, CHAN_AUTO );
	}
}

void CL_Space_Frame( void ) {
	// wingmates, as cl_spacelife knows them: their colour on the radar, the map and the target box
	for ( auto &it : sp.others )
		it.second.wingmate = CL_SpaceLife_Wingmate( it.first );

	static int lastCool;
	float dt;

	SP_LookFrame();
	if ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) {
		SP_Cool( Q_min( 200, cls.realtime - lastCool ) );
		SP_HyperFrame();
	}
	lastCool = cls.realtime;

	if ( HTTP_Poll( &spSectorHttp ) && spSectorHttp.status == 200 && !strncmp( spSectorHttp.answer, "ok", 2 ) )
		SP_ReadContent( spSectorHttp.answer, 2 );
	if ( HTTP_Poll( &spContentHttp ) ) {
		const qboolean refresh = sp.refreshing;

		sp.refreshing = qfalse;
		if ( spContentHttp.status == 200 && !strncmp( spContentHttp.answer, "ok", 2 ) ) {
			SP_ReadContent( spContentHttp.answer, refresh && ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) ? 1 : 0 );
			if ( sp.mode == SP_CONTENT ) {
				sp.mode = SP_LAUNCHING;
				CL_SpaceNet_Launch( sp.wantShip.c_str(), sp.wantSector.c_str() );
			}
		} else if ( sp.mode == SP_CONTENT ) {
			sp.mode = SP_OFF;
			SP_Message( va( "no space content: %s", spContentHttp.answer[0] ? spContentHttp.answer : "C1B3R didn't answer" ) );
		}
	}
	SP_MapFrame();
	SB_Frame();
	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	if ( cls.state != CA_ACTIVE ) {
		SP_Leave();
		return;
	}
	// C1B3R gone quiet: back to the ground after a while
	if ( CL_SpaceNet_Silence() > SP_GIVEUP_MS ) {
		SP_Leave();
		SP_Message( "the signal was lost: back on the ground" );
		return;
	}
	dt = Com_Clamp( 0.0f, 0.1f, ( cls.realtime - sp.lastFrame ) * 0.001f );
	sp.lastFrame = cls.realtime;
	if ( SP_Piloting() ) {
		if ( !sp.docked ) {
			SP_Course();
			SP_Fly( dt );
		}
		// in hyperspace: no poses (they'd be the old sector's) till C1B3R's SECTOR is in
		if ( !sp.jumpAt )
			CL_SpaceNet_SendPose( sp.pos, sp.ang, sp.vel, sp.throttle );
		// Mouse1 the first weapon, Mouse2 the second, held down
		if ( !SG_IsOpen() && !SB_HoldsFire() && sp.ship && !sp.docked && cls.realtime >= sp.safeUntil ) {
			if ( SP_Act( SPK_FIRE ) )
				SP_TryFire( sp.ship, 0, sp.axis[0] );
			if ( SP_Act( SPK_FIRE2 ) )
				SP_TryFire( sp.ship, 1, sp.axis[0] );
		}
	}
	SP_MoveBolts();
	// bolts past their life, flashes done
	for ( auto it = sp.bolts.begin(); it != sp.bolts.end(); ) {
		if ( cls.realtime - it->born > SP_BoltLife( it->kind ) )
			it = sp.bolts.erase( it );
		else
			++it;
	}
	for ( auto it = sp.flashes.begin(); it != sp.flashes.end(); ) {
		if ( cls.realtime - it->born > ( it->blast ? SP_BLAST_MS : SP_FLASH_MS ) )
			it = sp.flashes.erase( it );
		else
			++it;
	}
	// ships not heard of for a while are gone
	for ( auto it = sp.others.begin(); it != sp.others.end(); ) {
		if ( cls.realtime - it->second.lastSeen > SP_GONE_MS )
			it = sp.others.erase( it );
		else
			++it;
	}
}

/*
===============================================================================

Input

===============================================================================
*/

// the ship we're in: where it is (ours, or the map's we're at the helm of)
static void SP_OwnPos( vec3_t out ) {
	vec3_t ang;
	auto it = sp.others.find( sp.id );

	// a gunner's (or crew's): the map's ship, as C1B3R says it is
	if ( !SP_Piloting() && it != sp.others.end() && SP_OtherAt( it->second, out, ang ) )
		return;
	VectorCopy( sp.pos, out );
}

// the ship we're on: its velocity (ours flown, else the map's ship's)
static void SP_OwnVel( vec3_t out ) {
	auto it = sp.others.find( sp.id );

	if ( !SP_Piloting() && it != sp.others.end() )
		VectorCopy( it->second.st[it->second.head].vel, out );
	else
		VectorCopy( sp.vel, out );
}

// a target worth keeping: still in the sector, drawn, not too far
static qboolean SP_TargetOk( int id ) {
	auto it = sp.others.find( id );
	vec3_t pos, ang, me;

	if ( id < 0 || id == sp.id || it == sp.others.end() || !SP_OtherAt( it->second, pos, ang ) )
		return qfalse;
	SP_OwnPos( me );
	return (qboolean)( Distance( pos, me ) < 30000.0f );
}

// how: 0 the nearest (again: the next nearest), 1 the next nearest, 2 the nearest attacking NPC,
// 3 the one nearest the crosshair
static void SP_PickTarget( int how ) {
	std::vector<std::pair<float, int>> near;
	vec3_t me, pos, ang, rel;
	float best = cosf( DEG2RAD( 10.0f ) );
	int pick = -1;

	SP_OwnPos( me );
	for ( auto &it : sp.others ) {
		if ( !SP_TargetOk( it.first ) || ( how == 2 && it.second.kind != 2 ) || ( how != 3 && it.second.kind == 3 ) )
			continue;
		SP_OtherAt( it.second, pos, ang );
		VectorSubtract( pos, me, rel );
		if ( how == 3 ) {
			const float d = VectorNormalize( rel ), dot = DotProduct( rel, sp.axis[0] );

			if ( d > 1.0f && dot > best ) {
				best = dot;
				pick = it.first;
			}
			continue;
		}
		near.push_back( std::make_pair( VectorLength( rel ), it.first ) );
	}
	if ( how != 3 && !near.empty() ) {
		std::sort( near.begin(), near.end() );
		pick = near[0].second;
		if ( how <= 1 && sp.target >= 0 ) {
			// the one after the current, round to the nearest again
			for ( size_t i = 0; i < near.size(); i++ ) {
				if ( near[i].second == sp.target ) {
					pick = near[( i + 1 ) % near.size()].second;
					break;
				}
			}
		}
	}
	if ( pick < 0 ) {
		SP_Message( how == 2 ? "no ship attacking within reach" : how == 3 ? "no ship under the crosshair" : "no ship within reach" );
		return;
	}
	sp.target = pick;
}

void CL_Space_Target( const char *how ) {
	if ( !SP_Piloting() )
		return;
	if ( !Q_stricmp( how, "clear" ) )
		sp.target = -1;
	else if ( !Q_stricmp( how, "next" ) )
		SP_PickTarget( 1 );
	else if ( !Q_stricmp( how, "hostile" ) )
		SP_PickTarget( 2 );
	else if ( !Q_stricmp( how, "crosshair" ) )
		SP_PickTarget( 3 );
	else
		SP_PickTarget( 0 );
}

// the wheel: the outside views (behind the ship, a gunner's) nearer or farther
qboolean CL_Space_Wheel( int key ) {
	if ( !( SP_Piloting() || ( sp.turret && sp.mode == SP_ABOARD ) ) )
		return qfalse;
	if ( SG_IsOpen() ) {
		SG_Wheel( (qboolean)( key == A_MWHEELUP ) );
		return qtrue;
	}
	if ( sp.mapOpen ) {
		SM_Wheel( (qboolean)( key == A_MWHEELUP ) );
		return qtrue;
	}
	if ( SP_Piloting() && SB_Wheel( key ) )
		return qtrue;
	if ( sp.zoom <= 0.0f )
		sp.zoom = 1.0f;
	sp.zoom = Com_Clamp( 0.4f, 3.0f, sp.zoom * ( key == A_MWHEELUP ? 1.0f / 1.12f : 1.12f ) );
	return qtrue;
}

void CL_Space_KeyEvent( int key, qboolean down ) {
	if ( key < 0 || key >= MAX_KEYS )
		return;
	if ( !SP_Piloting() ) {
		sp.held[key] = qfalse;
		return;
	}
	// a line being typed to the sector or a linked ship, a hail answered (F1/F2), a planet landed on (F)
	if ( !SG_IsOpen() && CL_SpaceLife_Key( key, down ) ) {
		sp.held[key] = qfalse;
		return;
	}
	// building (an admin): its panel's keys and clicks, and its placing keys, first
	if ( !SG_IsOpen() && SB_KeyEvent( key, down ) ) {
		sp.held[key] = qfalse;
		return;
	}
	sp.held[key] = down;
	// the galaxy map open: its keys and clicks first
	if ( SG_IsOpen() && SG_Key( key, down ) ) {
		sp.held[key] = qfalse;
		return;
	}
	if ( !down )
		return;
	// the flight's keys are cl_spacekeys.cpp's (Controls, Space); any other key runs its bind if that's a space command
	{
		const int a = SPK_Action( key );
		const char *bind;

		if ( a < 0 ) {
			if ( key == A_MWHEELUP || key == A_MWHEELDOWN )
				CL_Space_Wheel( key );
			else if ( ( bind = Key_GetBinding( key ) ) != NULL && !Q_stricmpn( bind, "space ", 6 ) )
				Cbuf_AddText( va( "%s\n", bind ) );
			return;
		}
		if ( SPK_Command( a ) ) {
			Cbuf_AddText( va( "%s\n", SPK_Command( a ) ) );
			return;
		}
	}
	if ( SPK_Is( key, SPK_BUILD ) && !SG_IsOpen() )
		SB_Toggle();
	if ( SPK_Is( key, SPK_HYPER ) && !sp.jumpAt )
		SG_Open( qtrue );
	if ( SPK_Is( key, SPK_DOCK ) )
		SP_Dock();
	if ( SPK_Is( key, SPK_MAP ) )
		sp.mapOpen = (qboolean)!sp.mapOpen;
	// follow our wing's leader (again: off)
	if ( SPK_Is( key, SPK_FOLLOW ) )
		Cbuf_AddText( "space wing follow\n" );
	// targets: the nearest (again: the next; with Shift the nearest attacker), the nearest attacker, the one
	// under the crosshair, none
	if ( SPK_Is( key, SPK_TARGET ) )
		SP_PickTarget( sp.held[A_SHIFT] || sp.held[A_SHIFT2] ? 2 : 0 );
	if ( SPK_Is( key, SPK_TARGET_ATTACKER ) )
		SP_PickTarget( 2 );
	if ( SPK_Is( key, SPK_TARGET_AIM ) )
		SP_PickTarget( 3 );
	if ( SPK_Is( key, SPK_TARGET_NONE ) )
		sp.target = -1;
	if ( ( SPK_Is( key, SPK_FIRE ) || SPK_Is( key, SPK_FIRE2 ) ) && !SG_IsOpen() && sp.ship && ( SPK_Is( key, SPK_FIRE ) ? 0 : 1 ) >= sp.ship->numWeapons )
		SP_NoWeapon( SPK_Is( key, SPK_FIRE ) ? 0 : 1 );
	if ( key == A_MWHEELUP || key == A_MWHEELDOWN )
		CL_Space_Wheel( key );
	if ( SPK_Is( key, SPK_VIEW ) ) {
		if ( sp.mode == SP_ABOARD )
			sp.chase = (qboolean)!sp.chase;
		else
			sp.cockpit = (qboolean)!sp.cockpit;
	}
}

void CL_Space_MouseEvent( int dx, int dy ) {
	if ( !SP_Piloting() )
		return;
	// the galaxy map open: the mouse moves its pointer, not the ship
	if ( SG_IsOpen() ) {
		SG_Mouse( dx, dy );
		return;
	}
	// the build panel's pointer (Tab)
	if ( SB_MouseEvent( dx, dy ) )
		return;
	if ( abs( dx ) + abs( dy ) > 2 )
		sp.course = 0;		// the mouse takes over from the autopilot
	sp.pendingYaw -= dx * cl_sensitivity->value * m_yaw->value;
	sp.pendingPitch += dy * cl_sensitivity->value * m_pitch->value;
}

void CL_Space_Escape( void ) {
	// Esc closes what's open first: the line typed, the galaxy map, the sector map
	if ( CL_SpaceLife_Escape() )
		return;
	if ( SG_IsOpen() ) {
		SG_Open( qfalse );
		return;
	}
	if ( SB_Escape() )
		return;
	if ( sp.mapOpen ) {
		sp.mapOpen = qfalse;
		return;
	}
	SP_Leave();
}

static void SP_MapToShip( const vec3_t v, const vec3_t shipAxis[3], vec3_t out );

// the turret spot of the map's ship we stand at (1 on), or 0
static int SP_NearTurret( void ) {
	if ( !sp.mapShip )
		return 0;
	for ( size_t i = 0; i < sp.mapShip->turrets.size(); i++ ) {
		const float *t = sp.mapShip->turrets[i].v;

		if ( Distance( cl.snap.ps.origin, t ) < t[3] )
			return (int)i + 1;
	}
	return 0;
}

// flying: the character on the ground stands still. Use at a ship map's helm takes it
void CL_Space_FilterCmd( usercmd_t *cmd ) {
	const qboolean use = (qboolean)( ( cmd->buttons & BUTTON_USE ) != 0 );

	if ( SP_Piloting() ) {
		cmd->forwardmove = cmd->rightmove = cmd->upmove = 0;
		cmd->buttons = 0;
		cmd->generic_cmd = 0;
		return;
	}
	// manning a turret: the character stands, Attack fires where they look, Use (or walking off) lets go
	if ( sp.turret ) {
		const qboolean attack = (qboolean)( ( cmd->buttons & BUTTON_ATTACK ) != 0 );

		if ( sp.mode != SP_ABOARD || !sp.mapShip || ( use && !sp.useHeld ) ) {
			sp.turret = 0;
			SP_Message( "you left the turret" );
		} else {
			vec3_t fwd, dir, pos, ang, axis[3];
			auto it = sp.others.find( sp.id );

			const spShip_t *guns = sp.ship ? sp.ship : sp.mapShip;		// the ship flown's (the one picked), else the map's
			const spTurret_t &tu = sp.mapShip->turrets[Com_Clampi( 0, (int)sp.mapShip->turrets.size() - 1, sp.turret - 1 )];

			cmd->forwardmove = cmd->rightmove = cmd->upmove = 0;
			cmd->buttons &= ~( BUTTON_ATTACK | BUTTON_ALT_ATTACK | BUTTON_USE );
			// a turret that doesn't turn all the way round: the look kept within its arc
			if ( tu.arc > 0.0f && tu.arc < 360.0f ) {
				const float off = AngleNormalize180( cl.viewangles[YAW] - tu.yaw ), half = tu.arc * 0.5f;

				if ( off > half || off < -half )
					cl.viewangles[YAW] = tu.yaw + Com_Clamp( -half, half, off );
			}
			// a turret fires the ship's first weapon
			if ( attack && guns->numWeapons > 0 && it != sp.others.end() && SP_OtherAt( it->second, pos, ang ) ) {
				AnglesToAxis( ang, axis );
				AngleVectors( cl.viewangles, fwd, NULL, NULL );
				SP_MapToShip( fwd, axis, dir );
				SP_TryFire( guns, 0, dir );
			}
		}
		sp.useHeld = use;
		return;
	}
	if ( use && !sp.useHeld && sp.mapShip ) {
		const int t = SP_NearTurret();

		if ( sp.mapShip->helmRadius > 0.0f && Distance( cl.snap.ps.origin, sp.mapShip->helmOrg ) < sp.mapShip->helmRadius )
			SP_TakeHelm( 0 );
		else if ( t && sp.mode == SP_ABOARD ) {
			sp.turret = t;
			SP_Message( "at the turret: Attack fires, Use lets go" );
		}
	}
	sp.useHeld = use;
}

qboolean CL_Space_Hide2D( float x, float y, float w, float h ) {
	return (qboolean)( SP_Piloting() || ( sp.turret && sp.mode == SP_ABOARD ) );
}

/*
===============================================================================

The view

===============================================================================
*/

// a point relative to the camera as it's drawn, smaller, and nearer still when far: where, and the scale
static float SP_Squeeze( const vec3_t rel, vec3_t out ) {
	const float d = VectorLength( rel );
	float to;

	if ( d * SP_SCENE <= SP_NEAR ) {
		VectorScale( rel, SP_SCENE, out );
		return SP_SCENE;
	}
	to = SP_NEAR + ( SP_FAR - SP_NEAR ) * ( 1.0f - expf( -( d - SP_NEAR / SP_SCENE ) / 30000.0f ) );
	VectorScale( rel, to / d, out );
	return to / d;
}

static void SP_AddModelA( qhandle_t model, const vec3_t worldPos, const vec3_t angles, float scale, const vec3_t cam, int alpha );

static void SP_AddModel( qhandle_t model, const vec3_t worldPos, const vec3_t angles, float scale, const vec3_t cam ) {
	SP_AddModelA( model, worldPos, angles, scale, cam, 255 );
}

// alpha under 255: see-through (a build mode's ghost)
static void SP_AddModelA( qhandle_t model, const vec3_t worldPos, const vec3_t angles, float scale, const vec3_t cam, int alpha ) {
	refEntity_t ent;
	vec3_t rel;
	float k;

	if ( !model )
		return;
	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_MODEL;
	ent.hModel = model;
	VectorSubtract( worldPos, cam, rel );
	k = SP_Squeeze( rel, ent.origin ) * scale;
	VectorCopy( ent.origin, ent.oldorigin );
	AnglesToAxis( angles, ent.axis );
	if ( k != 1.0f ) {
		for ( int i = 0; i < 3; i++ )
			VectorScale( ent.axis[i], k, ent.axis[i] );
		ent.nonNormalizedAxes = qtrue;
	}
	ent.renderfx = RF_NOSHADOW | ( alpha < 255 ? RF_FORCE_ENT_ALPHA : 0 );
	ent.shaderRGBA[0] = ent.shaderRGBA[1] = ent.shaderRGBA[2] = 255;
	ent.shaderRGBA[3] = (byte)Com_Clampi( 0, 255, alpha );
	re->AddRefEntityToScene( &ent );
}

/*
===============================================================================

Looks: a ship item's skin, paint, trim and parts (C1B3R's), and ships drawn with them

===============================================================================
*/

static void SP_RegisterLook( spLook_t &look ) {
	look.hSkin = 0;
	for ( spPart_t &p : look.parts )
		p.hModel = re->RegisterModel( p.model.c_str() );
}

// "ok <version>", then skin <name>; paint <r g b a>; trim <r g b a>; part <model> <x y z p y r scale>
static void SP_ReadLook( spLook_t &look, const char *answer ) {
	const char *l = answer;

	look = spLook_t();
	look.version = atoi( answer + 3 );
	while ( ( l = strchr( l, '\n' ) ) != NULL ) {
		char line[512], *tab;

		l++;
		Q_strncpyz( line, l, sizeof( line ) );
		line[strcspn( line, "\n" )] = '\0';
		if ( !( tab = strchr( line, '\t' ) ) )
			continue;
		*tab++ = '\0';
		if ( !strcmp( line, "skin" ) ) {
			look.skin = tab;
		} else if ( !strcmp( line, "paint" ) || !strcmp( line, "trim" ) ) {
			int c[4] = { 0, 0, 0, 0 };
			byte *out = !strcmp( line, "paint" ) ? look.paint : look.trim;

			sscanf( tab, "%i %i %i %i", &c[0], &c[1], &c[2], &c[3] );
			for ( int k = 0; k < 4; k++ )
				out[k] = (byte)Com_Clampi( 0, 255, c[k] );
		} else if ( !strcmp( line, "engine" ) ) {
			look.hasEngine = (qboolean)( sscanf( tab, "%f %f %f %f %f %f %f", &look.engineOrg[0], &look.engineOrg[1], &look.engineOrg[2],
				&look.enginePitch, &look.engineYaw, &look.engineSpread, &look.engineSize ) == 7 );
		} else if ( !strcmp( line, "part" ) ) {
			spPart_t p;
			char *nums = strchr( tab, '\t' );

			if ( !nums )
				continue;
			*nums++ = '\0';
			p.model = tab;
			if ( sscanf( nums, "%f %f %f %f %f %f %f", &p.org[0], &p.org[1], &p.org[2], &p.ang[0], &p.ang[1], &p.ang[2], &p.scale ) != 7 )
				continue;
			p.hModel = 0;
			look.parts.push_back( p );
		}
	}
	SP_RegisterLook( look );
}

// a ship's look, if it's known at this version; else asked for (and NULL meanwhile)
static const spLook_t *SP_LookFor( int item, int version ) {
	if ( item <= 0 || version <= 0 )
		return NULL;
	auto it = sp.looks.find( item );
	if ( it != sp.looks.end() && it->second.version == version )
		return &it->second;
	if ( sp.lookAsking != item && std::find( sp.lookWanted.begin(), sp.lookWanted.end(), item ) == sp.lookWanted.end()
		&& sp.lookWanted.size() < 64 )
		sp.lookWanted.push_back( item );
	return it != sp.looks.end() ? &it->second : NULL;		// the old one till the new is in
}

static void SP_LookFrame( void ) {
	const char *session = CL_Presence_Session();

	if ( HTTP_Poll( &spLookHttp ) ) {
		if ( spLookHttp.status == 200 && !strncmp( spLookHttp.answer, "ok\t", 3 ) && sp.lookAsking )
			SP_ReadLook( sp.looks[sp.lookAsking], spLookHttp.answer );
		sp.lookAsking = 0;
	}
	if ( sp.lookWanted.empty() || spLookHttp.state == HTTP_BUSY || !session )
		return;
	sp.lookAsking = sp.lookWanted.front();
	sp.lookWanted.erase( sp.lookWanted.begin() );
	{
		std::string body = "{\"session\":";

		CL_Presence_Json( body, session );
		body += va( ",\"item\":%i}", sp.lookAsking );
		if ( !CL_Presence_Post( &spLookHttp, "/v2/space/look", body ) )
			sp.lookAsking = 0;
	}
}

void CL_Space_LookChanged( int item, int version ) {
	sp.looks.erase( item );
	if ( item == sp.ownItem )
		sp.ownLook = version;	// the one we fly: its new look at once (the others' rosters bring it to them)
}

const char *CL_Space_ShipModel( const char *type ) {
	auto it = sp.ships.find( type ? type : "" );

	return it != sp.ships.end() ? it->second.model.c_str() : "";
}

int CL_Space_ShipSkins( const char *type, char skins[][32], int max ) {
	auto it = sp.ships.find( type ? type : "" );
	int n = 0;

	if ( it == sp.ships.end() )
		return 0;
	for ( size_t i = 0; i < it->second.skins.size() && n < max; i++ )
		Q_strncpyz( skins[n++], it->second.skins[i].c_str(), 32 );
	return n;
}

// a Ghoul2 model's textures: its model_default.skin, else its first model_<skin>.skin (a model shipped in
// one skin only, as the StarViper's emerald); 0 if it has none
qhandle_t CL_Space_DefaultSkin( const char *model ) {
	char dir[MAX_QPATH], best[MAX_QPATH] = "";
	char **files;
	int num = 0;

	Q_strncpyz( dir, model, sizeof( dir ) );
	*( strrchr( dir, '/' ) ? strrchr( dir, '/' ) : dir ) = '\0';
	if ( FS_ReadFile( va( "%s/model_default.skin", dir ), NULL ) > 0 )
		return re->RegisterSkin( va( "%s/model_default.skin", dir ) );
	files = FS_ListFiles( dir, ".skin", &num );
	for ( int i = 0; files && i < num; i++ ) {
		if ( !Q_stricmpn( files[i], "model_", 6 ) && ( !best[0] || Q_stricmp( files[i], best ) < 0 ) )
			Q_strncpyz( best, files[i], sizeof( best ) );
	}
	if ( files )
		FS_FreeFileList( files );
	return best[0] ? re->RegisterSkin( va( "%s/%s", dir, best ) ) : 0;
}

// a skin's file: model_<skin>.skin beside the model
static qhandle_t SP_SkinOf( const spShip_t *s, spLook_t *look ) {
	char dir[MAX_QPATH];

	if ( !look || look->skin.empty() || s->model.empty() )
		return s->hSkin;		// its default skin (a Ghoul2 model's), or none
	if ( !look->hSkin ) {
		Q_strncpyz( dir, s->model.c_str(), sizeof( dir ) );
		*( strrchr( dir, '/' ) ? strrchr( dir, '/' ) : dir ) = '\0';
		look->hSkin = re->RegisterSkin( va( "%s/model_%s.skin", dir, look->skin.c_str() ) );
	}
	return look->hSkin;
}

// the colour a paint's strength makes: white (none) to the colour (full)
static void SP_PaintColour( const byte *paint, byte *out ) {
	const float k = paint[3] / 255.0f;

	for ( int i = 0; i < 3; i++ )
		out[i] = (byte)( 255.0f + ( paint[i] - 255.0f ) * k );
	out[3] = 255;
}

// a ship drawn: its hull (a model, or a Ghoul2 one in its look's skin), painted, with its parts and their trim.
// A Ghoul2 hull without its pack: the shuttle in its place
static void SP_AddShip( const spShip_t *s, const spLook_t *constLook, const vec3_t worldPos, const vec3_t angles, const vec3_t cam ) {
	spLook_t *look = (spLook_t *)constLook;
	refEntity_t ent;
	vec3_t rel, axis[3];
	float k;

	if ( !s )
		return;
	if ( !s->g2 && !s->hModel ) {
		auto standIn = sp.ships.find( "shuttle" );

		if ( !s->model.empty() && !sp.standInSaid ) {
			sp.standInSaid = qtrue;
			Com_Printf( S_COLOR_YELLOW "space: %s's model (%s) isn't in your game: a shuttle stands in (JEDI_Vehicles has it)\n",
				s->name.c_str(), s->model.c_str() );
		}
		if ( standIn != sp.ships.end() && &standIn->second != s )
			SP_AddModel( standIn->second.hModel, worldPos, angles, standIn->second.scale, cam );
		return;
	}
	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_MODEL;
	VectorSubtract( worldPos, cam, rel );
	k = SP_Squeeze( rel, ent.origin ) * s->scale;
	VectorCopy( ent.origin, ent.oldorigin );
	AnglesToAxis( angles, axis );
	AxisCopy( axis, ent.axis );
	ent.renderfx = RF_NOSHADOW;
	ent.shaderRGBA[0] = ent.shaderRGBA[1] = ent.shaderRGBA[2] = ent.shaderRGBA[3] = 255;
	ent.radius = s->radius * 2.0f * Q_max( 1.0f, k );
	if ( s->g2 ) {
		// drawn round its middle, not the floor it stands on. Ghoul2's modelScale only tells the renderer how big
		// it is (culling, level of detail): the axes scale it, as any model
		ent.ghoul2 = s->g2;
		VectorSet( ent.modelScale, k, k, k );
		VectorMA( ent.origin, -s->zMid * k, axis[2], ent.origin );
		VectorCopy( ent.origin, ent.oldorigin );
	} else {
		ent.hModel = s->hModel;
	}
	if ( k != 1.0f ) {
		for ( int i = 0; i < 3; i++ )
			VectorScale( ent.axis[i], k, ent.axis[i] );
		ent.nonNormalizedAxes = qtrue;
	}
	ent.customSkin = SP_SkinOf( s, look );
	re->AddRefEntityToScene( &ent );
	// near enough to see: drawn again, lit by the nebula's glow, and round its edges
	{
		qhandle_t fill, rim;

		if ( VectorLength( rel ) < SP_SHELL_RANGE && SLK_Shells( &fill, &rim ) ) {
			refEntity_t shell = ent;

			shell.customSkin = 0;
			shell.customShader = fill;
			shell.renderfx = RF_NOSHADOW | RF_SPACEFILL;
			re->AddRefEntityToScene( &shell );
			shell.customShader = rim;
			shell.renderfx = RF_NOSHADOW | RF_SPACERIM;
			re->AddRefEntityToScene( &shell );
		}
	}
	if ( look && look->paint[3] && sp.hPaint ) {
		refEntity_t paint = ent;

		paint.customShader = sp.hPaint;
		paint.customSkin = 0;
		SP_PaintColour( look->paint, paint.shaderRGBA );
		re->AddRefEntityToScene( &paint );
	}
	// the parts: placed on the hull in its own units, turned with it
	if ( look ) {
		for ( const spPart_t &p : look->parts ) {
			refEntity_t part;
			vec3_t pa[3];

			if ( !p.hModel )
				continue;
			memset( &part, 0, sizeof( part ) );
			part.reType = RT_MODEL;
			part.hModel = p.hModel;
			part.renderfx = RF_NOSHADOW;
			VectorCopy( ent.origin, part.origin );
			for ( int i = 0; i < 3; i++ )
				VectorMA( part.origin, p.org[i] * k, axis[i], part.origin );
			VectorCopy( part.origin, part.oldorigin );
			AnglesToAxis( p.ang, pa );
			for ( int i = 0; i < 3; i++ ) {
				for ( int c = 0; c < 3; c++ )
					part.axis[i][c] = ( pa[i][0] * axis[0][c] + pa[i][1] * axis[1][c] + pa[i][2] * axis[2][c] ) * k * p.scale;
			}
			part.nonNormalizedAxes = qtrue;
			part.shaderRGBA[0] = part.shaderRGBA[1] = part.shaderRGBA[2] = part.shaderRGBA[3] = 255;
			re->AddRefEntityToScene( &part );
			if ( look->trim[3] && sp.hPaint ) {
				part.customShader = sp.hPaint;
				SP_PaintColour( look->trim, part.shaderRGBA );
				re->AddRefEntityToScene( &part );
			}
		}
	}
}

// a point of the sky box's face axis at s, t (-1..1), as the renderer's own sky box has it
static void SP_SkyVec( float s, float t, int axis, float size, vec3_t out ) {
	static const int stToVec[6][3] = { { 3, -1, 2 }, { -3, 1, 2 }, { 1, 3, 2 }, { -1, -3, 2 }, { -2, -1, 3 }, { 2, -1, -3 } };
	const vec3_t b = { s * size, t * size, size };

	for ( int j = 0; j < 3; j++ ) {
		const int k = stToVec[axis][j];

		out[j] = k < 0 ? -b[-k - 1] : b[k - 1];
	}
}

// a box round the camera: a sky shader (all) draws its sky box through it, as a map's sky surfaces
// do; plain faces (the S0 test) are drawn as they are
static void SP_AddBox( const qhandle_t *faces, qhandle_t all ) {
	static const float corners[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };

	for ( int f = 0; f < 6; f++ ) {
		const qhandle_t shader = all ? all : faces[f];
		polyVert_t v[4];

		if ( !shader )
			continue;
		memset( v, 0, sizeof( v ) );
		for ( int c = 0; c < 4; c++ ) {
			SP_SkyVec( corners[c][0], corners[c][1], f, SP_BOX, v[c].xyz );
			v[c].st[0] = ( corners[c][0] + 1.0f ) * 0.5f;
			v[c].st[1] = 1.0f - ( corners[c][1] + 1.0f ) * 0.5f;
			v[c].modulate[0] = v[c].modulate[1] = v[c].modulate[2] = v[c].modulate[3] = 255;
		}
		re->AddPolyToScene( shader, 4, v, 1 );
	}
}

// the camera: behind and above the ship, or in its cockpit
// where our ship is drawn: in the jump's first moments, speeding off ahead of where it is
static void SP_ShipShown( vec3_t out ) {
	const float t = ( cls.realtime - sp.hyperStart ) * 0.001f;

	VectorCopy( sp.pos, out );
	if ( SP_InCinematic() && t < SP_DEPART_MS * 0.001f )
		VectorMA( out, 3550.0f * t * t, sp.axis[0], out );
}

static void SP_Camera( vec3_t org, vec3_t axis[3] ) {
	const float r = sp.ship ? sp.ship->radius : 128.0f;
	vec3_t aim;

	const float zoom = sp.zoom > 0.0f ? sp.zoom : 1.0f;
	const qboolean back = SP_LookBack();
	// at a ship map's helm the outside view is its chase; from its windows (no chase), B shows it from behind
	const qboolean outside = (qboolean)( sp.mode == SP_ABOARD ? sp.chase : !sp.cockpit );

	// building: its own free camera, wherever it's flown to
	if ( !SP_InCinematic() && SB_Camera( org, axis ) )
		return;
	if ( sp.turret && SP_TurretView( org, axis, aim ) )
		return;
	// the jump: out to the side to watch the ship speed off, then behind it in the tunnel
	if ( SP_InCinematic() ) {
		const int t = cls.realtime - sp.hyperStart;
		vec3_t look, ang, ship;

		SP_ShipShown( ship );
		if ( t < SP_DEPART_MS ) {
			const float k = Com_Clamp( 0.0f, 1.0f, t / 600.0f ), b = k * k * ( 3.0f - 2.0f * k );
			vec3_t near, out;

			VectorMA( sp.pos, -r * 3.2f, sp.axis[0], near );
			VectorMA( near, r * 0.9f, sp.axis[2], near );
			VectorMA( sp.pos, -r * 6.0f, sp.axis[0], out );
			VectorMA( out, r * 5.0f, sp.axis[1], out );
			VectorMA( out, r * 2.0f, sp.axis[2], out );
			for ( int i = 0; i < 3; i++ )
				org[i] = near[i] + ( out[i] - near[i] ) * b;
			VectorSubtract( ship, org, look );
		} else {
			VectorMA( sp.pos, -r * 4.0f, sp.axis[0], org );
			VectorMA( org, r * 1.0f, sp.axis[2], org );
			VectorCopy( sp.axis[0], look );
		}
		vectoangles( look, ang );
		AnglesToAxis( ang, axis );
		return;
	}
	// B held: the ship seen from behind, outside (from the cockpit); from behind already, the way back
	if ( back && outside ) {
		vec3_t look, ang;

		VectorMA( sp.pos, r * 3.2f * zoom, sp.axis[0], org );
		VectorMA( org, r * 0.9f, sp.axis[2], org );
		VectorMA( sp.pos, -r * 4.0f, sp.axis[0], look );
		VectorSubtract( look, org, look );
		vectoangles( look, ang );
		ang[ROLL] = -sp.ang[ROLL];
		AnglesToAxis( ang, axis );
		return;
	}
	if ( sp.cockpit && !back ) {
		VectorMA( sp.pos, r * 0.7f, sp.axis[0], org );
		VectorMA( org, r * 0.15f, sp.axis[2], org );
		AxisCopy( sp.axis, axis );
		return;
	}
	VectorMA( sp.pos, -r * 3.2f * zoom, sp.axis[0], org );
	VectorMA( org, r * 0.9f, sp.axis[2], org );
	// looking a little down at the ship
	{
		vec3_t look, ang;

		VectorMA( sp.pos, r * 4.0f, sp.axis[0], look );
		VectorSubtract( look, org, look );
		vectoangles( look, ang );
		ang[ROLL] = sp.ang[ROLL];
		AnglesToAxis( ang, axis );
	}
}

// a far thing (a planet, a star) at the far edge of what's drawn, as big on screen as it really is
static void SP_AddFar( const vec3_t at, float size, qhandle_t shader, const vec3_t cam, const byte *rgba ) {
	refEntity_t ent;
	vec3_t rel;
	const float d = Q_max( 1.0f, Distance( at, cam ) );

	if ( !shader || size <= 0.0f )
		return;
	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_SPRITE;
	VectorSubtract( at, cam, rel );
	VectorNormalize( rel );
	VectorScale( rel, SP_FAR, ent.origin );
	// nearer than its own size (inside it): as big as the view
	ent.radius = Q_min( size * SP_FAR / d, SP_FAR * 2.0f );
	ent.customShader = shader;
	for ( int i = 0; i < 4; i++ )
		ent.shaderRGBA[i] = rgba[i];
	re->AddRefEntityToScene( &ent );
}

// the far things round the camera: the sector's sky, its stars (a glow round each), its planets
static void SP_AddBackground( const vec3_t cam ) {
	if ( !sp.sector )
		return;
	SP_AddBox( NULL, sp.sector->hSky );
	{
		// its nebula over the stars (made a face a frame: not there for the first few)
		const qhandle_t *nebula = SLK_Nebula( sp.sector );

		if ( nebula )
			SP_AddBox( nebula, 0 );
	}
	SLK_AddFineStars( sp.sector, cam );
	SPP_AddStars( sp.sector, cam );		// the planets are passes of their own (SPP_RenderPlanets)
}

// a line between two points, squeezed like everything else
static void SP_AddLine( const vec3_t a, const vec3_t b, const vec3_t cam, float width, qhandle_t shader, const byte *rgba ) {
	refEntity_t ent;
	vec3_t ra, rb;
	float k;

	if ( !shader )
		return;
	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_LINE;
	VectorSubtract( a, cam, ra );
	VectorSubtract( b, cam, rb );
	k = SP_Squeeze( ra, ent.origin );
	SP_Squeeze( rb, ent.oldorigin );
	ent.radius = width * k;
	ent.customShader = shader;
	ent.renderfx = RF_NOSHADOW;
	for ( int i = 0; i < 4; i++ )
		ent.shaderRGBA[i] = rgba[i];
	re->AddRefEntityToScene( &ent );
}

static void SP_AddSprite( const vec3_t at, const vec3_t cam, float radius, qhandle_t shader, const byte *rgba ) {
	refEntity_t ent;
	vec3_t rel;

	if ( !shader )
		return;
	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_SPRITE;
	VectorSubtract( at, cam, rel );
	ent.radius = radius * SP_Squeeze( rel, ent.origin );
	ent.customShader = shader;
	ent.renderfx = RF_NOSHADOW;
	for ( int i = 0; i < 4; i++ )
		ent.shaderRGBA[i] = rgba[i];
	re->AddRefEntityToScene( &ent );
}

// a sprite turned, its animation (a fireball's) started at shaderTime
static void SP_AddSpriteEx( const vec3_t at, const vec3_t cam, float radius, qhandle_t shader, const byte *rgba, float rotation, float shaderTime ) {
	refEntity_t ent;
	vec3_t rel;

	if ( !shader )
		return;
	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_SPRITE;
	VectorSubtract( at, cam, rel );
	ent.radius = radius * SP_Squeeze( rel, ent.origin );
	ent.customShader = shader;
	ent.renderfx = RF_NOSHADOW;
	ent.rotation = rotation;
	ent.shaderTime = shaderTime;
	for ( int i = 0; i < 4; i++ )
		ent.shaderRGBA[i] = rgba[i];
	re->AddRefEntityToScene( &ent );
}

// a soft glow round something bright, its colour scaled by k (cl_spaceGlow)
static void SP_AddHalo( const vec3_t at, const vec3_t cam, float radius, const byte *rgb, float k ) {
	const qhandle_t halo = SLK_Halo();
	byte rgba[4];

	if ( !halo || k <= 0.01f )
		return;
	for ( int i = 0; i < 3; i++ )
		rgba[i] = (byte)Com_Clampi( 0, 255, (int)( rgb[i] * k ) );
	rgba[3] = 255;
	SP_AddSprite( at, cam, radius, halo, rgba );
}

// smoke, fire, fireballs and sparks: moved on, grown, faded; those done forgotten
static void SP_AddPuffs( const vec3_t cam ) {
	for ( auto it = sp.puffs.begin(); it != sp.puffs.end(); ) {
		const spPuff_t &p = *it;
		const int age = cls.realtime - p.born;
		float k, size;
		vec3_t at;
		byte rgba[4];

		if ( age >= p.life ) {
			it = sp.puffs.erase( it );
			continue;
		}
		++it;
		if ( age < 0 )
			continue;		// not yet
		k = age / (float)p.life;
		VectorMA( p.pos, age * 0.001f, p.vel, at );
		size = p.size0 + ( p.size1 - p.size0 ) * k;
		if ( p.shader == sp.hSmoke ) {
			// smoke thickens a moment, then thins away
			const float a = p.rgba[3] * Q_min( 1.0f, k * 5.0f ) * ( 1.0f - k * k );

			memcpy( rgba, p.rgba, 4 );
			rgba[3] = (byte)a;
		} else if ( p.shader == sp.hExplosion[0] || p.shader == sp.hExplosion[1] || p.shader == sp.hExplosion[2] ) {
			memcpy( rgba, p.rgba, 4 );	// the fireball's own animation fades it
		} else {
			// additive: fading is darkening
			const float f = 1.0f - k;

			for ( int i = 0; i < 3; i++ )
				rgba[i] = (byte)( p.rgba[i] * f );
			rgba[3] = (byte)( p.rgba[3] * f );
		}
		if ( p.line ) {
			vec3_t tail;

			VectorMA( at, -0.04f, p.vel, tail );
			SP_AddLine( at, tail, cam, size, p.shader, rgba );
		} else {
			SP_AddSpriteEx( at, cam, size, p.shader, rgba, p.rotation + k * 40.0f, p.shaderTime );
		}
	}
}

// a ship's engine: a glow at its stern and a jet behind it, bigger and whiter the faster it goes
// a dynamic light lighting the models near it (squeezed as they are); a few a frame
#define SP_MAX_LIGHTS	24
static void SP_AddLight( const vec3_t at, const vec3_t cam, float radius, float r, float g, float b ) {
	vec3_t rel, org;
	float k;

	if ( sp.lightsAdded >= SP_MAX_LIGHTS || radius <= 0.0f )
		return;
	VectorSubtract( at, cam, rel );
	if ( VectorLength( rel ) > 12000.0f )
		return;		// too far to light anything we'd see
	k = SP_Squeeze( rel, org );
	re->AddLightToScene( org, radius * k, r, g, b );
	sp.lightsAdded++;
}

// the bolts in flight and the blasts and hits still bright: light on the hulls near them
static void SP_AddBoltLights( const vec3_t cam ) {
	for ( const spFlash_t &f : sp.flashes ) {
		const float age = ( cls.realtime - f.born ) * 0.001f, life = f.blast ? 1.2f : 0.35f;

		if ( age >= 0.0f && age < life )
			SP_AddLight( f.pos, cam, ( f.blast ? 1200.0f : 400.0f ) * ( 1.0f - age / life ), 1.0f, 0.6f, 0.25f );
	}
	for ( const spBolt_t &b : sp.bolts ) {
		if ( b.kind == SPW_ION )
			SP_AddLight( b.pos, cam, 250.0f, 0.35f, 0.55f, 1.0f );
		else if ( b.kind == SPW_TORPEDO || b.kind == SPW_MISSILE )
			SP_AddLight( b.pos, cam, b.kind == SPW_TORPEDO ? 450.0f : 300.0f, 1.0f, 0.6f, 0.3f );
		else
			SP_AddLight( b.pos, cam, 250.0f, 1.0f, 0.3f, 0.25f );
	}
}

static void SP_AddEngine( const vec3_t pos, const vec3_t ang, const spShip_t *ship, const spLook_t *look, float k, const vec3_t cam ) {
	vec3_t axis[3], back, stern, tail;
	const qboolean boost = (qboolean)( k > 1.02f );
	const float g = Com_Clamp( 0.0f, 1.0f, k );
	const byte glow[4] = { 255, (byte)( boost ? 220 : 150 + 60 * g ), (byte)( boost ? 200 : 90 + 60 * g ), 255 };
	const byte jet[4] = { (byte)( 120 + 100 * g ), (byte)( 70 + 80 * g ), (byte)( 40 + 60 * g ), 255 };
	float size = ship ? ship->radius : 0.0f, spread = 0.0f;

	// only where its owner placed one (Looks): a glow guessed at the stern looked wrong on most hulls
	if ( !ship || ship->radius <= 0.0f || !look || !look->hasEngine )
		return;
	AnglesToAxis( ang, axis );
	{
		// on the hull in its model's units, its jet aimed from straight back
		vec3_t dirAng, local;

		VectorCopy( pos, stern );
		if ( ship->g2 )
			VectorMA( stern, -ship->zMid * ship->scale, axis[2], stern );
		for ( int i = 0; i < 3; i++ )
			VectorMA( stern, look->engineOrg[i] * ship->scale, axis[i], stern );
		VectorSet( dirAng, look->enginePitch, 180.0f + look->engineYaw, 0.0f );
		AngleVectors( dirAng, local, NULL, NULL );
		for ( int c = 0; c < 3; c++ )
			back[c] = local[0] * axis[0][c] + local[1] * axis[1][c] + local[2] * axis[2][c];
		size = ship->radius * look->engineSize;
		spread = look->engineSpread * ship->scale;
	}
	// its glow lights the hull round it
	SP_AddLight( stern, cam, 150.0f + 200.0f * g, glow[0] / 255.0f, glow[1] / 255.0f, glow[2] / 255.0f );
	// one glow, or two side by side
	for ( int n = 0; n < ( spread > 0.0f ? 2 : 1 ); n++ ) {
		vec3_t at;

		VectorMA( stern, spread > 0.0f ? ( n ? 0.5f : -0.5f ) * spread : 0.0f, axis[1], at );
		SP_AddSprite( at, cam, size * ( 0.18f + 0.22f * g + ( boost ? 0.12f : 0.0f ) ) * ( spread > 0.0f ? 0.7f : 1.0f ), sp.hEngine, glow );
		SP_AddHalo( at, cam, size * ( 0.55f + 0.6f * g + ( boost ? 0.35f : 0.0f ) ) * ( spread > 0.0f ? 0.7f : 1.0f ), glow, 0.18f + 0.22f * g );
		if ( g > 0.05f ) {
			VectorMA( at, size * ( 0.4f + 1.4f * g + ( boost ? 0.8f : 0.0f ) ), back, tail );
			SP_AddLine( at, tail, cam, size * ( 0.12f + 0.1f * g ) * ( spread > 0.0f ? 0.7f : 1.0f ), sp.hEngine, jet );
		}
	}
}

// specks of dust round the camera, streaking past as we fly: what shows we move, out here
static void SP_AddDust( const vec3_t cam ) {
	vec3_t vel, dir;
	float speed, top;

	if ( !SP_Piloting() || sp.jumpAt || !sp.ship || SP_InCinematic() )
		return;
	VectorCopy( sp.vel, vel );
	speed = VectorNormalize2( vel, dir );
	top = Q_max( 1.0f, sp.ship->maxSpeed );
	if ( !sp.dustSet ) {
		for ( int i = 0; i < SP_DUST; i++ )
			for ( int k = 0; k < 3; k++ )
				sp.dust[i][k] = cam[k] + SP_Rand() * SP_DUST_BOX;
		sp.dustSet = qtrue;
	}
	for ( int i = 0; i < SP_DUST; i++ ) {
		float *p = sp.dust[i];
		vec3_t rel, tail;
		float d, a;
		byte rgba[4];

		// kept in the box round the camera: one that falls out of a side comes back in the other
		for ( int k = 0; k < 3; k++ ) {
			while ( p[k] - cam[k] > SP_DUST_BOX )
				p[k] -= 2.0f * SP_DUST_BOX;
			while ( p[k] - cam[k] < -SP_DUST_BOX )
				p[k] += 2.0f * SP_DUST_BOX;
		}
		VectorSubtract( p, cam, rel );
		d = VectorLength( rel ) / SP_DUST_BOX;
		if ( d > 1.0f || d < 0.04f )
			continue;
		a = ( 40.0f + 215.0f * Com_Clamp( 0.0f, 1.0f, speed / top ) ) * ( 1.0f - d * d );
		rgba[0] = rgba[1] = (byte)( a * 0.85f );
		rgba[2] = rgba[3] = (byte)a;
		VectorMA( p, -Com_Clamp( 4.0f, 320.0f, speed * 0.16f ), dir, tail );
		SP_AddLine( p, tail, cam, 2.6f, sp.hSpark, rgba );
	}
}

// the engines heard, as the cgame hands the mixer its looping sounds: ours, louder with the throttle;
// the nearest others', from where they are round us (space carries no sound: this is for the game's sake)
void CL_Space_Sounds( const vec3_t head, const matrix3_t axis ) {
	struct near_t { float d; vec3_t rel; sfxHandle_t sfx; };
	std::vector<near_t> near;

	if ( ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD ) || sp.jumpAt )
		return;
	if ( SP_Piloting() && sp.ship && sp.ship->sEngine ) {
		const float k = sp.ship->maxSpeed > 0 ? Com_Clamp( 0.0f, 1.5f, sp.speed / sp.ship->maxSpeed ) : 0.0f;

		S_AddAmbientLoopingSound( head, (unsigned char)Q_min( 255.0f, 70.0f + 130.0f * k ), sp.ship->sEngine );
	}
	for ( auto &it : sp.others ) {
		auto ship = sp.ships.find( it.second.ship.empty() ? "shuttle" : it.second.ship );
		near_t n;

		if ( it.first == sp.id || ship == sp.ships.end() || !ship->second.sEngine )
			continue;
		VectorSubtract( it.second.st[it.second.head].pos, sp.camPos, n.rel );
		n.d = VectorLength( n.rel );
		n.sfx = ship->second.sEngine;
		if ( n.d < 3000.0f )
			near.push_back( n );
	}
	std::sort( near.begin(), near.end(), []( const near_t &a, const near_t &b ) { return a.d < b.d; } );
	for ( size_t i = 0; i < near.size() && i < 4; i++ ) {
		// round the ear as it's round the camera: ahead, to the side, above
		const float f = DotProduct( near[i].rel, sp.camAxis[0] ), l = DotProduct( near[i].rel, sp.camAxis[1] ), u = DotProduct( near[i].rel, sp.camAxis[2] );
		vec3_t at;

		VectorMA( head, f * 0.15f, axis[0], at );
		VectorMA( at, l * 0.15f, axis[1], at );
		VectorMA( at, u * 0.15f, axis[2], at );
		S_AddAmbientLoopingSound( at, (unsigned char)( 200.0f * ( 1.0f - near[i].d / 3000.0f ) ), near[i].sfx );
	}
}

// the way the ship we're on points (ours, or a map's as C1B3R says)
static qboolean SP_ShipForward( vec3_t fwd ) {
	if ( SP_Piloting() ) {
		VectorCopy( sp.axis[0], fwd );
		return qtrue;
	}
	{
		auto it = sp.others.find( sp.id );
		vec3_t pos, ang;

		if ( it == sp.others.end() || !SP_OtherAt( it->second, pos, ang ) )
			return qfalse;
		AngleVectors( ang, fwd, NULL, NULL );
	}
	return qtrue;
}

// hyperspace's vortex: glowing strands spiralling round the way ahead and streaming past, blue and
// white, brighter as the tunnel opens (the saber glow the streaks use: it takes their colours)
static void SP_AddStrands( const vec3_t cam, const vec3_t fwd, const vec3_t right, const vec3_t up ) {
	const float t = ( cls.realtime - sp.hyperStart - SP_DEPART_MS ) * 0.001f;
	const float open = Com_Clamp( 0.0f, 1.0f, t / 0.4f );
	const int strands = 72, steps = 14;

	if ( t < 0.0f )
		return;
	for ( int i = 0; i < strands; i++ ) {
		// each its own place round the tunnel, its own depth (some nearer the middle), its own shade
		const float base = i * ( 2.0f * M_PI / strands ), r = 260.0f + ( ( i * 37 ) % 7 ) * 28.0f;
		const float shade = 0.45f + 0.55f * ( ( i * 53 ) % 11 ) / 10.0f;
		vec3_t prev;

		for ( int k = 0; k <= steps; k++ ) {
			const float z = -150.0f + k * 110.0f;
			// the twist along the tunnel and in time: a vortex turning as we go down it
			const float a = base + z * 0.0016f + t * 2.2f;
			const float wob = 1.0f + 0.06f * sinf( t * 3.0f + i + z * 0.004f );
			vec3_t p;

			for ( int c = 0; c < 3; c++ )
				p[c] = cam[c] + fwd[c] * z + ( right[c] * cosf( a ) + up[c] * sinf( a ) ) * r * wob;
			if ( k ) {
				// pulses of light running down each strand toward us
				const float pulse = 0.55f + 0.45f * sinf( z * 0.012f + t * 14.0f + i * 1.7f );
				// kept low: the strands overlap, and added up they'd go white
				// faded out near the camera: there a strand is a thick bright bar across the view
				const float b = 0.75f * open * shade * pulse * Com_Clamp( 0.0f, 1.0f, ( z - 250.0f ) / 500.0f );
				const byte rgba[4] = { (byte)( 50 * b ), (byte)( 110 * b ), (byte)( 255 * b ), 255 };

				SP_AddLine( prev, p, cam, 9.0f + 6.0f * shade, sp.hHyper, rgba );
			}
			VectorCopy( p, prev );
		}
	}
}

// hyperspace's tunnel: w_ship's swirling hyperspace (textures/mantell/hyper01) on the walls of a tube
// round the way ahead, its two layers scrolling past; without w_ship.pk3, glowing strands instead
static void SP_AddTunnel( const vec3_t cam, const vec3_t fwd, const vec3_t right, const vec3_t up ) {
	const float t = ( cls.realtime - sp.hyperStart - SP_DEPART_MS ) * 0.001f;
	// few, big quads: OpenGL takes 600 polygons a frame, shared with everything else drawn
	const int rings = 12, segs = 12;
	polyVert_t v[4];

	if ( t < 0.0f )
		return;
	if ( !sp.hTunnel ) {
		SP_AddStrands( cam, fwd, right, up );
		return;
	}
	for ( int j = 0; j < rings - 1; j++ ) {
		// deeper the farther, narrowing to a point far ahead: a vortex, not a pipe
		// (the far end inside the renderer's far clip, 2048 with no world drawn)
		const float z0 = -250.0f + j * 165.0f, z1 = z0 + 165.0f;
		const float n0 = 1.0f - 0.8f * j / ( rings - 1.0f ), n1 = 1.0f - 0.8f * ( j + 1 ) / ( rings - 1.0f );
		const float r0 = ( 380.0f + 40.0f * sinf( t * 2.3f + j * 0.7f ) ) * n0, r1 = ( 380.0f + 40.0f * sinf( t * 2.3f + ( j + 1 ) * 0.7f ) ) * n1;

		for ( int m = 0; m < segs; m++ ) {
			// the tube turns as we go down it
			const float a0 = m * ( 2.0f * M_PI / segs ) + t * 0.8f, a1 = ( m + 1 ) * ( 2.0f * M_PI / segs ) + t * 0.8f;
			const float zs[4] = { z0, z0, z1, z1 }, rs[4] = { r0, r0, r1, r1 }, as[4] = { a0, a1, a1, a0 };

			for ( int k = 0; k < 4; k++ ) {
				// round the camera's own place (the scene is drawn from the origin)
				for ( int c = 0; c < 3; c++ )
					v[k].xyz[c] = fwd[c] * zs[k] + ( right[c] * cosf( as[k] ) + up[c] * sinf( as[k] ) ) * rs[k];
				// the texture's long way along the tube, running toward us
				v[k].st[0] = zs[k] / 700.0f - t * 1.6f;
				v[k].st[1] = ( as[k] - t * 0.8f ) / ( 2.0f * M_PI ) * 2.0f;
				v[k].modulate[0] = v[k].modulate[1] = v[k].modulate[2] = v[k].modulate[3] = 255;
			}
			re->AddPolyToScene( sp.hTunnel, 4, v, 1 );
		}
	}
	// its far end closed: the same swirl on a disc turning where the tube narrows, rather than black
	{
		const float z = -250.0f + ( rings - 1 ) * 165.0f;
		static const byte full[4] = { 255, 255, 255, 255 };
		refEntity_t ent;

		memset( &ent, 0, sizeof( ent ) );
		ent.reType = RT_SPRITE;
		VectorScale( fwd, z, ent.origin );
		ent.radius = 260.0f;
		ent.rotation = t * 60.0f;
		ent.customShader = sp.hTunnel;
		ent.renderfx = RF_NOSHADOW;
		for ( int k = 0; k < 4; k++ )
			ent.shaderRGBA[k] = full[k];
		re->AddRefEntityToScene( &ent );
	}
}

// hyperspace's streaks past the camera, and its tunnel
static void SP_AddGalaxy( const vec3_t cam ) {
	vec3_t fwd, right, up;

	if ( !sp.hyperStart || cls.realtime >= sp.hyperEnd || !SP_ShipForward( fwd ) )
		return;
	PerpendicularVector( right, fwd );
	CrossProduct( fwd, right, up );
	SP_AddTunnel( cam, fwd, right, up );
	{
		const float t = ( cls.realtime - sp.hyperStart ) * 0.001f;
		const float fade = Com_Clamp( 0.0f, 1.0f, ( sp.hyperEnd - cls.realtime ) / 300.0f );
		const float len = Q_min( 1500.0f, 100.0f + t * 2500.0f );
		// inside the vortex the streaks give way to it
		const float inside = Com_Clamp( 0.0f, 1.0f, ( cls.realtime - sp.hyperStart - SP_DEPART_MS ) / 500.0f );
		const byte c = (byte)( 255 * fade * ( 1.0f - inside ) ), rgba[4] = { c, c, c, c };

		if ( !c )
			return;

		for ( int i = 0; i < 160; i++ ) {
			const float a = i * 2.39996f, r = 90.0f + ( ( i * 53 ) % 520 );
			// ahead of us, coming nearer: the near end (head) from 2600 ahead to 400 behind, the rest farther on
			const float ahead = 2600.0f - fmodf( i * 173.0f + t * 5000.0f, 3000.0f );
			vec3_t head, tail;

			VectorMA( cam, ahead, fwd, head );
			VectorMA( head, cosf( a ) * r, right, head );
			VectorMA( head, sinf( a ) * r, up, head );
			VectorMA( head, len, fwd, tail );
			// they come at us: the head's the nearer end
			SP_AddLine( tail, head, cam, 2.5f, sp.hHyper, rgba );
		}
	}
}

// the bolts in flight, hits' flashes, ships blown up
static void SP_AddCombat( const vec3_t cam ) {
	static const byte boltCore[4] = { 255, 255, 255, 255 }, boltGlow[4] = { 255, 60, 40, 255 }, ionGlow[4] = { 90, 160, 255, 255 };
	static const byte torpedoHead[4] = { 255, 220, 170, 255 }, torpedoTrail[4] = { 255, 140, 60, 200 };
	static const byte missileHead[4] = { 255, 245, 220, 255 }, missileTrail[4] = { 200, 190, 180, 150 };

	for ( const spBolt_t &b : sp.bolts ) {
		const float t = ( cls.realtime - b.born ) * 0.001f;
		vec3_t tail;

		switch ( b.kind ) {
		case SPW_TORPEDO: case SPW_MISSILE: {
			// a glowing head and a long trail behind it, flickering a little
			const qboolean torpedo = (qboolean)( b.kind == SPW_TORPEDO );
			const float flicker = 0.85f + 0.15f * sinf( cls.realtime * 0.05f + b.born );

			VectorMA( b.pos, -Q_min( torpedo ? 520.0f : 380.0f, b.speed * t ), b.dir, tail );
			SP_AddLine( b.pos, tail, cam, torpedo ? 18.0f : 10.0f, sp.hBoltGlow, torpedo ? torpedoTrail : missileTrail );
			SP_AddSprite( b.pos, cam, ( torpedo ? 70.0f : 38.0f ) * flicker, sp.hFlash, torpedo ? torpedoHead : missileHead );
			SP_AddSprite( b.pos, cam, ( torpedo ? 26.0f : 14.0f ) * flicker, sp.hFlash, boltCore );
			SP_AddHalo( b.pos, cam, ( torpedo ? 240.0f : 130.0f ) * flicker, torpedo ? torpedoHead : missileHead, 0.35f );
			break;
		}
		case SPW_ION:
			VectorMA( b.pos, -Q_min( 260.0f, b.speed * t ), b.dir, tail );
			SP_AddLine( b.pos, tail, cam, 14.0f, sp.hIonGlow, ionGlow );
			SP_AddLine( b.pos, tail, cam, 4.0f, sp.hIonCore, boltCore );
			SP_AddHalo( b.pos, cam, 110.0f, ionGlow, 0.55f );
			break;
		default:
			VectorMA( b.pos, -Q_min( 220.0f, b.speed * t ), b.dir, tail );
			SP_AddLine( b.pos, tail, cam, 10.0f, sp.hBoltGlow, boltGlow );
			SP_AddLine( b.pos, tail, cam, 3.0f, sp.hBoltCore, boltCore );
			SP_AddHalo( b.pos, cam, 90.0f, boltGlow, 0.55f );
			break;
		}
	}
	SP_AddPuffs( cam );
	SP_AddDust( cam );
	for ( const spFlash_t &f : sp.flashes ) {
		const float life = f.blast ? SP_BLAST_MS : SP_FLASH_MS;
		const float k = Com_Clamp( 0.0f, 1.0f, ( cls.realtime - f.born ) / life );
		const byte a = (byte)( 255 * ( 1.0f - k ) );
		const qboolean ion = (qboolean)( !f.blast && f.kind == SPW_ION ), heavy = (qboolean)( !f.blast && ( f.kind == SPW_TORPEDO || f.kind == SPW_MISSILE ) );
		const byte rgba[4] = { ion ? (byte)( a * 0.4f ) : a, (byte)( a * ( ion ? 0.7f : f.blast ? 0.6f : 0.85f ) ), ion ? a : (byte)( a * 0.3f ), a };

		// an ion hit crackles blue round where it struck; a torpedo's or missile's burst is big
		SP_AddSprite( f.pos, cam, f.blast ? 150.0f + 650.0f * k : heavy ? 120.0f + 320.0f * k : ion ? 90.0f + 140.0f * k : 60.0f + 60.0f * k,
			ion ? sp.hIonGlow : sp.hFlash, rgba );
		if ( f.blast )
			SP_AddSprite( f.pos, cam, 80.0f + 300.0f * k, sp.hFlash, rgba );
		// and its light spilling round it
		SP_AddHalo( f.pos, cam, f.blast ? 600.0f + 900.0f * k : heavy ? 360.0f + 400.0f * k : 160.0f + 120.0f * k, rgba, 0.45f );
	}
}

// the sector's stations, asteroids and debris, and the nearest of its fields' rocks (turning slowly)
#define SP_ROCKS_DRAWN	250
#define SP_ROCKS_RANGE	25000.0f

static void SP_AddThings( const vec3_t cam ) {
	std::vector<std::pair<float, std::pair<const spThing_t *, const spRock_t *> > > near;

	if ( !sp.sector )
		return;
	for ( const spThing_t &t : sp.sector->things ) {
		if ( t.kind == SPT_ASTEROID || t.kind == SPT_DEBRIS || t.kind == SPT_STATION ) {
			SPB_AddThingModel( t, t.pos, t.ang, t.scale, cam, 255 );
		} else if ( t.kind == SPT_FIELD && Distance( cam, t.pos ) - t.bound < SP_ROCKS_RANGE ) {
			for ( const spRock_t &r : t.rocks ) {
				const float d = Distance( cam, r.pos );

				if ( d < SP_ROCKS_RANGE )
					near.push_back( std::make_pair( d, std::make_pair( &t, &r ) ) );
			}
		}
	}
	if ( near.size() > SP_ROCKS_DRAWN ) {
		std::nth_element( near.begin(), near.begin() + SP_ROCKS_DRAWN, near.end(),
			[]( const std::pair<float, std::pair<const spThing_t *, const spRock_t *> > &a,
				const std::pair<float, std::pair<const spThing_t *, const spRock_t *> > &b ) { return a.first < b.first; } );
		near.resize( SP_ROCKS_DRAWN );
	}
	for ( auto &n : near ) {
		const spThing_t &t = *n.second.first;
		const spRock_t &r = *n.second.second;
		const float secs = cls.realtime * 0.001f;
		vec3_t ang;

		if ( r.model >= (int)t.hRocks.size() )
			continue;
		VectorScale( r.spin, secs, ang );
		SP_AddModel( t.hRocks[r.model], r.pos, ang, r.scale, cam );
	}
}

// the station and the ships round the camera; skip: a ship not drawn (the one we're aboard)
static void SP_AddObjects( const vec3_t cam, int skip ) {
	// in hyperspace's tunnel nothing of either sector shows: only the tunnel and our ship
	if ( SP_InCinematic() && cls.realtime - sp.hyperStart >= SP_DEPART_MS ) {
		SP_AddGalaxy( cam );
		SP_AddPuffs( cam );
		return;
	}
	SP_AddThings( cam );
	SLK_AddClouds( sp.sector, cam );
	SLK_AddDust( sp.sector, cam );
	CL_SpaceLife_AddScene( cam );
	if ( SP_Piloting() )
		SB_AddScene( cam );
	for ( auto &it : sp.others ) {
		const spOther_t &o = it.second;
		auto ship = sp.ships.find( o.ship.empty() ? "shuttle" : o.ship );
		vec3_t pos, ang;

		if ( it.first == skip || ship == sp.ships.end() || !SP_OtherAt( o, pos, ang ) )
			continue;
		SP_AddShip( &ship->second, SP_LookFor( o.item, o.look ), pos, ang, cam );
		{
			const spState_t &st = o.st[o.head];
			const float speed = VectorLength( st.vel );

			SP_AddEngine( pos, ang, &ship->second, SP_LookFor( o.item, o.look ), ship->second.maxSpeed > 0 ? speed / ship->second.maxSpeed : 0.0f, cam );
			SP_Smoke( &sp.smokeNext[it.first], pos, st.vel, ship->second.radius, o.hull );
			// passing near and fast: its fly-by heard
			if ( ship->second.sFlyby && it.first != sp.id && cls.realtime - sp.flybyAt[it.first] > 3000 ) {
				vec3_t rel;

				VectorSubtract( st.vel, sp.vel, rel );
				if ( Distance( pos, cam ) < 700.0f + ship->second.radius && VectorLength( rel ) > 500.0f ) {
					sp.flybyAt[it.first] = cls.realtime;
					S_StartLocalSound( ship->second.sFlyby, CHAN_AUTO );
				}
			}
		}
	}
	SP_AddCombat( cam );
	SP_AddGalaxy( cam );
}

qboolean CL_Space_RenderScene( const refdef_t *fd ) {
	refdef_t view;
	vec3_t cam;

	if ( !SP_ViewOurs() )
		return qfalse;
	// the cgame's other scenes (its HUD's heads, a skybox's view) aren't drawn while flying
	if ( fd->rdflags & ( RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL ) )
		return qtrue;

	sp.fovX = fd->fov_x;
	sp.fovY = fd->fov_y;
	view = *fd;
	view.rdflags = RDF_NOWORLDMODEL;
	memset( view.areamask, 0, sizeof( view.areamask ) );
	SP_Camera( cam, view.viewaxis );
	// a torpedo or missile hit us: the view shakes, less and less
	if ( cls.realtime < sp.shakeUntil ) {
		const float k = ( sp.shakeUntil - cls.realtime ) / 700.0f;

		for ( int i = 0; i < 3; i++ )
			cam[i] += SP_Rand() * 30.0f * k;
	}
	VectorClear( view.vieworg );
	VectorCopy( cam, sp.camPos );
	AxisCopy( view.viewaxis, sp.camAxis );
	sp.viewTime = fd->time;
	sp.viewAt = cls.realtime;

	// first the sky and the planet, as far as anything can be; then the station and the ships, over it
	re->ClearScene();
	// in the tunnel nothing of either sector shows behind it: black (with no world drawn nothing else
	// clears the screen, and every frame would pile on the last)
	if ( !( SP_InCinematic() && cls.realtime - sp.hyperStart >= SP_DEPART_MS ) ) {
		SP_AddBackground( cam );
	} else {
		static const byte black[4] = { 0, 0, 0, 255 };
		vec3_t far;

		VectorMA( cam, SP_FAR * 0.95f, view.viewaxis[0], far );
		SP_AddSprite( far, cam, SP_FAR * 3.0f, cls.whiteShader, black );
	}
	re->RenderScene( &view );
	if ( !( SP_InCinematic() && cls.realtime - sp.hyperStart >= SP_DEPART_MS ) ) {
		vec3_t ghostPos;
		spThing_t *ghost = SP_Piloting() ? SB_GhostPlanet( ghostPos ) : NULL;

		SPP_RenderPlanets( sp.sector, cam, &view, ghost, ghostPos, qfalse );
	}
	re->ClearScene();
	sp.lightsAdded = 0;
	SP_AddObjects( cam, -1 );
	if ( SP_Piloting() && ( sp.mode == SP_ABOARD || !sp.cockpit || SP_LookBack() || SP_InCinematic() ) && sp.ship ) {
		vec3_t shown;

		SP_ShipShown( shown );
		SP_AddShip( sp.ship, SP_LookFor( sp.ownItem, sp.ownLook ), shown, sp.ang, cam );
		SP_AddEngine( shown, sp.ang, sp.ship, SP_LookFor( sp.ownItem, sp.ownLook ), SP_InCinematic() ? 1.5f : sp.ship->maxSpeed > 0 ? sp.speed / sp.ship->maxSpeed : 0.0f, cam );
	}
	// our own ship's smoke, seen from behind or from the cockpit (it streams past)
	if ( sp.ship && SP_Piloting() )
		SP_Smoke( &sp.ownSmokeNext, sp.pos, sp.vel, sp.ship->radius, sp.hull );
	// the ships, the station and the rocks lit by the sector's sun (and the bolts, blasts and engines near them)
	SP_AddBoltLights( cam );
	SLK_Light( sp.sector, cam );
	re->RenderScene( &view );
	SLK_LightOff();
	return qtrue;
}

/*
===============================================================================

The HUD

===============================================================================
*/

static void SP_Bar( float x, float y, float w, float h, float frac, const float *color ) {
	static const vec4_t back = { 0.0f, 0.0f, 0.0f, 0.55f };

	SCR_FillRect( x, y, w, h, back );
	SCR_FillRect( x + 1, y + 1, ( w - 2 ) * Com_Clamp( 0.0f, 1.0f, frac ), h - 2, color );
}

// an NPC's colour (aggressive coral, passive yellow, traffic grey-blue), a wingmate's gold, or NULL for another player's ship
static const float *SP_NpcColor( const spOther_t &o ) {
	static const vec4_t hostile = { 1.0f, 0.48f, 0.39f, 1.0f }, passive = { 1.0f, 0.84f, 0.42f, 1.0f };
	static const vec4_t traffic = { 0.62f, 0.72f, 0.84f, 0.9f }, wing = { 1.0f, 0.72f, 0.2f, 1.0f };

	if ( !o.kind && o.wingmate )
		return wing;
	return o.kind == 3 ? traffic : o.kind == 2 ? hostile : o.kind == 1 ? passive : NULL;
}

static const char *SP_OtherName( const spOther_t &o ) {
	const char *name = o.name.empty() ? "A ship" : o.name.c_str();

	return o.kind == 3 ? va( "%s (traffic)", name ) : o.kind ? va( "%s (NPC)", name ) : name;
}

// the weapons' bar: cyan when cool, orange as it runs low, OVERHEATED blinking at none
static void SP_HeatBar( float x, float y, float w, float h, qboolean label ) {
	static const vec4_t red = { 1.0f, 0.3f, 0.25f, 0.95f }, dim = { 0.7f, 0.8f, 0.9f, 0.85f };
	vec4_t color = { 0.3f + 0.7f * ( 1.0f - sp.heat ), 0.85f - 0.3f * ( 1.0f - sp.heat ), 1.0f - 0.85f * ( 1.0f - sp.heat ), 0.9f };

	if ( sp.heat < 0.0f )
		return;
	if ( sp.overheated )
		VectorCopy4( red, color );
	if ( label )
		WG_TypedText( x - 40, y - 2, 60, "Weapons", dim, cls.menuFont, 0.5f, qfalse, qtrue );
	SP_Bar( x, y, w, h, sp.heat, color );
	// under the crosshair, where the eyes are while firing
	if ( sp.overheated && ( cls.realtime / 300 ) & 1 )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 24, SCREEN_WIDTH, "OVERHEATED", red, cls.menuFont, 0.7f, qtrue, qtrue );
}

// a line on the 2D screen, as dots
static void SP_Line2D( float x0, float y0, float x1, float y1, float w, const float *color ) {
	const float len = sqrtf( ( x1 - x0 ) * ( x1 - x0 ) + ( y1 - y0 ) * ( y1 - y0 ) );
	const int steps = Q_max( 1, (int)( len / 0.75f ) );

	for ( int i = 0; i <= steps; i++ ) {
		const float k = i / (float)steps;

		SCR_FillRect( x0 + ( x1 - x0 ) * k - w * 0.5f, y0 + ( y1 - y0 ) * k - w * 0.5f, w, w, color );
	}
}

// an arrowhead at x y pointing along dx dy
static void SP_Arrow( float x, float y, float dx, float dy, float size, const float *color ) {
	const float bx = x - dx * size, by = y - dy * size, px = -dy * size * 0.6f, py = dx * size * 0.6f;

	SP_Line2D( x, y, bx + px, by + py, 2.0f, color );
	SP_Line2D( x, y, bx - px, by - py, 2.0f, color );
	SP_Line2D( bx + px, by + py, bx - px, by - py, 1.0f, color );
}

// the HUD's look: white with a dimmer second tone, light blue for ours, coral for the enemy, yellow for
// warnings; dark glass panels that fade out from one light edge; capitals
static const vec4_t hudText = { 0.93f, 0.95f, 0.97f, 1.0f }, hudDim = { 0.88f, 0.92f, 0.96f, 0.62f };
static const vec4_t hudFaint = { 1.0f, 1.0f, 1.0f, 0.14f }, hudTrack = { 1.0f, 1.0f, 1.0f, 0.2f };
static const vec4_t hudFoe = { 1.0f, 0.48f, 0.39f, 1.0f }, hudFoeHot = { 1.0f, 0.31f, 0.25f, 1.0f };
static const vec4_t hudAlly = { 0.49f, 0.78f, 1.0f, 1.0f }, hudWarn = { 1.0f, 0.84f, 0.42f, 1.0f };
static const vec4_t hudShield = { 0.42f, 0.78f, 1.0f, 1.0f };

#define SP_HUD_RING		96.0f		// the gauges' radius round the middle
#define SP_HUD_TEXT		1.7f		// arialnb's scale, times this: the sizes below read as the old HUD's did
#define SP_HUD_HURT		130.0f		// the ring the hits on us show on

static const char *spGunNames[SPW_KINDS] = { "Laser cannons", "Ion cannons", "Proton torpedoes", "Concussion missiles" };

// the 640 wide screen, stretched to the real one: a circle's width by this
static float SP_HudWide( void ) {
	return cls.widthRatioCoef > 0.0f ? cls.widthRatioCoef : 1.0f;
}

static int SP_HudFont( void ) {
	if ( !sp.hudFont )
		sp.hudFont = re->RegisterFont( "arialnb" );
	return sp.hudFont ? sp.hudFont : cls.menuFont;
}

static void SP_HudFade( const float *color, float alpha, vec4_t out ) {
	VectorCopy( color, out );
	out[3] = color[3] * alpha;
}

// capitals, without colour codes (the HUD colours them): x its left, middle or right (align -1, 0, 1);
// its width back
static float SP_HudText( float x, float y, const char *text, const float *color, float scale, int align ) {
	char up[256];
	int n = 0;
	const int font = SP_HudFont();

	for ( const char *p = text; *p && n < (int)sizeof( up ) - 1; p++ ) {
		if ( p[0] == Q_COLOR_ESCAPE && p[1] ) {
			p++;
			continue;
		}
		up[n++] = (char)toupper( (byte)*p );
	}
	up[n] = '\0';
	scale *= SP_HUD_TEXT;
	const float w = (float)re->Font_StrLenPixels( up, font, scale );

	if ( align == 0 )
		x -= w * 0.5f;
	else if ( align > 0 )
		x -= w;
	re->Font_DrawString( (int)x, (int)y, up, color, font | STYLE_DROPSHADOW, -1, scale );
	return w;
}

static void SP_HudLine( float x0, float y0, float x1, float y1, float thick, const float *color ) {
	const float dx = x1 - x0, dy = y1 - y0, len = sqrtf( dx * dx + dy * dy );

	if ( len < 0.01f )
		return;
	re->SetColor( color );
	re->DrawRotatePic2( ( x0 + x1 ) * 0.5f, ( y0 + y1 ) * 0.5f, len + thick * 0.5f, thick, 0, 0, 1, 1, RAD2DEG( atan2f( dy, dx ) ), cls.whiteShader );
	re->SetColor( NULL );
}

// a piece of a circle round x y, from angle a0 to a1 (radians, clockwise from the right, as the screen's
// down is)
static void SP_HudArc( float x, float y, float r, float a0, float a1, float thick, const float *color ) {
	const float k = SP_HudWide();
	const int steps = Q_max( 2, (int)( fabsf( a1 - a0 ) * r / 3.0f ) );

	if ( fabsf( a1 - a0 ) < 1e-3f )
		return;
	for ( int i = 0; i < steps; i++ ) {
		const float b0 = a0 + ( a1 - a0 ) * i / steps, b1 = a0 + ( a1 - a0 ) * ( i + 1 ) / steps;

		SP_HudLine( x + cosf( b0 ) * r * k, y + sinf( b0 ) * r, x + cosf( b1 ) * r * k, y + sinf( b1 ) * r, thick, color );
	}
}

static void SP_HudRing( float x, float y, float r, float thick, const float *color ) {
	SP_HudArc( x, y, r, 0.0f, 2.0f * (float)M_PI, thick, color );
}

// a filled circle, row by row
static void SP_HudDisc( float x, float y, float r, const float *color ) {
	const float k = SP_HudWide();

	for ( float dy = -r; dy < r; dy += 0.5f ) {
		const float m = dy + 0.25f, half = sqrtf( Q_max( 0.0f, r * r - m * m ) ) * k;

		SCR_FillRect( x - half, y + dy, half * 2.0f, 0.5f, color );
	}
}

// a glass panel, fading out from its light edge: side -1 the left one, 1 the right one; 0 none, fading
// both ways from the middle
static void SP_HudGlass( float x, float y, float w, float h, int side ) {
	const int strips = 20;

	for ( int i = 0; i < strips; i++ ) {
		const float t = ( i + 0.5f ) / strips, from = side > 0 ? 1.0f - t : t;
		float a;

		if ( side )
			a = from < 0.7f ? 0.7f - 0.3f * ( from / 0.7f ) : 0.4f * ( 1.0f - ( from - 0.7f ) / 0.3f );
		else
			a = 0.7f * Com_Clamp( 0.0f, 1.0f, Q_min( t, 1.0f - t ) / 0.18f );
		const vec4_t c = { 0.024f, 0.04f, 0.063f, a };

		SCR_FillRect( x + w * i / strips, y, w / strips, h, c );
	}
	if ( side < 0 )
		SCR_FillRect( x, y, 1, h, hudText );
	else if ( side > 0 )
		SCR_FillRect( x + w - 1, y, 1, h, hudText );
}

// a slim meter: cut in seg blocks, or whole (seg 0)
static void SP_HudMeter( float x, float y, float w, float h, float f, const float *color, int seg ) {
	static const vec4_t back = { 1.0f, 1.0f, 1.0f, 0.2f };

	f = Com_Clamp( 0.0f, 1.0f, f );
	if ( seg <= 0 ) {
		SCR_FillRect( x, y, w, h, hudFaint );
		SCR_FillRect( x, y, w * f, h, color );
		return;
	}
	const float gap = 1.5f, bw = ( w - gap * ( seg - 1 ) ) / seg;

	for ( int i = 0; i < seg; i++ ) {
		const float bx = x + i * ( bw + gap ), part = Com_Clamp( 0.0f, 1.0f, f * seg - i );

		SCR_FillRect( bx, y, bw, h, back );
		if ( part > 0.0f )
			SCR_FillRect( bx, y, bw * part, h, color );
	}
}

// a point in space, on the 640 x 480 screen; qfalse behind the camera
static qboolean SP_HudProject( const vec3_t cam, vec3_t axis[3], const vec3_t p, float *x, float *y ) {
	vec3_t rel;

	VectorSubtract( p, cam, rel );
	const float f = DotProduct( rel, axis[0] ), s = DotProduct( rel, axis[1] ), u = DotProduct( rel, axis[2] );

	if ( f < 1.0f || sp.fovX <= 0.0f ) {
		*x = -s;
		*y = -u;
		return qfalse;
	}
	*x = SCREEN_WIDTH * 0.5f * ( 1.0f - s / ( f * tanf( DEG2RAD( sp.fovX * 0.5f ) ) ) );
	*y = SCREEN_HEIGHT * 0.5f * ( 1.0f - u / ( f * tanf( DEG2RAD( sp.fovY * 0.5f ) ) ) );
	return qtrue;
}

// the ship whose guns we use (the one flown, or the map's ship a gunner's on), and how far its first gun reaches
static const spShip_t *SP_HudGun( float *reach ) {
	const spShip_t *mine = sp.ship ? sp.ship : sp.mapShip;

	*reach = 0.0f;
	if ( mine && mine->numWeapons > 0 && mine->weapons[0].speed > 0.0f )
		*reach = mine->weapons[0].speed * SP_BoltLife( mine->weapons[0].kind ) * 0.001f;
	return mine;
}

// the reticle: where the nose points (out where the guns reach), or the middle for a gunner and in the cockpit
typedef struct {
	qboolean	shown;
	float		x, y;
	qboolean	inRange, onTarget;		// the target within the guns' reach; and the reticle on its lead pip
} spReticle_t;

static void SP_HudReticleAt( spReticle_t *r ) {
	vec3_t cam, axis[3], me, at;
	float reach;

	memset( r, 0, sizeof( *r ) );
	r->x = SCREEN_WIDTH * 0.5f;
	r->y = SCREEN_HEIGHT * 0.5f;
	r->shown = qtrue;
	if ( !SP_Piloting() || sp.cockpit || sp.turret )
		return;
	SP_HudGun( &reach );
	SP_Camera( cam, axis );
	SP_OwnPos( me );
	VectorMA( me, reach > 0.0f ? Q_min( reach, 6000.0f ) : 4000.0f, sp.axis[0], at );
	r->shown = SP_HudProject( cam, axis, at, &r->x, &r->y );
}

// the target we picked: corners round it, how far, its lead pip joined to it (white once the reticle's
// on it), a ring while a torpedo or missile locks on; flashing as our bolts hit it. Out of view: an arrow
// round the middle pointing the way to turn
static void SP_DrawTarget( spReticle_t *ret ) {
	vec3_t cam, axis[3], pos, ang, me, meVel, rel;
	float x, y, reach;

	// kept till it's gone: left, blown up, jumped, too far
	if ( sp.target >= 0 && !SP_TargetOk( sp.target ) )
		sp.target = -1;
	if ( sp.target < 0 || !SP_ViewOurs() || sp.fovX <= 0.0f )
		return;
	const spOther_t &o = sp.others[sp.target];
	auto ship = sp.ships.find( o.ship.empty() ? "shuttle" : o.ship );
	const float radius = ship != sp.ships.end() ? ship->second.radius : 128.0f;
	const float *color = SP_NpcColor( o ) ? SP_NpcColor( o ) : hudText;
	const float k = SP_HudWide();
	const spShip_t *mine = SP_HudGun( &reach );

	SP_Camera( cam, axis );
	SP_OtherAt( o, pos, ang );
	SP_OwnPos( me );
	SP_OwnVel( meVel );
	const float d = Distance( pos, me );

	if ( !SP_HudProject( cam, axis, pos, &x, &y ) || x < 8.0f || x > SCREEN_WIDTH - 8.0f || y < 8.0f || y > SCREEN_HEIGHT - 8.0f ) {
		// out of view: an arrow round the middle, pointing the way to turn, and how far
		float dx, dy, n;

		VectorSubtract( pos, cam, rel );
		dx = -DotProduct( rel, axis[1] );
		dy = -DotProduct( rel, axis[2] );
		n = sqrtf( dx * dx + dy * dy );
		if ( n < 1e-3f ) {
			dx = 0.0f;
			dy = 1.0f;		// straight behind: at the bottom
		} else {
			dx /= n;
			dy /= n;
		}
		x = SCREEN_WIDTH * 0.5f + dx * SCREEN_HEIGHT * 0.36f * k;
		y = SCREEN_HEIGHT * 0.5f + dy * SCREEN_HEIGHT * 0.36f;
		SP_Arrow( x, y, dx, dy, 12.0f, color );
		SP_HudText( x, y + ( dy > 0.5f ? -24.0f : 10.0f ), va( "%i", (int)d ), color, 0.4f, 0 );
		return;
	}
	// in view: in reach of the guns or not (under the reticle)
	ret->inRange = (qboolean)( reach > 0.0f && d <= reach );
	// its corners, as big as it shows
	VectorSubtract( pos, cam, rel );
	const float fwd = Q_max( 1.0f, DotProduct( rel, axis[0] ) );
	const float ry = Com_Clamp( 10.0f, 120.0f, radius / ( fwd * tanf( DEG2RAD( sp.fovY * 0.5f ) ) ) * SCREEN_HEIGHT * 0.5f ), rx = ry * k;
	const float flash = sp.targetFlashAt ? 1.0f - ( cls.realtime - sp.targetFlashAt ) / 140.0f : 0.0f;

	for ( int pass = 0; pass < 2; pass++ ) {
		const float grow = pass ? 3.0f * ( 1.0f - flash ) : 0.0f, ax = rx + grow * k, ay = ry + grow;
		const float lx = Q_max( 4.0f, ax * 0.45f ), ly = Q_max( 4.0f, ay * 0.45f ), t = pass ? 1.5f : 1.0f;
		vec4_t c;

		if ( pass && flash <= 0.0f )
			break;
		if ( pass )
			SP_HudFade( sp.targetFlashShield ? hudShield : hudText, flash, c );
		else
			VectorCopy4( color, c );
		for ( int sx = -1; sx <= 1; sx += 2 ) {
			for ( int sy = -1; sy <= 1; sy += 2 ) {
				const float cx = x + sx * ax, cy = y + sy * ay;

				SCR_FillRect( sx < 0 ? cx : cx - lx, sy < 0 ? cy : cy - t, lx, t, c );
				SCR_FillRect( sx < 0 ? cx : cx - t, sy < 0 ? cy : cy - ly, t, ly, c );
			}
		}
	}
	SP_HudText( x + rx + 4, y + ry - 8, va( "%i", (int)d ), color, 0.36f, -1 );

	// a torpedo or missile fitted: the ring fills as the nose comes within 30 degrees (C1B3R's lock: it'll
	// home in on it), and stays whole while it's there
	if ( mine && SP_Piloting() ) {
		qboolean homing = qfalse;
		vec3_t to;

		for ( int i = 0; i < mine->numWeapons; i++ )
			homing = (qboolean)( homing || mine->weapons[i].homing > 0.0f );
		VectorSubtract( pos, me, to );
		if ( homing && VectorNormalize( to ) > 1.0f ) {
			const float off = RAD2DEG( acosf( Com_Clamp( -1.0f, 1.0f, DotProduct( to, sp.axis[0] ) ) ) );
			const float ring = Q_max( rx / k, ry ) + 6.0f;

			if ( off <= 30.0f ) {
				SP_HudRing( x, y, ring, 1.5f, hudWarn );
				SP_HudText( x, y - ring - 12, "Locked", hudWarn, 0.36f, 0 );
			} else if ( off < 60.0f ) {
				SP_HudArc( x, y, ring, -(float)M_PI * 0.5f, -(float)M_PI * 0.5f + ( 60.0f - off ) / 30.0f * 2.0f * (float)M_PI, 1.5f, hudWarn );
			}
		}
	}

	// the lead pip: where it'll be when our bolt gets there (our own way the bolt keeps), smoothed
	if ( mine && mine->numWeapons > 0 && mine->weapons[0].speed > 0.0f ) {
		const spState_t &st = o.st[o.head];
		const float t = d / mine->weapons[0].speed;
		vec3_t aim;
		float px, py;

		VectorMA( pos, t, st.vel, aim );
		VectorMA( aim, -t, meVel, aim );
		if ( SP_HudProject( cam, axis, aim, &px, &py ) ) {
			const float kk = sp.pipAt && cls.realtime - sp.pipAt < 200 ? 1.0f - expf( -( cls.realtime - sp.pipAt ) * 0.012f ) : 1.0f;

			sp.pipX += ( px - sp.pipX ) * kk;
			sp.pipY += ( py - sp.pipY ) * kk;
			sp.pipAt = cls.realtime;
			px = sp.pipX;
			py = sp.pipY;
			const float ddx = ( ret->x - px ) / k, ddy = ret->y - py;
			const qboolean close = (qboolean)( ret->shown && ddx * ddx + ddy * ddy < 7.0f * 7.0f );
			const float *pc = close ? ( ret->inRange ? hudText : hudAlly ) : color;
			vec4_t faint;

			ret->onTarget = (qboolean)( close && ret->inRange );
			if ( ret->onTarget )
				SP_HudDisc( px, py, 2.2f, hudText );
			SP_HudRing( px, py, 3.5f, close ? 1.5f : 1.0f, pc );
			SP_HudLine( px - 6 * k, py, px - 2 * k, py, 1.0f, pc );
			SP_HudLine( px + 2 * k, py, px + 6 * k, py, 1.0f, pc );
			SP_HudFade( pc, 0.35f, faint );
			SP_HudLine( x, y, px, py, 0.75f, faint );
		} else {
			sp.pipAt = 0;
		}
	}
}

// the reticle: a ring with four ticks, a dot in it; IN RANGE and ON TARGET under it; red with the guns out
static void SP_HudReticle( const spReticle_t *r ) {
	static const vec4_t on = { 1.0f, 1.0f, 1.0f, 0.18f };
	const float k = SP_HudWide();
	const qboolean dry = (qboolean)( sp.overheated || ( sp.heat < 0.0f && sp.ship && !sp.ship->numWeapons ) );
	const float *c = dry ? hudFoeHot : hudText;
	const float t0 = r->inRange ? 7.0f : 7.5f, t1 = r->inRange ? 14.0f : 12.0f;

	if ( !r->shown )
		return;
	if ( r->onTarget )
		SP_HudDisc( r->x, r->y, 5.5f, on );
	SP_HudRing( r->x, r->y, 5.5f, r->onTarget ? 1.0f : 0.75f, c );
	SP_HudLine( r->x + t0 * k, r->y, r->x + t1 * k, r->y, 0.75f, c );
	SP_HudLine( r->x - t0 * k, r->y, r->x - t1 * k, r->y, 0.75f, c );
	SP_HudLine( r->x, r->y + t0, r->x, r->y + t1, 0.75f, c );
	SP_HudLine( r->x, r->y - t0, r->x, r->y - t1, 0.75f, c );
	SP_HudDisc( r->x, r->y, 0.8f, c );
	if ( r->inRange && sp.target >= 0 )
		SP_HudText( r->x, r->y + 20, r->onTarget ? "On target" : "In range", r->onTarget ? hudText : hudDim, 0.32f, 0 );

	// our hits: ticks round it (bigger and coral for a kill)
	for ( const spMark_t &m : sp.marks ) {
		const int life = m.kill ? 650 : 360;
		const float tt = ( cls.realtime - m.at ) / (float)life;

		if ( tt < 0.0f || tt > 1.0f )
			continue;
		const float pop = tt < 0.15f ? 1.0f + ( 0.15f - tt ) * 2.4f : 1.0f;
		const float a = ( 7.0f + tt * 2.0f ) * pop, b = a + ( m.kill ? 7.5f : 4.5f ) * pop;
		vec4_t col;

		SP_HudFade( m.kill ? hudFoe : m.shield ? hudShield : hudText, tt < 0.6f ? 1.0f : ( 1.0f - tt ) / 0.4f, col );
		for ( int sx = -1; sx <= 1; sx += 2 )
			for ( int sy = -1; sy <= 1; sy += 2 )
				SP_HudLine( r->x + sx * a * 0.7071f * k, r->y + sy * a * 0.7071f, r->x + sx * b * 0.7071f * k, r->y + sy * b * 0.7071f, m.kill ? 1.6f : 1.2f, col );
	}
}

// where we blew one up: an X there, and a ring, for a moment
static void SP_HudKills( void ) {
	vec3_t cam, axis[3];
	const float k = SP_HudWide();

	SP_Camera( cam, axis );
	for ( const spMark_t &m : sp.marks ) {
		const float t = ( cls.realtime - m.at ) / 700.0f;
		float x, y;
		vec4_t c;

		if ( !m.kill || t < 0.0f || t > 1.0f || !SP_HudProject( cam, axis, m.pos, &x, &y ) )
			continue;
		const float a = 5.0f + t * 9.0f;

		SP_HudFade( hudFoe, 1.0f - t, c );
		SP_HudLine( x - a * k, y - a, x + a * k, y + a, 1.5f, c );
		SP_HudLine( x + a * k, y - a, x - a * k, y + a, 1.5f, c );
		SP_HudRing( x, y, a * 1.6f, 0.75f, c );
	}
}

// the hits on us: an arc on a ring round the middle, the side each came from (blue if the shield took it);
// the screen's edges red with the hull's
static void SP_HudHurt( void ) {
	vec3_t cam, axis[3];
	const float pain = SP_Pain();

	SP_Camera( cam, axis );
	for ( const spMark_t &h : sp.hurts ) {
		const float t = ( cls.realtime - h.at ) / 1300.0f;
		vec4_t c;

		if ( t < 0.0f || t > 1.0f )
			continue;
		const float a = atan2f( -DotProduct( h.pos, axis[2] ), -DotProduct( h.pos, axis[1] ) );

		SP_HudFade( h.shield ? hudShield : hudFoe, ( 1.0f - t ) * 0.9f, c );
		SP_HudArc( SCREEN_WIDTH * 0.5f, SCREEN_HEIGHT * 0.5f, SP_HUD_HURT, a - 0.22f, a + 0.22f, 2.5f, c );
	}
	if ( pain > 0.02f ) {
		const int bands = 10;

		for ( int i = 0; i < bands; i++ ) {
			const float w = 4.0f, in = i * w;
			const vec4_t c = { 0.67f, 0.04f, 0.0f, pain * 0.55f * ( 1.0f - i / (float)bands ) * ( 1.0f - i / (float)bands ) };

			SCR_FillRect( in, in, SCREEN_WIDTH - in * 2, w, c );
			SCR_FillRect( in, SCREEN_HEIGHT - in - w, SCREEN_WIDTH - in * 2, w, c );
			SCR_FillRect( in, in + w, w, SCREEN_HEIGHT - in * 2 - w * 2, c );
			SCR_FillRect( SCREEN_WIDTH - in - w, in + w, w, SCREEN_HEIGHT - in * 2 - w * 2, c );
		}
	}
}

// round the middle: throttle, speed and boost on the left (the speed beside them), shield, hull and the
// guns' heat on the right, each filling from the bottom; the mouse's pull, a dot in a faint circle
static void SP_HudGauges( void ) {
	const float cx = SCREEN_WIDTH * 0.5f, cy = SCREEN_HEIGHT * 0.5f, R = SP_HUD_RING, k = SP_HudWide();
	const float L0 = (float)M_PI * 0.82f, L1 = (float)M_PI * 1.18f, R0 = -(float)M_PI * 0.18f, R1 = (float)M_PI * 0.18f;
	const spShip_t *s = sp.ship;
	const qboolean canBoost = (qboolean)( s->boost > 1.0f && s->boostTime > 0.0f );
	const qboolean boosting = (qboolean)( canBoost && ( SP_Act( SPK_BOOST ) || sp.boostHeld ) && sp.throttle > 0.0f
		&& !sp.boostSpent && sp.boostLeft > 0.0f && cls.realtime >= sp.ionizedUntil );
	const float top = s->maxSpeed * ( canBoost ? s->boost : 1.0f );
	static const vec4_t boostIdle = { 1.0f, 0.84f, 0.42f, 0.55f };

	// left: throttle, speed, boost
	SP_HudArc( cx, cy, R, L0, L1, 1.5f, hudFaint );
	SP_HudArc( cx, cy, R, L0, L0 + ( L1 - L0 ) * Com_Clamp( 0.0f, 1.0f, sp.throttle ), 1.5f, hudDim );
	SP_HudArc( cx, cy, R - 4, L0, L0 + ( L1 - L0 ) * Com_Clamp( 0.0f, 1.0f, top > 0.0f ? sp.speed / top : 0.0f ), 1.0f, boosting ? hudWarn : hudText );
	if ( canBoost ) {
		SP_HudArc( cx, cy, R - 7, L0, L1, 1.0f, hudFaint );
		SP_HudArc( cx, cy, R - 7, L0, L0 + ( L1 - L0 ) * Com_Clamp( 0.0f, 1.0f, sp.boostLeft ), 1.0f,
			sp.boostSpent ? hudFoeHot : boosting ? hudWarn : boostIdle );
	}
	SP_HudText( cx - R * k - 8, cy - 13, va( "%i", (int)sp.speed ), hudText, 0.6f, 1 );
	SP_HudText( cx - R * k - 8, cy + 4, boosting ? "Boost" : canBoost ? "Speed" : "Speed  (no boost)", boosting ? hudWarn : hudDim, 0.32f, 1 );

	// right: shield, hull, heat
	SP_HudArc( cx, cy, R, R0, R1, 1.5f, hudFaint );
	if ( s->shield > 0 )
		SP_HudArc( cx, cy, R, R1 - ( R1 - R0 ) * Com_Clamp( 0.0f, 1.0f, sp.shield ), R1, 1.5f, hudShield );
	SP_HudArc( cx, cy, R - 4, R0, R1, 1.0f, hudFaint );
	SP_HudArc( cx, cy, R - 4, R1 - ( R1 - R0 ) * Com_Clamp( 0.0f, 1.0f, sp.hull ), R1, 1.0f, sp.hull < 0.3f ? hudFoeHot : hudText );
	if ( sp.heat >= 0.0f ) {
		SP_HudArc( cx, cy, R - 7, R0, R1, 1.0f, hudFaint );
		SP_HudArc( cx, cy, R - 7, R1 - ( R1 - R0 ) * Com_Clamp( 0.0f, 1.0f, sp.heat ), R1, 1.0f, sp.overheated || sp.heat < 0.2f ? hudFoeHot : hudDim );
	}

	// the mouse's pull: how much turn it has asked for that the ship has yet to make
	if ( !sp.cockpit ) {
		const float sr = SCREEN_HEIGHT * 0.09f;
		const float px = Com_Clamp( -1.0f, 1.0f, -sp.pendingYaw / 30.0f ), py = Com_Clamp( -1.0f, 1.0f, sp.pendingPitch / 30.0f );
		const float x = cx + px * sr * k, y = cy + py * sr;

		SP_HudRing( cx, cy, sr, 0.5f, hudFaint );
		if ( fabsf( px ) + fabsf( py ) > 0.02f )
			SP_HudLine( cx, cy, x, y, 0.5f, hudDim );
		SP_HudDisc( x, y, 1.5f, hudText );
	}
}

// what to look out for, over the middle: one on our tail, a torpedo or missile coming, the hull nearly gone,
// the guns overheated, ionized
static void SP_HudWarnings( void ) {
	const qboolean blink = (qboolean)( ( cls.realtime / 250 ) & 1 );
	vec3_t me;
	float y = SCREEN_HEIGHT * 0.35f;
	float six = 0.0f, missile = 0.0f;
	qboolean torpedo = qfalse;

	SP_OwnPos( me );
	// on our six: behind us, near, its nose on us (an attacking NPC's, or a player's not in our wing)
	for ( auto &it : sp.others ) {
		const spOther_t &o = it.second;
		vec3_t pos, ang, to, fwd;
		float d;

		if ( it.first == sp.id || o.kind == 1 || o.kind == 3 || o.wingmate || !SP_OtherAt( o, pos, ang ) )
			continue;
		VectorSubtract( pos, me, to );
		d = VectorNormalize( to );
		if ( d > 4000.0f || d < 1.0f || DotProduct( to, sp.axis[0] ) > -0.6f )
			continue;
		AngleVectors( ang, fwd, NULL, NULL );
		if ( -DotProduct( fwd, to ) < 0.9f )
			continue;
		if ( !six || d < six )
			six = d;
	}
	for ( const spBolt_t &b : sp.bolts ) {
		if ( b.target != sp.id || ( b.kind != SPW_TORPEDO && b.kind != SPW_MISSILE ) )
			continue;
		const float d = Distance( b.pos, me );

		if ( !missile || d < missile ) {
			missile = d;
			torpedo = (qboolean)( b.kind == SPW_TORPEDO );
		}
	}
	if ( missile > 0.0f ) {
		if ( blink )
			SP_HudText( SCREEN_WIDTH * 0.5f, y, va( "%s incoming  -  %i", torpedo ? "Torpedo" : "Missile", (int)missile ), hudFoeHot, 0.5f, 0 );
		y += 14;
	} else if ( six > 0.0f ) {
		SP_HudText( SCREEN_WIDTH * 0.5f, y, va( "Enemy on your six  -  %i", (int)six ), hudFoe, 0.5f, 0 );
		y += 14;
	}
	if ( sp.hull < 0.25f ) {
		if ( blink )
			SP_HudText( SCREEN_WIDTH * 0.5f, y, "Hull critical", hudFoeHot, 0.5f, 0 );
		y += 14;
	}
	if ( sp.overheated ) {
		SP_HudText( SCREEN_WIDTH * 0.5f, y, "Weapons overheated", hudWarn, 0.5f, 0 );
		y += 14;
	}
	if ( cls.realtime < sp.ionizedUntil ) {
		if ( blink )
			SP_HudText( SCREEN_WIDTH * 0.5f, y, "Systems ionized", hudShield, 0.5f, 0 );
		y += 14;
	}
}

// top middle: the target's name (its pilot's, then its kind of ship), how far, its hull in blocks and its shield
static void SP_HudTargetPanel( void ) {
	vec3_t me, pos, ang;

	if ( sp.target < 0 || !SP_TargetOk( sp.target ) )
		return;
	const spOther_t &o = sp.others[sp.target];
	auto ship = sp.ships.find( o.ship.empty() ? "shuttle" : o.ship );
	const char *kind = ship != sp.ships.end() && !ship->second.name.empty() ? ship->second.name.c_str() : "Ship";
	const float *color = SP_NpcColor( o ) ? SP_NpcColor( o ) : hudText;
	const float w = 230.0f, x = SCREEN_WIDTH * 0.5f - w * 0.5f, y = 26.0f;
	const char *what = o.kind == 3 ? "Traffic" : o.kind == 2 ? "Hostile" : o.kind == 1 ? "NPC" : o.wingmate ? "Wingmate" : "";

	SP_OwnPos( me );
	SP_OtherAt( o, pos, ang );
	SP_HudGlass( x - 40, y, w + 80, what[0] ? 46 : 38, 0 );
	SP_HudText( SCREEN_WIDTH * 0.5f, y + 5, o.name.empty() || !Q_stricmp( o.name.c_str(), kind ) ? kind : va( "%s  -  %s", o.name.c_str(), kind ), color, 0.5f, 0 );
	SP_HudText( x + w + 4, y + 7, va( "%i", (int)Distance( me, pos ) ), hudDim, 0.36f, 1 );
	SP_HudMeter( x + 20, y + 21, w - 40, 4, o.hull, SP_NpcColor( o ) ? color : hudText, 10 );
	if ( ship == sp.ships.end() || ship->second.shield > 0 )
		SP_HudMeter( x + 20, y + 28, w - 40, 1.5f, o.shield, hudShield, 0 );
	if ( what[0] )
		SP_HudText( SCREEN_WIDTH * 0.5f, y + 33, what, hudDim, 0.32f, 0 );
}

// bottom left: our ship, its hull as a number and in blocks, its shield under them
static void SP_HudOwn( void ) {
	const float x = 10.0f, y = SCREEN_HEIGHT - 92.0f, w = 200.0f;
	const spShip_t *s = sp.ship;

	SP_HudGlass( x, y, w, 62, -1 );
	SP_HudText( x + 10, y + 6, s->name.empty() ? "Your ship" : s->name.c_str(), hudDim, 0.36f, -1 );
	SP_HudText( x + 10, y + 18, va( "%i", (int)ceilf( sp.hull * 100.0f ) ), sp.hull < 0.3f ? hudFoeHot : hudText, 0.85f, -1 );
	SP_HudMeter( x + 66, y + 24, w - 80, 4, sp.hull, sp.hull < 0.3f ? hudFoeHot : hudText, 10 );
	if ( s->shield > 0 ) {
		SP_HudMeter( x + 66, y + 31, w - 80, 1.5f, sp.shield, hudShield, 0 );
		SP_HudText( x + 66, y + 37, va( "Hull  -  Shield %i%%", (int)ceilf( sp.shield * 100.0f ) ), hudDim, 0.32f, -1 );
	} else {
		SP_HudText( x + 66, y + 37, "Hull  -  no shield", hudDim, 0.32f, -1 );
	}
}

// bottom right, beside the radar: the guns (their heat as a charge left), the shots of a torpedo or missile
// launcher; over it, the maneuvers, each filling as it comes ready
static void SP_HudWeapons( float right ) {
	const float w = 150.0f, x = right - w, y = SCREEN_HEIGHT - 92.0f;
	const spShip_t *s = sp.ship;

	SP_HudGlass( x, y, w, 62, 1 );
	if ( !s->numWeapons ) {
		SP_HudText( right - 8, y + 6, "No weapon fitted", hudDim, 0.36f, 1 );
	} else {
		SP_HudText( right - 8, y + 6, spGunNames[s->weapons[0].kind], hudDim, 0.36f, 1 );
		if ( sp.heat >= 0.0f ) {
			const float pw = SP_HudText( right - 8, y + 16, va( "%i%%", (int)( sp.heat * 100.0f ) ), sp.overheated ? hudFoeHot : hudText, 0.65f, 1 );

			SP_HudText( right - 14 - pw, y + 23, sp.overheated ? "Overheated" : "Charge", sp.overheated ? hudFoeHot : hudDim, 0.36f, 1 );
			SP_HudMeter( x + 12, y + 40, w - 20, 1.5f, sp.heat, sp.overheated ? hudFoeHot : hudText, 0 );
		}
		// what fires off its own shots: how many are left, and its button
		float ly = y + 47;

		for ( int i = 0; i < s->numWeapons; i++ ) {
			const spWeapon_t &wp = s->weapons[i];

			if ( wp.ammo <= 0 )
				continue;
			SP_HudText( right - 8, ly, va( "%s %i/%i  -  %s", spAmmoNames[wp.kind], Q_max( 0, sp.ammo[i] ), wp.ammo, i ? "Mouse2" : "Mouse1" ),
				sp.ammo[i] == 0 ? hudFoeHot : hudAlly, 0.32f, 1 );
			ly -= 9;
			if ( ly < y + 42 )
				break;
		}
	}

	// the maneuvers we have, over it: each filling as it comes ready, lit while flown
	if ( sp.moves ) {
		float my = y - 16;

		for ( int m = SMV_COUNT - 1; m >= 0; m-- ) {
			if ( !( sp.moves & ( 1u << m ) ) )
				continue;
			const int left = sp.moveReady[m] - cls.realtime;
			const float done = left <= 0 ? 1.0f : 1.0f - left / (float)Q_max( 1, SMV_Cooldown( m ) );
			const float *c = sp.move == m ? hudWarn : left <= 0 ? hudAlly : hudDim;
			const float sw = SP_HudText( right - 8, my, sp.move == m ? "Flying" : left <= 0 ? "Ready" : va( "%i s", ( left + 999 ) / 1000 ), c, 0.32f, 1 );

			SP_HudText( right - 16 - sw, my, SMV_Label( m ), sp.move == m ? hudWarn : hudText, 0.36f, 1 );
			SP_HudMeter( right - 68, my + 10, 60, 1.0f, done, c, 0 );
			my -= 17;
		}
	}
}

// a spot on the sector map

// the sector from above (cl_spacemap.cpp)
static void SP_DrawMap( void ) {
	if ( sp.mapOpen && sp.sector )
		SM_Draw();
}

static void SP_HyperAsk( const char *sector ) {
	auto se = sp.sectors.find( sector );

	if ( se == sp.sectors.end() ) {
		SP_Message( va( "no sector %s (space hyper lists them on the galaxy map)", sector ) );
	} else if ( &se->second == sp.sector ) {
		SP_Message( "you're there already" );
	} else if ( sp.docked ) {
		SP_Message( va( "undock first (%s)", SPK_Name( SPK_DOCK ) ) );
	} else {
		CL_SpaceNet_Hyper( se->first.c_str() );
		SG_Open( qfalse );
	}
}

// the jump being calculated (a bar) or counted down (big): for the pilot and the crew alike
static void SP_DrawHyper( void ) {
	static const vec4_t cyan = { 0.3f, 0.85f, 1.0f, 0.95f }, dim = { 0.7f, 0.8f, 0.9f, 0.85f };
	auto se = sp.sectors.find( sp.hyperDest );
	const char *name = se != sp.sectors.end() ? se->second.name.c_str() : sp.hyperDest.c_str();
	const int left = SP_HyperLeft();

	if ( sp.jumpAt || SP_InCinematic() || !sp.hyperState )
		return;
	if ( sp.hyperState == 1 ) {
		const float k = Com_Clamp( 0.0f, 1.0f, 1.0f - left / (float)Q_max( 1, sp.hyperTotal ) );

		WG_TypedText( 0, 86, SCREEN_WIDTH, va( "Calculating the jump to %s   %i%%", name, (int)( k * 100.0f ) ), cyan, cls.menuFont, 0.6f, qtrue, qtrue );
		SP_Bar( SCREEN_WIDTH * 0.5f - 110, 102, 220, 6, k, cyan );
	} else {
		WG_TypedText( 0, 120, SCREEN_WIDTH, va( "Hyperspace in %i", Q_max( 1, ( left + 999 ) / 1000 ) ), cyan, cls.menuFont, 1.2f, qtrue, qtrue );
		WG_TypedText( 0, 148, SCREEN_WIDTH, va( "to %s", name ), dim, cls.menuFont, 0.6f, qtrue, qtrue );
	}
	if ( SP_Piloting() )
		WG_TypedText( 0, sp.hyperState == 1 ? 112 : 164, SCREEN_WIDTH, va( "%s: the galaxy map, to call it off", SPK_Name( SPK_HYPER ) ), dim, cls.menuFont, 0.45f, qtrue, qtrue );
}

#define SP_RADAR_R		52.0f		// the radar's radius, bottom right
#define SP_RADAR_RANGE	8000.0f

// the radar's middle
static void SP_RadarAt( float *x, float *y ) {
	*x = SCREEN_WIDTH - 12.0f - SP_RADAR_R * SP_HudWide();
	*y = SCREEN_HEIGHT - 30.0f - SP_RADAR_R;
}

// the radar: ships round us, seen from above, our nose (a gunner's view) up; the nearest named at the top right
static void SP_DrawRadar( void ) {
	static const vec4_t back = { 0.024f, 0.04f, 0.063f, 0.5f };
	static const vec4_t above = { 0.75f, 0.9f, 1.0f, 0.95f }, level = { 0.93f, 0.95f, 0.97f, 0.95f }, below = { 0.55f, 0.65f, 0.8f, 0.95f };
	const float rr = SP_RADAR_R, range = SP_RADAR_RANGE, k = SP_HudWide();
	float rx, ry;
	vec3_t me;
	float camYaw = sp.ang[YAW];

	SP_RadarAt( &rx, &ry );
	if ( !SP_Piloting() ) {
		// a gunner's: from the ship they're on, up the way they look
		vec3_t org, axis[3], va;

		SP_Camera( org, axis );
		vectoangles( axis[0], va );
		camYaw = va[YAW];
	}
	SP_OwnPos( me );
	const float yaw = DEG2RAD( camYaw ), cs = cosf( yaw ), sn = sinf( yaw );
	int listed = 0;

	SP_HudDisc( rx, ry, rr, back );
	SP_HudRing( rx, ry, rr, 0.75f, hudDim );
	SP_HudRing( rx, ry, rr * 0.5f, 0.5f, hudFaint );
	SCR_FillRect( rx - rr * k, ry, rr * 2 * k, 0.5f, hudFaint );
	SCR_FillRect( rx, ry - rr, 0.5f, rr * 2, hudFaint );
	SP_HudText( rx, ry - rr - 12, va( "Radar  -  %ik", (int)( range / 1000.0f ) ), hudDim, 0.32f, 0 );
	// us: a small arrow, nose up
	SP_HudLine( rx, ry - 3, rx - 2.5f * k, ry + 2.5f, 1.0f, hudText );
	SP_HudLine( rx, ry - 3, rx + 2.5f * k, ry + 2.5f, 1.0f, hudText );
	for ( auto &it : sp.others ) {
		vec3_t pos, ang, rel;
		float fx, fy, n;

		if ( it.first == sp.id || !SP_OtherAt( it.second, pos, ang ) )
			continue;		// (a gunner's own ship is the middle)
		VectorSubtract( pos, me, rel );
		// in our heading's frame: ahead is up; past the edge, on it
		fy = -( rel[0] * cs + rel[1] * sn ) / range * rr;
		fx = -( -rel[0] * sn + rel[1] * cs ) / range * rr;
		n = sqrtf( fx * fx + fy * fy );
		if ( n > rr - 2 ) {
			fx *= ( rr - 2 ) / n;
			fy *= ( rr - 2 ) / n;
		}
		fx *= k;
		// NPCs by what they are; players' ships by their height, above or below
		const float *c = SP_NpcColor( it.second ) ? SP_NpcColor( it.second ) : rel[2] > 200 ? above : rel[2] < -200 ? below : level;
		const float size = it.second.kind == 0 ? 3.5f : 3.0f;

		SCR_FillRect( rx + fx - size * 0.5f * k, ry + fy - size * 0.5f, size * k, size, c );
		if ( it.first == sp.target )
			SP_HudRing( rx + fx, ry + fy, 4.0f, 0.75f, hudText );		// the target, ringed
		if ( listed < 5 ) {
			WG_TypedText( SCREEN_WIDTH - 170, 10 + listed * 12, 160, va( "%s  %i", SP_OtherName( it.second ), (int)VectorLength( rel ) ),
				SP_NpcColor( it.second ) ? SP_NpcColor( it.second ) : hudDim, SP_HudFont(), 0.36f * SP_HUD_TEXT, qfalse, qtrue );
			listed++;
		}
	}
	// beacons and markers: distress signals, convoys, the waypoint
	CL_SpaceLife_Radar( rx, ry, rr, range, me, cs, sn );
}

// a gunner's target: the ship nearest the crosshair, within ~12°; kept while it's within ~25°
static void SP_TurretTarget( void ) {
	vec3_t cam, axis[3], pos, ang, rel;
	float best = cosf( DEG2RAD( 12.0f ) );
	int pick = -1;

	SP_Camera( cam, axis );
	for ( auto &it : sp.others ) {
		float dot;

		if ( it.first == sp.id || !SP_OtherAt( it.second, pos, ang ) )
			continue;
		VectorSubtract( pos, cam, rel );
		if ( VectorNormalize( rel ) > 30000.0f )
			continue;
		dot = DotProduct( rel, axis[0] );
		if ( it.first == sp.target && dot > cosf( DEG2RAD( 25.0f ) ) )
			return;		// still on it
		if ( dot > best ) {
			best = dot;
			pick = it.first;
		}
	}
	sp.target = pick;
}

// the keys along the bottom, as they're set (Esc menu, Controls, Space)
static const char *SP_HelpLine( void ) {
	static char line[512];

	Com_sprintf( line, sizeof( line ), "Mouse steer   %s/%s fire   %s/%s throttle   %s stop   %s/%s roll   %s boost   %s/%s target   %s hyperspace   "
		"%s dock   %s map   %s %s   %s back   %s talk   %s scan   %s follow   Esc %s   (keys: Esc menu, Controls, Space)",
		SPK_Name( SPK_FIRE ), SPK_Name( SPK_FIRE2 ), SPK_Name( SPK_THROTTLE_UP ), SPK_Name( SPK_THROTTLE_DOWN ), SPK_Name( SPK_STOP ),
		SPK_Name( SPK_ROLL_LEFT ), SPK_Name( SPK_ROLL_RIGHT ), SPK_Name( SPK_BOOST ), SPK_Name( SPK_TARGET ), SPK_Name( SPK_TARGET_AIM ),
		SPK_Name( SPK_HYPER ), SPK_Name( SPK_DOCK ), SPK_Name( SPK_MAP ), SPK_Name( SPK_VIEW ), sp.mode == SP_ABOARD ? "outside" : "view",
		SPK_Name( SPK_LOOK_BACK ), SPK_Name( SPK_TALK ), SPK_Name( SPK_SCAN ), SPK_Name( SPK_FOLLOW ), sp.mode == SP_ABOARD ? "leave the helm" : "leave" );
	return line;
}

void CL_Space_Draw( void ) {
	static const vec4_t white = { 1.0f, 1.0f, 1.0f, 0.95f }, dim = { 0.7f, 0.8f, 0.9f, 0.85f };
	static const vec4_t cyan = { 0.3f, 0.85f, 1.0f, 0.9f }, blue = { 0.35f, 0.55f, 1.0f, 0.9f };
	static const vec4_t green = { 0.4f, 1.0f, 0.5f, 0.9f }, red = { 1.0f, 0.3f, 0.25f, 0.95f };

	// the sun's glare and a planet's haze, over the view and under the HUD
	if ( !SP_InCinematic() )
		SLK_Draw2D( sp.sector );

	// out of hyperspace: a flash
	if ( ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) && !sp.jumpAt && cls.realtime < sp.hyperEnd + 400 && cls.realtime > sp.hyperEnd - 150 ) {
		const vec4_t flash = { 0.85f, 0.92f, 1.0f, 0.8f * Com_Clamp( 0.0f, 1.0f, ( sp.hyperEnd + 400 - cls.realtime ) / 550.0f ) };

		SCR_FillRect( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, flash );
	}
	if ( ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) )
		SP_DrawHyper();
	if ( sp.mode == SP_ABOARD && !SP_Piloting() )
		SP_DrawMap();

	if ( !SP_Piloting() ) {
		if ( sp.message[0] && cls.realtime - sp.messageTime < 4000 && cls.state == CA_ACTIVE )
			WG_TypedText( 0, 60, SCREEN_WIDTH, sp.message, white, cls.menuFont, 0.7f, qtrue, qtrue );
		// aboard a ship map's ship, or near its helm
		if ( sp.mapShip && cls.state == CA_ACTIVE ) {
			const qboolean nearHelm = (qboolean)( sp.mapShip->helmRadius > 0.0f && Distance( cl.snap.ps.origin, sp.mapShip->helmOrg ) < sp.mapShip->helmRadius );

			if ( sp.mode == SP_ABOARD && sp.sector )
				WG_TypedText( 0, 8, SCREEN_WIDTH, va( "%s, in space: %s", sp.mapShip->name.c_str(), sp.sector->name.c_str() ), dim, cls.menuFont, 0.6f, qtrue, qtrue );
			if ( nearHelm )
				WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 40, SCREEN_WIDTH, sp.mapInSpace ? "Use: take the helm" : va( "Use: take the %s up", sp.mapShip->name.c_str() ),
					white, cls.menuFont, 0.65f, qtrue, qtrue );
			else if ( sp.mode == SP_ABOARD && !sp.turret && SP_NearTurret() )
				WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 40, SCREEN_WIDTH, "Use: man the turret", white, cls.menuFont, 0.65f, qtrue, qtrue );
			if ( sp.mode == SP_ABOARD ) {
				// the ship's hull and shield, for the crew
				SP_Bar( SCREEN_WIDTH * 0.5f - 60, 22, 120, 4, sp.hull, sp.hull < 0.3f ? red : green );
				if ( sp.mapShip->shield > 0 )
					SP_Bar( SCREEN_WIDTH * 0.5f - 60, 27, 120, 4, sp.shield, blue );
				// the guns' bar, shared by the pilot and every gunner
				SP_HeatBar( SCREEN_WIDTH * 0.5f - 60, sp.mapShip->shield > 0 ? 32 : 27, 120, 4, qfalse );
			}
			if ( sp.turret ) {
				// the ship nearest the crosshair is the target (kept while it stays near it): its box, hull and shield
				// out over the ship: the reticle in the middle, where the shots go
				spReticle_t ret;

				SP_TurretTarget();
				SP_HudReticleAt( &ret );
				SP_DrawTarget( &ret );
				SP_DrawRadar();
				SP_HudReticle( &ret );
				WG_TypedText( 0, SCREEN_HEIGHT - 30, SCREEN_WIDTH, "Turret: the mouse aims round the ship   Attack fires   Use lets go", dim, cls.menuFont, 0.55f, qtrue, qtrue );
			}
		}
		return;
	}
	// the sector, top left; what was last said, top middle
	if ( sp.sector ) {
		const float lw = SP_HudText( 12, 8, "Sector", hudDim, 0.36f, -1 );

		SP_HudText( 18 + lw, 8, sp.sector->name.c_str(), hudText, 0.36f, -1 );
	}
	if ( sp.message[0] && cls.realtime - sp.messageTime < 4000 )
		WG_TypedText( 0, 8, SCREEN_WIDTH, sp.message, hudText, SP_HudFont(), 0.42f * SP_HUD_TEXT, qtrue, qtrue );
	if ( CL_SpaceNet_Silence() > SP_LOST_MS )
		WG_TypedText( 0, 120, SCREEN_WIDTH, "Signal lost...", red, cls.menuFont, 1.0f, qtrue, qtrue );

	// round the middle: the gauges, the hits on us, the reticle, the target and where we blew one up
	if ( sp.ship ) {
		spReticle_t ret;
		float rx, ry;

		SP_HudReticleAt( &ret );
		SP_HudHurt();
		SP_HudGauges();
		SP_DrawTarget( &ret );
		SP_HudReticle( &ret );
		SP_HudKills();
		SP_HudWarnings();
		SP_HudTargetPanel();
		SP_HudOwn();
		SP_RadarAt( &rx, &ry );
		SP_HudWeapons( rx - SP_RADAR_R * SP_HudWide() - 12.0f );
	}

	// docked, just out of hyperspace, near the station
	if ( sp.docked )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 60, SCREEN_WIDTH, va( "Docked at the station   %s: undock", SPK_Name( SPK_DOCK ) ), cyan, cls.menuFont, 0.65f, qtrue, qtrue );
	else if ( cls.realtime < sp.safeUntil )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 60, SCREEN_WIDTH, va( "%s: no fire for %i s", sp.safeUndocked ? "Just undocked" : "Out of hyperspace", ( sp.safeUntil - cls.realtime ) / 1000 + 1 ), cyan, cls.menuFont, 0.6f, qtrue, qtrue );
	else if ( SP_NearestStation( sp.pos, qtrue ) && Distance( sp.pos, SP_NearestStation( sp.pos, qtrue )->pos ) < SP_DockReach( SP_NearestStation( sp.pos, qtrue ) ) )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 60, SCREEN_WIDTH, sp.speed < SP_DOCK_SPEED ? va( "%s: dock at the station", SPK_Name( SPK_DOCK ) ) : "Slow down to dock", cyan, cls.menuFont, 0.6f, qtrue, qtrue );
	if ( sp.jumpAt )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f - 40, SCREEN_WIDTH, "Hyperspace", white, cls.menuFont, 0.9f, qtrue, qtrue );

	SP_DrawRadar();

	// your character, left on the ground: hurt or moved
	{
		const int health = cl.snap.ps.stats[STAT_HEALTH];

		// health over 100 ticks down by itself after a spawn: only a fall below where it was, or below 100, is a hurt
		const qboolean hurt = (qboolean)( health < Q_min( sp.groundHealth, 100 ) - 2 );

		if ( hurt || Distance( cl.snap.ps.origin, sp.groundOrigin ) > 64.0f )
			WG_TypedText( 0, 44, SCREEN_WIDTH, va( "^1Your character on the ground: %s", hurt ? "hurt" : "moved" ),
				red, cls.menuFont, 0.65f, qtrue, qtrue );
	}

	WG_TypedText( 8, SCREEN_HEIGHT - 14, SCREEN_WIDTH - 16, SB_IsOpen()
		? va( "Building: W/A/S/D fly   Space/C up/down   Shift faster   Ctrl slower   Right mouse look   Mouse1 place   Wheel nearer/farther   %s or Esc back to the ship",
			SPK_Name( SPK_BUILD ) )
		: SP_HelpLine(), dim, cls.menuFont, 0.36f, qfalse, qtrue );
	SP_DrawMap();
	if ( SG_IsOpen() )
		SG_Draw();
	else
		SB_Draw();
}

/*
===============================================================================

Space where a ship map's sky is, from where its ship is

===============================================================================
*/

// a direction on the map, as it points from the ship in space
static void SP_MapToShip( const vec3_t v, const vec3_t shipAxis[3], vec3_t out ) {
	const float y = DEG2RAD( sp.mapShip->helmYaw ), c = cosf( y ), sn = sinf( y );
	const float f = v[0] * c + v[1] * sn, l = -v[0] * sn + v[1] * c, u = v[2];

	for ( int k = 0; k < 3; k++ )
		out[k] = f * shipAxis[0][k] + l * shipAxis[1][k] + u * shipAxis[2][k];
}

void CL_Space_SkyScene( const refdef_t *fd ) {
	refdef_t sky;
	vec3_t shipPos, shipAng, shipAxis[3], cam, eye;
	qboolean have = qfalse;

	if ( !re->ext.SkySceneMark || !re->ext.RenderSkyScene )
		return;
	if ( sp.mode != SP_ABOARD || SP_ViewOurs() || !sp.mapShip ) {
		if ( sp.skyShown ) {
			re->ext.RenderSkyScene( NULL );
			sp.skyShown = qfalse;
		}
		return;
	}
	if ( fd->rdflags & ( RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL | RDF_AUTOMAP ) )
		return;

	// where the ship is: ours at the helm, else as C1B3R says it
	if ( sp.atHelm ) {
		VectorCopy( sp.pos, shipPos );
		VectorCopy( sp.ang, shipAng );
		have = qtrue;
	} else {
		auto it = sp.others.find( sp.id );

		if ( it != sp.others.end() )
			have = SP_OtherAt( it->second, shipPos, shipAng );
	}
	if ( !have )
		return;
	AnglesToAxis( shipAng, shipAxis );

	// the camera: the eye on the map, from the helm, carried to the ship's place and facing
	VectorSubtract( fd->vieworg, sp.mapShip->helmOrg, eye );
	SP_MapToShip( eye, shipAxis, cam );
	VectorAdd( cam, shipPos, cam );
	sky = *fd;
	VectorClear( sky.vieworg );
	for ( int i = 0; i < 3; i++ )
		SP_MapToShip( fd->viewaxis[i], shipAxis, sky.viewaxis[i] );
	memset( sky.areamask, 0, sizeof( sky.areamask ) );

	// the sky and the planet; then the station and the other ships over them, keeping their colour
	re->ext.SkySceneMark();
	SP_AddBackground( cam );
	re->ext.RenderSkyScene( &sky );
	SPP_RenderPlanets( sp.sector, cam, &sky, NULL, vec3_origin, qtrue );
	re->ext.SkySceneMark();
	SP_AddObjects( cam, sp.atHelm ? -1 : sp.id );
	sky.rdflags |= RDF_SKYKEEPCOLOR;
	re->ext.RenderSkyScene( &sky );
	sp.skyShown = qtrue;
}

void CL_Space_RendererRestarted( void ) {
	sp.hudFont = 0;
	SPP_Forget();
	SG_Forget();
	SM_Forget();
	SLK_Forget();
	if ( sp.contentKnown )
		SP_Register();
	sp.skyShown = qfalse;
}

void CL_Space_Init( void ) {
	CL_SpaceKeys_Init();
	sp.mode = SP_OFF;
	sp.contentKnown = qfalse;
}

/*
===============================================================================

For the build mode (cl_spacebuild.cpp)

===============================================================================
*/

spSector_t *SPB_Sector( void ) {
	return ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) ? sp.sector : NULL;
}

std::map<std::string, spSector_t> &SPB_Sectors( void ) {
	return sp.sectors;
}

std::map<std::string, spFaction_t> &SPB_Factions( void ) {
	return sp.factions;
}

void SPB_GalaxyNow( sgNow_t &now ) {
	now.here = sp.sector;
	now.dest = sp.hyperDest;
	now.state = sp.hyperState;
	now.done = sp.hyperState == 1 ? Com_Clamp( 0.0f, 1.0f, 1.0f - SP_HyperLeft() / (float)Q_max( 1, sp.hyperTotal ) ) : 1.0f;
	now.docked = sp.docked;
	now.jumping = (qboolean)( sp.jumpAt != 0 );
}

void SPB_HyperAsk( const char *sector ) {
	if ( sector[0] )
		SP_HyperAsk( sector );
	else
		CL_SpaceNet_Hyper( "" );
}

const std::vector<spCatalog_t> &SPB_Catalog( void ) {
	return sp.catalog;
}

const spCatalog_t *SPB_CatalogEntry( const std::string &path ) {
	for ( const spCatalog_t &c : sp.catalog ) {
		if ( !Q_stricmp( c.path.c_str(), path.c_str() ) )
			return &c;
	}
	return NULL;
}

// a station's, an asteroid's or debris' model, and its other parts when it's in several
void SPB_AddThingModel( const spThing_t &t, const vec3_t pos, const vec3_t ang, float scale, const vec3_t cam, int alpha ) {
	SP_AddModelA( t.hModel, pos, ang, scale, cam, alpha );
	for ( qhandle_t h : t.hParts )
		SP_AddModelA( h, pos, ang, scale, cam, alpha );
}

void SPB_Ships( std::vector<std::string> &ids, std::vector<std::string> &names ) {
	ids.clear();
	names.clear();
	for ( auto &it : sp.ships ) {
		if ( !it.second.map.empty() )
			continue;
		ids.push_back( it.first );
		names.push_back( it.second.name );
	}
}

qboolean SPB_Pose( vec3_t pos, vec3_t ang, vec3_t axis[3] ) {
	if ( !SP_Piloting() )
		return qfalse;
	VectorCopy( sp.pos, pos );
	VectorCopy( sp.ang, ang );
	AxisCopy( sp.axis, axis );
	return qtrue;
}

void SPB_AddModel( qhandle_t model, const vec3_t pos, const vec3_t ang, float scale, const vec3_t cam, int alpha ) {
	SP_AddModelA( model, pos, ang, scale, cam, alpha );
}

void SPB_AddFar( const vec3_t at, float size, qhandle_t shader, const vec3_t cam, int alpha ) {
	const byte rgba[4] = { 255, 255, 255, (byte)Com_Clampi( 0, 255, alpha ) };

	SP_AddFar( at, size, shader, cam, rgba );
}

void SPB_AddMarker( const vec3_t at, float radius, const vec3_t cam, const byte *rgba ) {
	SP_AddSprite( at, cam, radius, sp.hFlash, rgba );
}

void SPB_Message( const char *text ) {
	SP_Message( text );
}

void SPB_Refresh( void ) {
	if ( sp.sector )
		SP_AskSector( sp.sector->id, -2 - ( cls.realtime & 0xffff ) );
}

qboolean SPB_OtherPose( int id, vec3_t pos, vec3_t ang, float *speed ) {
	auto it = sp.others.find( id );

	if ( it == sp.others.end() || !SP_OtherAt( it->second, pos, ang ) )
		return qfalse;
	if ( speed )
		*speed = it->second.count ? VectorLength( it->second.st[it->second.head].vel ) : 0.0f;
	return qtrue;
}

void SPB_SkyVec( float s, float t, int face, vec3_t out ) {
	SP_SkyVec( s, t, face, 1.0f, out );
}

void SPB_AddSprite( const vec3_t at, const vec3_t cam, float radius, qhandle_t shader, const byte *rgba ) {
	SP_AddSprite( at, cam, radius, shader, rgba );
}

void SPB_AddSpriteTurned( const vec3_t at, const vec3_t cam, float radius, qhandle_t shader, const byte *rgba, float rotation ) {
	SP_AddSpriteEx( at, cam, radius, shader, rgba, rotation, 0.0f );
}

void SPB_Halt( void ) {
	sp.throttle = 0.0f;
	sp.course = 0;
	sp.pendingYaw = sp.pendingPitch = 0.0f;
	SPB_Follow( qfalse );
}

qboolean SPB_View( vec3_t cam, vec3_t axis[3], float *fovX, float *fovY ) {
	if ( !SP_ViewOurs() || !sp.sector )
		return qfalse;
	VectorCopy( sp.camPos, cam );
	AxisCopy( sp.camAxis, axis );
	*fovX = sp.fovX;
	*fovY = sp.fovY;
	return qtrue;
}

qboolean SPB_MapOpen( void ) {
	return sp.mapOpen;
}

void SPB_MapShips( std::vector<smShip_t> &out ) {
	static const vec4_t player = { 0.4f, 1.0f, 0.5f, 0.95f }, white = { 1.0f, 1.0f, 1.0f, 1.0f };
	vec3_t pos, ang;
	smShip_t s;

	out.clear();
	for ( auto &it : sp.others ) {
		if ( it.first == sp.id || !SP_OtherAt( it.second, pos, ang ) )
			continue;
		s.id = it.first;
		VectorCopy( pos, s.pos );
		s.yaw = ang[YAW];
		s.speed = it.second.count ? VectorLength( it.second.st[it.second.head].vel ) : 0.0f;
		memcpy( s.color, SP_NpcColor( it.second ) ? SP_NpcColor( it.second ) : player, sizeof( vec4_t ) );
		s.name = SP_OtherName( it.second );
		s.me = qfalse;
		s.target = (qboolean)( it.first == sp.target );
		s.wingmate = it.second.wingmate;
		s.kind = it.second.kind;
		out.push_back( s );
	}
	// us: the ship flown, or the one we're aboard
	if ( SP_Piloting() ) {
		VectorCopy( sp.pos, pos );
		VectorCopy( sp.ang, ang );
	} else {
		auto it = sp.others.find( sp.id );

		if ( it == sp.others.end() || !SP_OtherAt( it->second, pos, ang ) )
			return;
	}
	s.id = sp.id;
	VectorCopy( pos, s.pos );
	s.yaw = ang[YAW];
	s.speed = SP_Piloting() ? sp.speed : 0.0f;
	memcpy( s.color, white, sizeof( vec4_t ) );
	s.name = "You";
	s.me = qtrue;
	s.target = s.wingmate = qfalse;
	s.kind = 0;
	out.push_back( s );
}

int SPB_OwnId( void ) {
	return sp.id;
}

float SPB_Radius( void ) {
	return sp.ship ? sp.ship->radius : 300.0f;
}

void SPB_Follow( qboolean on ) {
	sp.course = on ? 4 : 0;
}

qboolean SPB_Following( void ) {
	return (qboolean)( sp.course == 4 );
}

const char *SPB_OtherName( int id ) {
	auto it = sp.others.find( id );

	return it == sp.others.end() ? "that ship" : SP_OtherName( it->second );
}

qboolean SPB_FreeFlight( void ) {
	return (qboolean)( sp.mode == SP_FLYING );
}

qboolean SPB_OwnPos( vec3_t out ) {
	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return qfalse;
	SP_OwnPos( out );
	return qtrue;
}

void SPB_CourseTo( const vec3_t at ) {
	VectorCopy( at, sp.coursePos );
	sp.course = 3;
}
