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
// The galaxy (S4): a sector's gates lead to other sectors. Flying into one asks C1B3R for the jump
// (over UDP, so it comes in step with the poses); its SECTOR answer puts the ship, and everyone
// aboard a map's ship, in the other sector beside the gate back, safe from fire for 10 s. F near a
// sector's station, slowly, docks (repaired, out of the fight); M shows the sector's map.

#include "cl_space.h"
#include <algorithm>
#include "cl_presence.h"
#include "cl_widgets.h"
#include <map>
#include <string>
#include <vector>

#define SP_NEAR			1400.0f		// nearer than this, drawn where it is
#define SP_FAR			1950.0f		// everything farther squeezed in before this
#define SP_BOX			900.0f		// the sky's polygons round the camera
#define SP_INTERP_MS	100			// other ships drawn this far behind
#define SP_EXTRAP_MS	250			// and run on at most this far past their last word
#define SP_GONE_MS		3000		// not in a snapshot this long: gone
#define SP_LOST_MS		3000		// C1B3R silent this long: "signal lost"
#define SP_GIVEUP_MS	15000		// and this long: back to the ground
#define SP_STATES		16
#define SP_PLANET_FRAMES	32
#define SP_BOLT_LIFE	2000		// ms a bolt is drawn (as long as C1B3R lets one fly)
#define SP_FLASH_MS		300			// a hit's flash
#define SP_BLAST_MS		1400		// a ship blown up
#define SP_TARGET_DOT	0.97f		// a ship within ~14 degrees of the nose is the target
#define SP_HYPER_MS		1800		// hyperspace's streaks at least this long
#define SP_JUMP_RETRY	700			// a jump asked again this often while unanswered
#define SP_JUMP_TRIES	4
#define SP_DOCK_SPEED	400.0f
#define SP_PUFFS		700			// smoke, fire, sparks and fireballs at once, at most
#define SP_DUST			90			// the specks of dust round the camera that show we move
#define SP_DUST_BOX		1200.0f		// half the size of the box they're in
#define SP_HEAT_COOLED	0.3f		// an overheated ship fires again from this (as C1B3R has it)
#define SP_HEAT_TRUST_MS	400		// after a shot of ours, C1B3R's heat may not have it yet

static const char *spFaces[6] = { "rt", "lf", "bk", "ft", "up", "dn" };	// the renderer's order: +X -X +Y -Y up down

typedef struct {
	float	v[4];					// x y z on the map, how near to man it
} spTurret_t;

typedef struct {
	std::string	id, name, model;
	float		scale, radius, maxSpeed, boost, accel, turnRate, rollRate, hull, shield;
	qhandle_t	hModel;
	std::string	map;				// a ship map: walked, flown from its helm
	vec3_t		helmOrg;			// the helm on the map, the yaw its nose points along, how near to take it
	float		helmYaw, helmRadius;
	float		weaponDamage, weaponSpeed, weaponRefire;	// no damage: unarmed
	float		heatShots, heatSeconds, heatDelay;	// the weapons' bar: shots from full, seconds back to full, ms before it starts
	std::vector<spTurret_t>	turrets;	// a ship map's turret spots
	std::string	engineSound, flybySound;	// its engine's hum (louder with the throttle), and as it passes near
	sfxHandle_t	sEngine, sFlyby;
} spShip_t;

typedef struct {
	std::string	id, to;				// the gate's id; the sector it leads to
	vec3_t		pos;
	float		radius;
} spGate_t;

typedef struct {
	std::string	id, name, sky, planet, station;
	std::vector<spGate_t>	gates;
	float		dockRadius;			// how near the station a ship docks; 0: none
	float		radius;
	vec3_t		planetOrg, stationOrg;
	float		planetRadius, stationYaw, stationScale;
	qhandle_t	hSky, hStation, planetFrame[SP_PLANET_FRAMES];
} spSector_t;

typedef struct {
	int		time;
	vec3_t	pos, ang, vel;
} spState_t;

typedef struct {
	spState_t	st[SP_STATES];
	int			count, head;			// head: the newest
	int			lastSeen;
	std::string	ship, name;
	float		hull, shield;			// 0 to 1
	int			kind;					// 0 a player's, 1 a passive NPC, 2 an aggressive one
} spOther_t;

typedef struct {
	vec3_t	pos, dir;
	float	speed;
	int		born;
	int		owner;
} spBolt_t;

typedef struct {
	vec3_t	pos;
	int		born;
	qboolean	blast;				// a ship blown up, else a hit's flash
} spFlash_t;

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
	qboolean	contentKnown;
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
	int			lastShot;
	float		heat;					// the weapons' bar, 0 to 1 (C1B3R's, run on between snapshots); -1 no weapon
	qboolean	overheated;				// at 0: nothing fires till it's back to SP_HEAT_COOLED
	std::vector<spBolt_t>	bolts;
	std::vector<spFlash_t>	flashes;
	int			turret;					// manning this turret of the map's ship (1 on), 0 none
	qboolean	attackHeld;
	int			target;					// the ship nearest the nose, -1 none
	float		fovX, fovY;				// the last view's, for the target box
	qhandle_t	hBoltCore, hBoltGlow, hFlash;
	sfxHandle_t	sFire, sHit, sBlast, sDebris;

	// the look of it: engines, smoke, fireballs, sparks, the dust we fly through
	std::vector<spPuff_t>	puffs;
	std::map<int, int>		smokeNext, flybyAt;	// a ship's next puff of smoke; when its fly-by was last heard
	int			ownSmokeNext;
	vec3_t		dust[SP_DUST];
	qboolean	dustSet;
	vec3_t		camPos, camAxis[3];		// the last view's, for the sounds
	int			viewTime, viewAt;		// the last view's time, and when (for fireballs' animations)
	qhandle_t	hExplosion[3], hSmoke, hEngine, hFire, hSpark, hShield;

	// the galaxy
	int			jumpAt, jumpTries;		// a jump asked for and not yet answered: when, how often
	std::string	jumpGate;
	int			hyperStart, hyperEnd;	// hyperspace's streaks
	int			lastJump;				// the number of the last SECTOR news taken
	int			safeUntil;				// out of hyperspace: no fire till then
	qboolean	docked;
	qboolean	mapOpen;
	int			course;					// the autopilot's heading: 1 the nearest gate, 2 the station, 0 off
	qhandle_t	hHyper, hGate;

	// the character left on the ground
	int			groundHealth;
	vec3_t		groundOrigin;

	char		message[160];
	int			messageTime;

	// the ship map we're on
	char		mapName[MAX_QPATH];
	spShip_t	*mapShip;
	int			nextPoll;
	int			pollAt, boardedAt;		// when the last look was asked for, and when we came aboard
	qboolean	atHelm, chase;			// flying the map's ship; the view from outside
	int			pendingRole;			// what the request on its way makes us: 1 crew, 2 the pilot
	qboolean	useHeld;
	qboolean	skyShown;
	int			nextContent;
} sp;

static httpRequest_t spContentHttp, spMapHttp, spLandHttp;

static qboolean SP_Piloting( void ) {
	return (qboolean)( sp.mode == SP_FLYING || ( sp.mode == SP_ABOARD && sp.atHelm ) );
}

// the view all ours: a free flight, or the helm's view from outside
static qboolean SP_ViewOurs( void ) {
	return (qboolean)( sp.mode == SP_FLYING || ( sp.mode == SP_ABOARD && sp.atHelm && sp.chase ) );
}

static void SP_Message( const char *text ) {
	Q_strncpyz( sp.message, text, sizeof( sp.message ) );
	sp.messageTime = cls.realtime;
	Com_Printf( "space: %s\n", text );
}

static qboolean SP_Held( int capKey, int lowKey ) {
	return (qboolean)( sp.held[capKey] || ( lowKey >= 0 && sp.held[lowKey] ) );
}

/*
===============================================================================

Content: C1B3R's ships and sectors

===============================================================================
*/

static void SP_Register( void ) {
	for ( auto &it : sp.ships )
		it.second.hModel = it.second.model.empty() ? 0 : re->RegisterModel( it.second.model.c_str() );
	for ( auto &it : sp.sectors ) {
		spSector_t &s = it.second;

		s.hSky = re->RegisterShader( s.sky.empty() ? "textures/skies/space" : s.sky.c_str() );
		s.hStation = s.station.empty() ? 0 : re->RegisterModel( s.station.c_str() );
		for ( int i = 0; i < SP_PLANET_FRAMES; i++ )
			s.planetFrame[i] = s.planet.empty() ? 0 : re->RegisterShaderNoMip( va( "%s%02i", s.planet.c_str(), i + 1 ) );
	}
	sp.hBoltCore = re->RegisterShader( "gfx/effects/sabers/red_line" );
	sp.hBoltGlow = re->RegisterShader( "gfx/effects/sabers/red_glow" );
	sp.hFlash = re->RegisterShader( "gfx/effects/sabers/orange_glow" );
	sp.sFire = S_RegisterSound( "sound/weapons/blaster/fire.mp3" );
	sp.sHit = S_RegisterSound( "sound/weapons/blaster/hit_wall.mp3" );
	sp.sBlast = S_RegisterSound( "sound/weapons/explosions/explosion_huge1.mp3" );
	sp.hHyper = re->RegisterShader( "gfx/effects/sabers/blue_line" );
	sp.hGate = re->RegisterShader( "gfx/effects/sabers/blue_glow" );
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
	}
}

// the content's lines: <ship|sector> <id> <key> <values...>, tab-separated
static void SP_ReadContent( const char *answer ) {
	const char *p = strchr( answer, '\n' );

	sp.ships.clear();
	sp.sectors.clear();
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
		if ( f[0] == "ship" ) {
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
				s.engineSound.clear();
				s.flybySound.clear();
				s.sEngine = s.sFlyby = 0;
				s.heatShots = 20.0f; s.heatSeconds = 4.0f; s.heatDelay = 500.0f;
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
			else if ( k == "map" && f.size() > 3 ) s.map = Q_strlwr( (char *)va( "%s", f[3].c_str() ) );
			else if ( k == "weapon" && f.size() > 5 ) {
				s.weaponDamage = (float)atof( f[3].c_str() );
				s.weaponSpeed = (float)atof( f[4].c_str() );
				s.weaponRefire = (float)atof( f[5].c_str() );
			} else if ( k == "engineSound" && f.size() > 3 ) {
				s.engineSound = f[3];
			} else if ( k == "flybySound" && f.size() > 3 ) {
				s.flybySound = f[3];
			} else if ( k == "heat" && f.size() > 5 && atof( f[3].c_str() ) >= 1.0 && atof( f[4].c_str() ) > 0.0 ) {
				s.heatShots = (float)atof( f[3].c_str() );
				s.heatSeconds = (float)atof( f[4].c_str() );
				s.heatDelay = (float)atof( f[5].c_str() );
			} else if ( k == "turret" && f.size() > 6 ) {
				spTurret_t t = { { (float)atof( f[3].c_str() ), (float)atof( f[4].c_str() ), (float)atof( f[5].c_str() ), (float)atof( f[6].c_str() ) } };

				s.turrets.push_back( t );
			}
			else if ( k == "helm" && f.size() > 7 ) {
				VectorSet( s.helmOrg, (float)atof( f[3].c_str() ), (float)atof( f[4].c_str() ), (float)atof( f[5].c_str() ) );
				s.helmYaw = (float)atof( f[6].c_str() );
				s.helmRadius = (float)atof( f[7].c_str() );
			}
		} else if ( f[0] == "sector" ) {
			spSector_t &s = sp.sectors[f[1]];

			if ( f.size() == 2 ) {
				s.id = f[1];
				s.name = f[1];
				s.radius = 40000.0f;
				s.planetRadius = 0.0f;
				s.stationScale = 1.0f;
				s.stationYaw = 0.0f;
				s.dockRadius = 0.0f;
				s.gates.clear();
				VectorClear( s.planetOrg );
				VectorClear( s.stationOrg );
				continue;
			}
			const std::string &k = f[2];

			if ( k == "name" && f.size() > 3 ) s.name = f[3];
			else if ( k == "sky" && f.size() > 3 ) s.sky = f[3];
			else if ( k == "radius" && f.size() > 3 ) s.radius = (float)atof( f[3].c_str() );
			else if ( k == "dock" && f.size() > 3 ) s.dockRadius = (float)atof( f[3].c_str() );
			else if ( k == "gate" && f.size() > 8 ) {
				spGate_t g;

				g.id = Q_strlwr( (char *)va( "%s", f[3].c_str() ) );
				g.to = Q_strlwr( (char *)va( "%s", f[4].c_str() ) );
				VectorSet( g.pos, (float)atof( f[5].c_str() ), (float)atof( f[6].c_str() ), (float)atof( f[7].c_str() ) );
				g.radius = (float)atof( f[8].c_str() );
				s.gates.push_back( g );
			}
			else if ( k == "planet" && f.size() > 7 ) {
				s.planet = f[3];
				VectorSet( s.planetOrg, (float)atof( f[4].c_str() ), (float)atof( f[5].c_str() ), (float)atof( f[6].c_str() ) );
				s.planetRadius = (float)atof( f[7].c_str() );
			} else if ( k == "station" && f.size() > 8 ) {
				s.station = f[3];
				VectorSet( s.stationOrg, (float)atof( f[4].c_str() ), (float)atof( f[5].c_str() ), (float)atof( f[6].c_str() ) );
				s.stationYaw = (float)atof( f[7].c_str() );
				s.stationScale = (float)atof( f[8].c_str() );
			}
		}
	}
	sp.contentKnown = qtrue;
	sp.mapShip = NULL;
	sp.mapName[0] = '\0';		// looked for again
	SP_Register();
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
	sp.wantShip = ship ? ship : "";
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
	Key_SetCatcher( Key_GetCatcher() & ~KEYCATCH_SPACE );
	sp.mode = SP_OFF;
	sp.atHelm = sp.chase = qfalse;
	sp.pendingRole = 0;
	sp.turret = 0;
	sp.target = -1;
	sp.jumpAt = 0;
	sp.docked = qfalse;
	sp.mapOpen = qfalse;
	sp.course = 0;
	sp.hyperEnd = 0;
	sp.others.clear();
	sp.bolts.clear();
	sp.flashes.clear();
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

void CL_Space_Launched( const char *sector, const char *ship, int id, const vec3_t pos, float yaw, qboolean docked, const char *name ) {
	auto sh = sp.ships.find( ship );
	auto se = sp.sectors.find( sector );

	if ( sh == sp.ships.end() || se == sp.sectors.end() ) {
		CL_SpaceNet_Leave( qtrue );
		SP_Stop();
		SP_Message( "C1B3R's ship or sector isn't one this game knows" );
		return;
	}
	sp.ship = &sh->second;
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
	sp.puffs.clear();
	sp.smokeNext.clear();
	sp.flybyAt.clear();
	sp.hull = sp.shield = 1.0f;
	sp.heat = sp.ship->weaponDamage > 0.0f ? 1.0f : -1.0f;
	sp.overheated = qfalse;
	sp.turret = 0;
	sp.target = -1;
	sp.jumpAt = 0;
	sp.lastJump = -1;
	sp.safeUntil = 0;
	sp.hyperEnd = 0;
	sp.docked = docked;
	sp.lastFrame = cls.realtime;
	sp.groundHealth = cl.snap.ps.stats[STAT_HEALTH];
	VectorCopy( cl.snap.ps.origin, sp.groundOrigin );
	memset( sp.held, 0, sizeof( sp.held ) );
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
				docked ? ": docked (F to undock)" : "" ) );
		}
		return;
	}
	sp.mode = SP_FLYING;
	Key_SetCatcher( Key_GetCatcher() | KEYCATCH_SPACE );
	if ( name && name[0] )
		SP_Message( va( "%s^7 (%s), %s%s", name, sp.ship->name.c_str(), sp.sector->name.c_str(), docked ? ": docked (F to undock)" : "" ) );
	else
		SP_Message( va( "%s, %s%s", sp.ship->name.c_str(), sp.sector->name.c_str(), docked ? ": docked (F to undock)" : "" ) );
}

void CL_Space_LaunchFailed( const char *why ) {
	const qboolean quiet = (qboolean)( sp.pendingRole == 1 );		// boarding by itself: no need to say

	if ( sp.mode == SP_LAUNCHING )
		sp.mode = SP_OFF;
	sp.pendingRole = 0;
	if ( !quiet )
		SP_Message( va( "not done: %s", why ) );
}

// a disconnect: the flight's gone with the session
void CL_Space_Ended( void ) {
	SP_Stop();
}

static void SP_TakeHelm( void ) {
	if ( !sp.mapShip ) {
		SP_Message( "this map isn't a ship" );
		return;
	}
	if ( SP_Piloting() || CL_SpaceNet_Busy() || !CL_Presence_Session() )
		return;
	sp.pendingRole = 2;
	CL_SpaceNet_Aboard( "/v2/space/helm", sp.mapName );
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

void CL_Space_Command( const char *what, const char *arg1, const char *arg2 ) {
	if ( !Q_stricmp( what, "launch" ) )
		SP_Launch( arg1, arg2 );
	else if ( !Q_stricmp( what, "leave" ) )
		SP_Leave();
	else if ( !Q_stricmp( what, "fire" ) && SP_Piloting() && sp.ship && sp.ship->weaponDamage > 0.0f ) {
		// one shot along the nose (Mouse1 holds the guns down), as the guns allow
		if ( !sp.docked && cls.realtime >= sp.safeUntil && cls.realtime - sp.lastShot >= (int)sp.ship->weaponRefire && SP_CanFire() ) {
			SP_Shot( sp.ship );
			CL_SpaceNet_Fire( sp.axis[0] );
			S_StartLocalSound( sp.sFire, CHAN_AUTO );
		}
	} else if ( !Q_stricmp( what, "throttle" ) && SP_Piloting() )
		sp.throttle = Com_Clamp( 0.0f, 1.0f, (float)atof( arg1 ) );
	else if ( !Q_stricmp( what, "view" ) && SP_Piloting() ) {
		if ( sp.mode == SP_ABOARD )
			sp.chase = (qboolean)!sp.chase;
		else
			sp.cockpit = (qboolean)!sp.cockpit;
	} else if ( !Q_stricmp( what, "helm" ) )
		SP_TakeHelm();
	else if ( !Q_stricmp( what, "dock" ) )
		SP_Dock();
	else if ( !Q_stricmp( what, "course" ) && SP_Piloting() ) {
		sp.course = !Q_stricmp( arg1, "station" ) ? 2 : !Q_stricmp( arg1, "gate" ) ? 1 : 0;
		SP_Message( sp.course == 2 ? "course set: the station" : sp.course == 1 ? "course set: the nearest gate" : "course off" );
	}
	else if ( !Q_stricmp( what, "map" ) && ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) )
		sp.mapOpen = (qboolean)!sp.mapOpen;
	else if ( !Q_stricmp( what, "land" ) )
		SP_Land();
	else if ( !Q_stricmp( what, "mark" ) ) {
		// for a ship file: where you stand on this map and the way you face, as its helm
		Com_Printf( "helm\t\t%.0f %.0f %.0f %.0f 48\n", cl.snap.ps.origin[0], cl.snap.ps.origin[1], cl.snap.ps.origin[2], cl.snap.ps.viewangles[YAW] );
		Com_Printf( "turret\t\t%.0f %.0f %.0f 48\n", cl.snap.ps.origin[0], cl.snap.ps.origin[1], cl.snap.ps.origin[2] );
		Com_Printf( "(on %s: the line you want goes in its ship file; 48 is how near it's taken)\n", sp.mapName[0] ? sp.mapName : "this map" );
	}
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

void CL_Space_Status( float hull, float shield, float heat, qboolean overheated ) {
	sp.hull = hull;
	sp.shield = shield;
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

void CL_Space_Bolt( int owner, const vec3_t pos, const vec3_t dir, float speed ) {
	spBolt_t b;

	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	VectorCopy( pos, b.pos );
	VectorCopy( dir, b.dir );
	b.speed = speed;
	b.born = cls.realtime;
	b.owner = owner;
	if ( sp.bolts.size() < 256 )
		sp.bolts.push_back( b );
	if ( owner != sp.id )
		SP_Sound( sp.sFire, pos, 4000.0f );
}

void CL_Space_Hit( int target, const vec3_t pos, qboolean down ) {
	spFlash_t f;

	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	VectorCopy( pos, f.pos );
	f.born = cls.realtime;
	f.blast = down;
	if ( sp.flashes.size() < 64 )
		sp.flashes.push_back( f );
	// the bolt that hit is spent: the nearest one drawn to where it hit
	if ( !down ) {
		int best = -1;
		float bestD = 1e9f;

		for ( size_t i = 0; i < sp.bolts.size(); i++ ) {
			const spBolt_t &b = sp.bolts[i];
			vec3_t at;
			float d;

			VectorMA( b.pos, b.speed * ( cls.realtime - b.born ) * 0.001f, b.dir, at );
			d = Distance( at, pos );
			if ( d < bestD ) {
				bestD = d;
				best = (int)i;
			}
		}
		if ( best >= 0 && bestD < 1500.0f )
			sp.bolts.erase( sp.bolts.begin() + best );
	}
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

void CL_Space_Roster( int id, const char *ship, const char *name, int kind ) {
	auto it = sp.others.find( id );

	if ( it != sp.others.end() ) {
		it->second.ship = ship;
		it->second.name = name;
		it->second.kind = kind;
	}
}

// out of hyperspace: another sector, where the ship is in it now
void CL_Space_Sector( int number, int id, const char *sector, const vec3_t pos, float yaw ) {
	auto se = sp.sectors.find( sector );

	if ( ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD ) || number == sp.lastJump || se == sp.sectors.end() )
		return;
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
	sp.puffs.clear();
	sp.smokeNext.clear();
	sp.flybyAt.clear();
	sp.target = -1;
	// the streaks run on a moment past the arrival (the crew's start now: they didn't ask)
	if ( !sp.jumpAt )
		sp.hyperStart = cls.realtime;
	sp.hyperEnd = Q_max( cls.realtime + 250, sp.hyperStart + SP_HYPER_MS );
	sp.jumpAt = 0;
	sp.course = 0;
	sp.safeUntil = cls.realtime + 10000;
	SP_Message( va( "%s: out of hyperspace, no fire either way for 10 seconds", sp.sector->name.c_str() ) );
}

void CL_Space_Docked( qboolean docked, int why ) {
	static const char *whys[] = { "", "", "too far from the station to dock", "too fast to dock: slow down", "there's no station to dock at here" };

	if ( sp.mode != SP_FLYING && sp.mode != SP_ABOARD )
		return;
	if ( docked != sp.docked )
		SP_Message( docked ? "docked at the station: repaired. F to undock" : "undocked" );
	else if ( why > 0 && why < (int)ARRAY_LEN( whys ) )
		SP_Message( whys[why] );
	sp.docked = docked;
	if ( docked ) {
		sp.throttle = sp.speed = 0.0f;
		VectorClear( sp.vel );
	}
}

static void SP_Dock( void ) {
	if ( !SP_Piloting() ) {
		SP_Message( "only from the helm, or in a ship of your own" );
		return;
	}
	if ( !sp.docked && sp.sector && sp.sector->dockRadius > 0.0f
		&& Distance( sp.pos, sp.sector->stationOrg ) > sp.sector->dockRadius * 1.2f + ( sp.ship ? sp.ship->radius : 0.0f ) ) {
		SP_Message( "fly to the station first (it's on the sector map: M)" );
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
	if ( sp.course == 2 ) {
		VectorCopy( sp.sector->stationOrg, target );
	} else {
		for ( const spGate_t &g : sp.sector->gates ) {
			const float d = Distance( g.pos, sp.pos );

			if ( d < best ) {
				best = d;
				VectorCopy( g.pos, target );
			}
		}
		if ( best >= 1e30f ) {
			sp.course = 0;
			return;
		}
	}
	VectorSubtract( target, sp.pos, rel );
	{
		const float f = DotProduct( rel, sp.axis[0] ), l = DotProduct( rel, sp.axis[1] ), u = DotProduct( rel, sp.axis[2] );

		sp.pendingYaw = RAD2DEG( atan2f( l, f ) );
		sp.pendingPitch = -RAD2DEG( atan2f( u, sqrtf( f * f + l * l ) ) );
	}
}

static void SP_Fly( float dt ) {
	const spShip_t *s = sp.ship;
	const qboolean boost = (qboolean)( sp.held[A_SHIFT] || sp.held[A_SHIFT2] );
	float turn = s->turnRate * dt, take, target;

	// the mouse's turn, at most the ship's rate (the rest waits); yaw about the ship's up, pitch its left
	take = Com_Clamp( -turn, turn, sp.pendingYaw );
	sp.pendingYaw -= take;
	SP_Turn( 2, take );
	take = Com_Clamp( -turn, turn, sp.pendingPitch );
	sp.pendingPitch -= take;
	SP_Turn( 1, take );
	// roll: A and D
	if ( SP_Held( A_CAP_A, A_LOW_A ) )
		SP_Turn( 0, -s->rollRate * dt );
	if ( SP_Held( A_CAP_D, A_LOW_D ) )
		SP_Turn( 0, s->rollRate * dt );
	SP_AxisAngles();
	// what the mouse asked more than a second's turn is let go
	sp.pendingYaw = Com_Clamp( -s->turnRate, s->turnRate, sp.pendingYaw );
	sp.pendingPitch = Com_Clamp( -s->turnRate, s->turnRate, sp.pendingPitch );

	// throttle: W and S; X stops
	if ( SP_Held( A_CAP_W, A_LOW_W ) )
		sp.throttle = Com_Clamp( 0.0f, 1.0f, sp.throttle + 0.6f * dt );
	if ( SP_Held( A_CAP_S, A_LOW_S ) )
		sp.throttle = Com_Clamp( 0.0f, 1.0f, sp.throttle - 0.6f * dt );
	if ( SP_Held( A_CAP_X, A_LOW_X ) )
		sp.throttle = 0.0f;
	target = sp.throttle * s->maxSpeed * ( boost && sp.throttle > 0.0f ? s->boost : 1.0f );
	if ( sp.speed < target )
		sp.speed = Q_min( target, sp.speed + s->accel * dt );
	else
		sp.speed = Q_max( target, sp.speed - s->accel * 1.5f * dt );
	VectorScale( sp.axis[0], sp.speed, sp.vel );
	VectorMA( sp.pos, dt, sp.vel, sp.pos );

	// the sector's edge
	if ( sp.sector && VectorLength( sp.pos ) > sp.sector->radius * 0.995f ) {
		VectorNormalize( sp.pos );
		VectorScale( sp.pos, sp.sector->radius * 0.995f, sp.pos );
		sp.speed *= 0.5f;
		if ( cls.realtime - sp.messageTime > 3000 )
			SP_Message( "the sector's edge: turn back" );
	}
}

// the ship map we're on: which, whether its ship is in space, and aboard if so
static void SP_MapFrame( void ) {
	char map[MAX_QPATH];
	const char *session = CL_Presence_Session();

	// the content, once, to know which maps are ships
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
		for ( auto &it : sp.ships ) {
			if ( !it.second.map.empty() && it.second.map == map )
				sp.mapShip = &it.second;
		}
		sp.nextPoll = 0;
	}
	// (an answer asked for before we came aboard says nothing of now)
	if ( HTTP_Poll( &spMapHttp ) && spMapHttp.status == 200 && sp.mapShip && sp.pollAt >= sp.boardedAt ) {
		if ( !strncmp( spMapHttp.answer, "ok\tnone", 7 ) ) {
			if ( sp.mode == SP_ABOARD ) {
				CL_SpaceNet_Leave( qfalse );
				SP_Stop();
				SP_Message( va( "the %s has landed", sp.mapShip->name.c_str() ) );
			}
		} else if ( sp.mode == SP_OFF && !CL_SpaceNet_Busy() ) {
			// in space: aboard, as crew
			sp.pendingRole = 1;
			CL_SpaceNet_Aboard( "/v2/space/board", sp.mapName );
		}
	}
	if ( HTTP_Poll( &spLandHttp ) ) {
		if ( spLandHttp.status == 200 ) {
			CL_SpaceNet_Leave( qfalse );
			SP_Stop();
			SP_Message( "landed" );
		} else {
			SP_Message( spLandHttp.answer[0] ? spLandHttp.answer : "C1B3R didn't answer" );
		}
	}
	if ( sp.mapShip && session && cls.realtime >= sp.nextPoll && spMapHttp.state != HTTP_BUSY ) {
		std::string body = "{\"session\":";

		sp.nextPoll = cls.realtime + 3000;
		sp.pollAt = cls.realtime;
		CL_Presence_Json( body, session );
		body += ",\"map\":";
		CL_Presence_Json( body, sp.mapName );
		body += "}";
		CL_Presence_Post( &spMapHttp, "/v2/space/mapship", body );
	}
}

void CL_Space_Frame( void ) {
	static int lastCool;
	float dt;

	if ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD )
		SP_Cool( Q_min( 200, cls.realtime - lastCool ) );
	lastCool = cls.realtime;

	if ( HTTP_Poll( &spContentHttp ) ) {
		if ( spContentHttp.status == 200 && !strncmp( spContentHttp.answer, "ok", 2 ) ) {
			SP_ReadContent( spContentHttp.answer );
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
		if ( sp.jumpAt ) {
			// in hyperspace: no poses (they'd be the old sector's) till C1B3R answers
			if ( cls.realtime - sp.jumpAt > SP_JUMP_RETRY * sp.jumpTries ) {
				if ( sp.jumpTries >= SP_JUMP_TRIES ) {
					sp.jumpAt = 0;
					sp.hyperEnd = cls.realtime;
					SP_Message( "the gate didn't open" );
				} else {
					sp.jumpTries++;
					CL_SpaceNet_Jump( sp.jumpGate.c_str() );
				}
			}
		} else {
			CL_SpaceNet_SendPose( sp.pos, sp.ang, sp.vel, sp.throttle );
			// into a gate: the jump
			for ( const spGate_t &g : sp.sector ? sp.sector->gates : std::vector<spGate_t>() ) {
				auto to = sp.sectors.find( g.to );

				if ( !sp.docked && to != sp.sectors.end() && Distance( sp.pos, g.pos ) < g.radius ) {
					sp.jumpAt = sp.hyperStart = cls.realtime;
					sp.hyperEnd = cls.realtime + 60000;
					sp.jumpTries = 1;
					sp.jumpGate = g.id;
					CL_SpaceNet_Jump( g.id.c_str() );
					SP_Message( va( "into hyperspace: %s", to->second.name.c_str() ) );
					break;
				}
			}
		}
		if ( sp.held[A_MOUSE1] && sp.ship && sp.ship->weaponDamage > 0.0f && !sp.docked && cls.realtime >= sp.safeUntil
			&& cls.realtime - sp.lastShot >= (int)sp.ship->weaponRefire && SP_CanFire() ) {
			SP_Shot( sp.ship );
			CL_SpaceNet_Fire( sp.axis[0] );
			S_StartLocalSound( sp.sFire, CHAN_AUTO );
		}
	}
	// bolts past their life, flashes done
	for ( auto it = sp.bolts.begin(); it != sp.bolts.end(); ) {
		if ( cls.realtime - it->born > SP_BOLT_LIFE )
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

void CL_Space_KeyEvent( int key, qboolean down ) {
	if ( key < 0 || key >= MAX_KEYS )
		return;
	if ( !SP_Piloting() ) {
		sp.held[key] = qfalse;
		return;
	}
	sp.held[key] = down;
	if ( down && ( key == A_CAP_F || key == A_LOW_F ) )
		SP_Dock();
	if ( down && ( key == A_CAP_M || key == A_LOW_M ) )
		sp.mapOpen = (qboolean)!sp.mapOpen;
	if ( down && ( key == A_CAP_V || key == A_LOW_V ) ) {
		if ( sp.mode == SP_ABOARD )
			sp.chase = (qboolean)!sp.chase;
		else
			sp.cockpit = (qboolean)!sp.cockpit;
	}
}

void CL_Space_MouseEvent( int dx, int dy ) {
	if ( !SP_Piloting() )
		return;
	if ( abs( dx ) + abs( dy ) > 2 )
		sp.course = 0;		// the mouse takes over from the autopilot
	sp.pendingYaw -= dx * cl_sensitivity->value * m_yaw->value;
	sp.pendingPitch += dy * cl_sensitivity->value * m_pitch->value;
}

void CL_Space_Escape( void ) {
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

			cmd->forwardmove = cmd->rightmove = cmd->upmove = 0;
			cmd->buttons &= ~( BUTTON_ATTACK | BUTTON_ALT_ATTACK | BUTTON_USE );
			if ( attack && sp.mapShip->weaponDamage > 0.0f && cls.realtime - sp.lastShot >= (int)sp.mapShip->weaponRefire
				&& SP_CanFire() && it != sp.others.end() && SP_OtherAt( it->second, pos, ang ) ) {
				SP_Shot( sp.mapShip );
				AnglesToAxis( ang, axis );
				AngleVectors( cl.viewangles, fwd, NULL, NULL );
				SP_MapToShip( fwd, axis, dir );
				CL_SpaceNet_Fire( dir );
				S_StartLocalSound( sp.sFire, CHAN_AUTO );
			}
		}
		sp.useHeld = use;
		return;
	}
	if ( use && !sp.useHeld && sp.mapShip ) {
		const int t = SP_NearTurret();

		if ( sp.mapShip->helmRadius > 0.0f && Distance( cl.snap.ps.origin, sp.mapShip->helmOrg ) < sp.mapShip->helmRadius )
			SP_TakeHelm();
		else if ( t && sp.mode == SP_ABOARD ) {
			sp.turret = t;
			SP_Message( "at the turret: Attack fires, Use lets go" );
		}
	}
	sp.useHeld = use;
}

qboolean CL_Space_Hide2D( float x, float y, float w, float h ) {
	return SP_Piloting();
}

/*
===============================================================================

The view

===============================================================================
*/

// a point relative to the camera, drawn nearer and smaller when far: where, and the scale
static float SP_Squeeze( const vec3_t rel, vec3_t out ) {
	const float d = VectorLength( rel );
	float to;

	if ( d <= SP_NEAR ) {
		VectorCopy( rel, out );
		return 1.0f;
	}
	to = SP_NEAR + ( SP_FAR - SP_NEAR ) * ( 1.0f - expf( -( d - SP_NEAR ) / 30000.0f ) );
	VectorScale( rel, to / d, out );
	return to / d;
}

static void SP_AddModel( qhandle_t model, const vec3_t worldPos, const vec3_t angles, float scale, const vec3_t cam ) {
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
	ent.renderfx = RF_NOSHADOW;
	ent.shaderRGBA[0] = ent.shaderRGBA[1] = ent.shaderRGBA[2] = ent.shaderRGBA[3] = 255;
	re->AddRefEntityToScene( &ent );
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
static void SP_Camera( vec3_t org, vec3_t axis[3] ) {
	const float r = sp.ship ? sp.ship->radius : 128.0f;

	if ( sp.cockpit ) {
		VectorMA( sp.pos, r * 0.7f, sp.axis[0], org );
		VectorMA( org, r * 0.15f, sp.axis[2], org );
		AxisCopy( sp.axis, axis );
		return;
	}
	VectorMA( sp.pos, -r * 3.2f, sp.axis[0], org );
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

// the far things round the camera: the sector's sky and its planet
static void SP_AddBackground( const vec3_t cam ) {
	if ( !sp.sector )
		return;
	SP_AddBox( NULL, sp.sector->hSky );
	if ( sp.sector->planetFrame[0] && sp.sector->planetRadius > 0.0f ) {
		refEntity_t ent;
		vec3_t rel;
		const int frame = ( cls.realtime / 250 ) % SP_PLANET_FRAMES;

		memset( &ent, 0, sizeof( ent ) );
		ent.reType = RT_SPRITE;
		VectorSubtract( sp.sector->planetOrg, cam, rel );
		// at the far edge of what's drawn, as big on screen as it really is
		VectorNormalize( rel );
		VectorScale( rel, SP_FAR, ent.origin );
		ent.radius = sp.sector->planetRadius * SP_FAR / Q_max( 1.0f, Distance( sp.sector->planetOrg, cam ) );
		ent.customShader = sp.sector->planetFrame[frame] ? sp.sector->planetFrame[frame] : sp.sector->planetFrame[0];
		ent.shaderRGBA[0] = ent.shaderRGBA[1] = ent.shaderRGBA[2] = ent.shaderRGBA[3] = 255;
		re->AddRefEntityToScene( &ent );
	}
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
static void SP_AddEngine( const vec3_t pos, const vec3_t ang, const spShip_t *ship, float k, const vec3_t cam ) {
	vec3_t fwd, stern, tail;
	const qboolean boost = (qboolean)( k > 1.02f );
	const float g = Com_Clamp( 0.0f, 1.0f, k );
	const byte glow[4] = { 255, (byte)( boost ? 220 : 150 + 60 * g ), (byte)( boost ? 200 : 90 + 60 * g ), 255 };
	const byte jet[4] = { (byte)( 120 + 100 * g ), (byte)( 70 + 80 * g ), (byte)( 40 + 60 * g ), 255 };

	if ( !ship || ship->radius <= 0.0f )
		return;
	AngleVectors( ang, fwd, NULL, NULL );
	VectorMA( pos, -ship->radius * 0.8f, fwd, stern );
	SP_AddSprite( stern, cam, ship->radius * ( 0.18f + 0.22f * g + ( boost ? 0.12f : 0.0f ) ), sp.hEngine, glow );
	if ( g > 0.05f ) {
		VectorMA( stern, -ship->radius * ( 0.4f + 1.4f * g + ( boost ? 0.8f : 0.0f ) ), fwd, tail );
		SP_AddLine( stern, tail, cam, ship->radius * ( 0.12f + 0.1f * g ), sp.hEngine, jet );
	}
}

// specks of dust round the camera, streaking past as we fly: what shows we move, out here
static void SP_AddDust( const vec3_t cam ) {
	vec3_t vel, dir;
	float speed, top;

	if ( !SP_Piloting() || sp.jumpAt || !sp.ship )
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

// the sector's gates, and hyperspace's streaks past the camera
static void SP_AddGalaxy( const vec3_t cam ) {
	static const byte gateOuter[4] = { 80, 140, 255, 255 }, gateInner[4] = { 200, 230, 255, 255 };
	vec3_t fwd, right, up;

	if ( sp.sector ) {
		for ( const spGate_t &g : sp.sector->gates ) {
			const float pulse = 0.85f + 0.15f * sinf( cls.realtime * 0.003f );

			SP_AddSprite( g.pos, cam, g.radius * pulse, sp.hGate, gateOuter );
			SP_AddSprite( g.pos, cam, g.radius * 0.4f, sp.hGate, gateInner );
		}
	}
	if ( cls.realtime >= sp.hyperEnd || !SP_ShipForward( fwd ) )
		return;
	PerpendicularVector( right, fwd );
	CrossProduct( fwd, right, up );
	{
		const float t = ( cls.realtime - sp.hyperStart ) * 0.001f;
		const float fade = Com_Clamp( 0.0f, 1.0f, ( sp.hyperEnd - cls.realtime ) / 300.0f );
		const float len = Q_min( 1500.0f, 100.0f + t * 2500.0f );
		const byte c = (byte)( 255 * fade ), rgba[4] = { c, c, c, c };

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
	static const byte boltCore[4] = { 255, 255, 255, 255 }, boltGlow[4] = { 255, 60, 40, 255 };

	for ( const spBolt_t &b : sp.bolts ) {
		const float t = ( cls.realtime - b.born ) * 0.001f;
		vec3_t head, tail;

		VectorMA( b.pos, b.speed * t, b.dir, head );
		VectorMA( head, -Q_min( 220.0f, b.speed * t ), b.dir, tail );
		SP_AddLine( head, tail, cam, 10.0f, sp.hBoltGlow, boltGlow );
		SP_AddLine( head, tail, cam, 3.0f, sp.hBoltCore, boltCore );
	}
	SP_AddPuffs( cam );
	SP_AddDust( cam );
	for ( const spFlash_t &f : sp.flashes ) {
		const float life = f.blast ? SP_BLAST_MS : SP_FLASH_MS;
		const float k = Com_Clamp( 0.0f, 1.0f, ( cls.realtime - f.born ) / life );
		const byte a = (byte)( 255 * ( 1.0f - k ) );
		const byte rgba[4] = { a, (byte)( a * ( f.blast ? 0.6f : 0.85f ) ), (byte)( a * 0.3f ), a };

		SP_AddSprite( f.pos, cam, f.blast ? 150.0f + 650.0f * k : 60.0f + 60.0f * k, sp.hFlash, rgba );
		if ( f.blast )
			SP_AddSprite( f.pos, cam, 80.0f + 300.0f * k, sp.hFlash, rgba );
	}
}

// the station and the ships round the camera; skip: a ship not drawn (the one we're aboard)
static void SP_AddObjects( const vec3_t cam, int skip ) {
	if ( sp.sector && sp.sector->hStation ) {
		const vec3_t ang = { 0.0f, sp.sector->stationYaw, 0.0f };

		SP_AddModel( sp.sector->hStation, sp.sector->stationOrg, ang, sp.sector->stationScale, cam );
	}
	for ( auto &it : sp.others ) {
		const spOther_t &o = it.second;
		auto ship = sp.ships.find( o.ship.empty() ? "shuttle" : o.ship );
		vec3_t pos, ang;

		if ( it.first == skip || ship == sp.ships.end() || !SP_OtherAt( o, pos, ang ) )
			continue;
		SP_AddModel( ship->second.hModel, pos, ang, ship->second.scale, cam );
		{
			const spState_t &st = o.st[o.head];
			const float speed = VectorLength( st.vel );

			SP_AddEngine( pos, ang, &ship->second, ship->second.maxSpeed > 0 ? speed / ship->second.maxSpeed : 0.0f, cam );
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
	VectorClear( view.vieworg );
	VectorCopy( cam, sp.camPos );
	AxisCopy( view.viewaxis, sp.camAxis );
	sp.viewTime = fd->time;
	sp.viewAt = cls.realtime;

	// first the sky and the planet, as far as anything can be; then the station and the ships, over it
	re->ClearScene();
	SP_AddBackground( cam );
	re->RenderScene( &view );
	re->ClearScene();
	SP_AddObjects( cam, -1 );
	if ( ( sp.mode == SP_ABOARD || !sp.cockpit ) && sp.ship ) {
		SP_AddModel( sp.ship->hModel, sp.pos, sp.ang, sp.ship->scale, cam );
		SP_AddEngine( sp.pos, sp.ang, sp.ship, sp.ship->maxSpeed > 0 ? sp.speed / sp.ship->maxSpeed : 0.0f, cam );
	}
	// our own ship's smoke, seen from behind or from the cockpit (it streams past)
	if ( sp.ship && SP_Piloting() )
		SP_Smoke( &sp.ownSmokeNext, sp.pos, sp.vel, sp.ship->radius, sp.hull );
	re->RenderScene( &view );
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

// an NPC's colour (aggressive red, passive yellow), or NULL for a player's ship
static const float *SP_NpcColor( const spOther_t &o ) {
	static const vec4_t hostile = { 1.0f, 0.25f, 0.2f, 0.95f }, passive = { 1.0f, 0.85f, 0.25f, 0.95f };

	return o.kind == 2 ? hostile : o.kind == 1 ? passive : NULL;
}

static const char *SP_OtherName( const spOther_t &o ) {
	const char *name = o.name.empty() ? "A ship" : o.name.c_str();

	return o.kind ? va( "%s (NPC)", name ) : name;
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

// the ship nearest our nose: a box round it, its name, hull and shield
static void SP_DrawTarget( void ) {
	static const vec4_t box = { 1.0f, 0.45f, 0.3f, 0.9f }, dim = { 0.9f, 0.8f, 0.75f, 0.85f };
	static const vec4_t green = { 0.4f, 1.0f, 0.5f, 0.9f }, blue = { 0.35f, 0.55f, 1.0f, 0.9f };
	vec3_t cam, axis[3], pos, ang, rel;
	float best = SP_TARGET_DOT, x, y, size, d;

	sp.target = -1;
	if ( !SP_ViewOurs() && !( sp.mode == SP_ABOARD && sp.atHelm ) )
		return;
	for ( auto &it : sp.others ) {
		float dot;

		if ( it.first == sp.id || !SP_OtherAt( it.second, pos, ang ) )
			continue;
		VectorSubtract( pos, sp.pos, rel );
		d = VectorNormalize( rel );
		dot = DotProduct( rel, sp.axis[0] );
		if ( d < 30000.0f && dot > best ) {
			best = dot;
			sp.target = it.first;
		}
	}
	if ( sp.target < 0 || !SP_ViewOurs() || sp.fovX <= 0.0f )
		return;
	{
		const spOther_t &o = sp.others[sp.target];
		auto ship = sp.ships.find( o.ship.empty() ? "shuttle" : o.ship );
		const float radius = ship != sp.ships.end() ? ship->second.radius : 128.0f;
		float fwd, side, up;

		SP_Camera( cam, axis );
		SP_OtherAt( o, pos, ang );
		VectorSubtract( pos, cam, rel );
		fwd = DotProduct( rel, axis[0] );
		side = DotProduct( rel, axis[1] );
		up = DotProduct( rel, axis[2] );
		if ( fwd < 1.0f )
			return;
		x = SCREEN_WIDTH * 0.5f * ( 1.0f - side / ( fwd * tanf( DEG2RAD( sp.fovX * 0.5f ) ) ) );
		y = SCREEN_HEIGHT * 0.5f * ( 1.0f - up / ( fwd * tanf( DEG2RAD( sp.fovY * 0.5f ) ) ) );
		size = Com_Clamp( 10.0f, 120.0f, radius / ( fwd * tanf( DEG2RAD( sp.fovX * 0.5f ) ) ) * SCREEN_WIDTH * 0.5f );
		d = VectorLength( rel );
		SCR_FillRect( x - size, y - size, size * 0.5f, 1, box );
		SCR_FillRect( x + size * 0.5f, y - size, size * 0.5f, 1, box );
		SCR_FillRect( x - size, y + size, size * 0.5f, 1, box );
		SCR_FillRect( x + size * 0.5f, y + size, size * 0.5f, 1, box );
		SCR_FillRect( x - size, y - size, 1, size * 0.5f, box );
		SCR_FillRect( x - size, y + size * 0.5f, 1, size * 0.5f, box );
		SCR_FillRect( x + size, y - size, 1, size * 0.5f, box );
		SCR_FillRect( x + size, y + size * 0.5f, 1, size * 0.5f + 1, box );
		WG_TypedText( x - 80, y + size + 4, 160, va( "%s  %i", SP_OtherName( o ), (int)d ), SP_NpcColor( o ) ? SP_NpcColor( o ) : dim, cls.menuFont, 0.5f, qtrue, qtrue );
		SP_Bar( x - 30, y + size + 16, 60, 3, o.hull, green );
		SP_Bar( x - 30, y + size + 20, 60, 3, o.shield, blue );
	}
}

// a spot on the sector map
static void SP_MapSpot( float cx, float cy, float sc, const vec3_t pos, float size, const float *color ) {
	SCR_FillRect( cx + pos[0] * sc - size * 0.5f, cy - pos[1] * sc - size * 0.5f, size, size, color );
}

// the sector from above: its edge, planet, station, gates (and where they lead), ships, us
static void SP_DrawMap( void ) {
	static const vec4_t back = { 0.0f, 0.03f, 0.08f, 0.85f }, edge = { 0.3f, 0.85f, 1.0f, 0.5f };
	static const vec4_t white = { 1.0f, 1.0f, 1.0f, 0.95f }, dim = { 0.7f, 0.8f, 0.9f, 0.85f };
	static const vec4_t gate = { 0.45f, 0.65f, 1.0f, 1.0f }, planet = { 0.8f, 0.65f, 0.4f, 0.9f };
	static const vec4_t station = { 0.9f, 0.9f, 0.9f, 0.9f }, ship = { 0.4f, 1.0f, 0.5f, 0.9f };
	const float cx = SCREEN_WIDTH * 0.5f, cy = SCREEN_HEIGHT * 0.5f, half = 170.0f;
	vec3_t me, meAng, pos, ang;
	float sc;

	if ( !sp.mapOpen || !sp.sector )
		return;
	sc = ( half - 14.0f ) / Q_max( 1.0f, sp.sector->radius );
	SCR_FillRect( cx - half, cy - half, half * 2, half * 2, back );
	WG_TypedText( cx - half, cy - half + 4, half * 2, sp.sector->name.c_str(), white, cls.menuFont, 0.7f, qtrue, qtrue );
	for ( int i = 0; i < 96; i++ ) {
		const float a = i * ( 2.0f * M_PI / 96.0f );

		SCR_FillRect( cx + cosf( a ) * ( half - 14 ) - 0.5f, cy + sinf( a ) * ( half - 14 ) - 0.5f, 1.5f, 1.5f, edge );
	}
	if ( sp.sector->planetRadius > 0.0f ) {
		// far past the edge, as planets are: a mark at the edge the way it lies
		vec3_t at;
		const float d = sqrtf( sp.sector->planetOrg[0] * sp.sector->planetOrg[0] + sp.sector->planetOrg[1] * sp.sector->planetOrg[1] );

		VectorCopy( sp.sector->planetOrg, at );
		if ( d > sp.sector->radius && d > 0.0f )
			VectorScale( at, sp.sector->radius / d, at );
		SP_MapSpot( cx, cy, sc, at, 9, planet );
		WG_TypedText( cx + at[0] * sc + 7, cy - at[1] * sc - 5, 100, "Planet", planet, cls.menuFont, 0.45f, qfalse, qtrue );
	}
	if ( sp.sector->hStation ) {
		SP_MapSpot( cx, cy, sc, sp.sector->stationOrg, 6, station );
		WG_TypedText( cx + sp.sector->stationOrg[0] * sc + 6, cy - sp.sector->stationOrg[1] * sc - 5, 120,
			sp.sector->dockRadius > 0.0f ? "Station (F: dock)" : "Station", dim, cls.menuFont, 0.45f, qfalse, qtrue );
	}
	for ( const spGate_t &g : sp.sector->gates ) {
		auto to = sp.sectors.find( g.to );

		SP_MapSpot( cx, cy, sc, g.pos, 7, gate );
		WG_TypedText( cx + g.pos[0] * sc + 6, cy - g.pos[1] * sc - 5, 140,
			va( "Gate: %s", to != sp.sectors.end() ? to->second.name.c_str() : g.to.c_str() ), gate, cls.menuFont, 0.45f, qfalse, qtrue );
	}
	for ( auto &it : sp.others ) {
		if ( it.first != sp.id && SP_OtherAt( it.second, pos, ang ) )
			SP_MapSpot( cx, cy, sc, pos, 3, SP_NpcColor( it.second ) ? SP_NpcColor( it.second ) : ship );
	}
	// us, and the way we're going
	if ( SP_Piloting() ) {
		VectorCopy( sp.pos, me );
		VectorCopy( sp.ang, meAng );
	} else {
		auto it = sp.others.find( sp.id );

		if ( it == sp.others.end() || !SP_OtherAt( it->second, me, meAng ) )
			return;
	}
	SP_MapSpot( cx, cy, sc, me, 5, white );
	for ( int i = 1; i <= 4; i++ ) {
		const float yaw = DEG2RAD( meAng[YAW] );

		SCR_FillRect( cx + me[0] * sc + cosf( yaw ) * i * 3 - 0.75f, cy - me[1] * sc - sinf( yaw ) * i * 3 - 0.75f, 1.5f, 1.5f, white );
	}
	WG_TypedText( cx - half, cy + half - 14, half * 2, "M: close the map", dim, cls.menuFont, 0.45f, qtrue, qtrue );
}

void CL_Space_Draw( void ) {
	static const vec4_t white = { 1.0f, 1.0f, 1.0f, 0.95f }, dim = { 0.7f, 0.8f, 0.9f, 0.85f };
	static const vec4_t cyan = { 0.3f, 0.85f, 1.0f, 0.9f }, blue = { 0.35f, 0.55f, 1.0f, 0.9f };
	static const vec4_t green = { 0.4f, 1.0f, 0.5f, 0.9f }, red = { 1.0f, 0.3f, 0.25f, 0.95f };
	const float cx = SCREEN_WIDTH * 0.5f;

	// out of hyperspace: a flash
	if ( ( sp.mode == SP_FLYING || sp.mode == SP_ABOARD ) && !sp.jumpAt && cls.realtime < sp.hyperEnd + 400 && cls.realtime > sp.hyperEnd - 150 ) {
		const vec4_t flash = { 0.85f, 0.92f, 1.0f, 0.8f * Com_Clamp( 0.0f, 1.0f, ( sp.hyperEnd + 400 - cls.realtime ) / 550.0f ) };

		SCR_FillRect( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, flash );
	}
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
				WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 40, SCREEN_WIDTH, "Use: take the helm", white, cls.menuFont, 0.65f, qtrue, qtrue );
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
			if ( sp.turret )
				WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 40, SCREEN_WIDTH, "Turret: Attack fires   Use lets go", dim, cls.menuFont, 0.55f, qtrue, qtrue );
		}
		return;
	}
	// the sector, and what was last said
	if ( sp.sector )
		WG_TypedText( 0, 8, SCREEN_WIDTH, sp.sector->name.c_str(), white, cls.menuFont, 0.8f, qtrue, qtrue );
	if ( sp.message[0] && cls.realtime - sp.messageTime < 4000 )
		WG_TypedText( 0, 28, SCREEN_WIDTH, sp.message, dim, cls.menuFont, 0.6f, qtrue, qtrue );
	if ( CL_SpaceNet_Silence() > SP_LOST_MS )
		WG_TypedText( 0, 120, SCREEN_WIDTH, "Signal lost...", red, cls.menuFont, 1.0f, qtrue, qtrue );

	// in the cockpit, where the nose points
	if ( sp.cockpit ) {
		SCR_FillRect( cx - 8, SCREEN_HEIGHT * 0.5f, 6, 1, cyan );
		SCR_FillRect( cx + 3, SCREEN_HEIGHT * 0.5f, 6, 1, cyan );
		SCR_FillRect( cx, SCREEN_HEIGHT * 0.5f - 8, 1, 6, cyan );
		SCR_FillRect( cx, SCREEN_HEIGHT * 0.5f + 3, 1, 6, cyan );
	}

	// speed and throttle, hull and shield
	if ( sp.ship ) {
		const float y = SCREEN_HEIGHT - 70;

		WG_TypedText( cx - 120, y - 16, 240, va( "%i  /  %i", (int)sp.speed, (int)sp.ship->maxSpeed ), white, cls.menuFont, 0.65f, qtrue, qtrue );
		SP_Bar( cx - 120, y, 240, 8, sp.ship->maxSpeed > 0 ? sp.speed / ( sp.ship->maxSpeed * sp.ship->boost ) : 0, cyan );
		SP_Bar( cx - 120, y + 10, 240, 4, sp.throttle, dim );
		WG_TypedText( cx - 120, y + 18, 60, "Hull", dim, cls.menuFont, 0.5f, qfalse, qtrue );
		SP_Bar( cx - 80, y + 20, 200, 6, sp.hull, sp.hull < 0.3f ? red : green );
		if ( sp.ship->shield > 0 ) {
			WG_TypedText( cx - 120, y + 28, 60, "Shield", dim, cls.menuFont, 0.5f, qfalse, qtrue );
			SP_Bar( cx - 80, y + 30, 200, 6, sp.shield, blue );
		}
		SP_HeatBar( cx - 80, y + ( sp.ship->shield > 0 ? 40 : 30 ), 200, 6, qtrue );
	}
	SP_DrawTarget();

	// docked, just out of hyperspace, near the station
	if ( sp.docked )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 60, SCREEN_WIDTH, "Docked at the station   F: undock", cyan, cls.menuFont, 0.65f, qtrue, qtrue );
	else if ( cls.realtime < sp.safeUntil )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 60, SCREEN_WIDTH, va( "Out of hyperspace: no fire for %i s", ( sp.safeUntil - cls.realtime ) / 1000 + 1 ), cyan, cls.menuFont, 0.6f, qtrue, qtrue );
	else if ( sp.sector && sp.sector->dockRadius > 0.0f && Distance( sp.pos, sp.sector->stationOrg ) < sp.sector->dockRadius + ( sp.ship ? sp.ship->radius : 0.0f ) )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 60, SCREEN_WIDTH, sp.speed < SP_DOCK_SPEED ? "F: dock at the station" : "Slow down to dock", cyan, cls.menuFont, 0.6f, qtrue, qtrue );
	if ( sp.jumpAt )
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f - 40, SCREEN_WIDTH, "Hyperspace", white, cls.menuFont, 0.9f, qtrue, qtrue );

	// the radar: ships round us, seen from above, our nose up
	{
		static const vec4_t ring = { 0.3f, 0.85f, 1.0f, 0.35f }, back = { 0.0f, 0.05f, 0.1f, 0.5f };
		const float rx = SCREEN_WIDTH - 70, ry = SCREEN_HEIGHT - 70, rr = 55, range = 8000.0f;
		const float yaw = DEG2RAD( sp.ang[YAW] ), cs = cosf( yaw ), sn = sinf( yaw );
		int listed = 0;

		SCR_FillRect( rx - rr, ry - rr, rr * 2, rr * 2, back );
		SCR_FillRect( rx - rr, ry, rr * 2, 1, ring );
		SCR_FillRect( rx, ry - rr, 1, rr * 2, ring );
		SCR_FillRect( rx - 1, ry - 1, 3, 3, white );
		for ( auto &it : sp.others ) {
			vec3_t pos, ang, rel;
			float fx, fy;

			if ( !SP_OtherAt( it.second, pos, ang ) )
				continue;
			VectorSubtract( pos, sp.pos, rel );
			// in our heading's frame: ahead is up
			fy = -( rel[0] * cs + rel[1] * sn ) / range * rr;
			fx = -( -rel[0] * sn + rel[1] * cs ) / range * rr;
			fx = Com_Clamp( -rr + 2, rr - 2, fx );
			fy = Com_Clamp( -rr + 2, rr - 2, fy );
			// NPCs by what they are (red or yellow); players' ships by their height, above or below
			SCR_FillRect( rx + fx - 1.5f, ry + fy - 1.5f, 3, 3, SP_NpcColor( it.second ) ? SP_NpcColor( it.second ) : rel[2] > 200 ? cyan : rel[2] < -200 ? blue : green );
			if ( listed < 6 ) {
				WG_TypedText( SCREEN_WIDTH - 240, SCREEN_HEIGHT - 150 - listed * 12, 160,
					va( "%s  %i", SP_OtherName( it.second ), (int)VectorLength( rel ) ), SP_NpcColor( it.second ) ? SP_NpcColor( it.second ) : dim, cls.menuFont, 0.5f, qfalse, qtrue );
				listed++;
			}
		}
	}

	// your character, left on the ground: hurt or moved
	{
		const int health = cl.snap.ps.stats[STAT_HEALTH];

		// health over 100 ticks down by itself after a spawn: only a fall below where it was, or below 100, is a hurt
		const qboolean hurt = (qboolean)( health < Q_min( sp.groundHealth, 100 ) - 2 );

		if ( hurt || Distance( cl.snap.ps.origin, sp.groundOrigin ) > 64.0f )
			WG_TypedText( 0, 44, SCREEN_WIDTH, va( "^1Your character on the ground: %s", hurt ? "hurt" : "moved" ),
				red, cls.menuFont, 0.65f, qtrue, qtrue );
	}

	WG_TypedText( 8, SCREEN_HEIGHT - 14, 480, sp.mode == SP_ABOARD
		? "Mouse steer   Mouse1 fire   W/S throttle   X stop   A/D roll   Shift boost   F dock   M map   V outside   Esc leave the helm"
		: "Mouse steer   Mouse1 fire   W/S throttle   X stop   A/D roll   Shift boost   F dock   M map   V view   Esc leave", dim, cls.menuFont, 0.45f, qfalse, qtrue );
	SP_DrawMap();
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
	re->ext.SkySceneMark();
	SP_AddObjects( cam, sp.atHelm ? -1 : sp.id );
	sky.rdflags |= RDF_SKYKEEPCOLOR;
	re->ext.RenderSkyScene( &sky );
	sp.skyShown = qtrue;
}

void CL_Space_RendererRestarted( void ) {
	if ( sp.contentKnown )
		SP_Register();
	sp.skyShown = qfalse;
}

void CL_Space_Init( void ) {
	sp.mode = SP_OFF;
	sp.contentKnown = qfalse;
}
