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

// cl_space_local.h -- what cl_space.cpp and its build mode (cl_spacebuild.cpp) share: a sector's things

#pragma once

#include <map>
#include <string>
#include <vector>

#define SP_PLANET_FRAMES	32

// what's placed in a sector (built by admins: C1B3R's spacesectors.py, our build mode in cl_spacebuild.cpp)
typedef enum { SPT_ASTEROID, SPT_DEBRIS, SPT_STATION, SPT_FIELD, SPT_PLANET, SPT_STAR, SPT_NPC, SPT_BEACON, SPT_KINDS } spKind_t;

// an asteroid field's rock, made from the field's seed as C1B3R makes it
typedef struct {
	vec3_t		pos;
	float		scale, radius;		// radius: solid, as C1B3R has it
	int			model;
	vec3_t		spin;				// the way it turns (degrees a second, about each axis): ours only
} spRock_t;

typedef struct {
	int			num;
	spKind_t	kind;
	std::string	asset;				// a model, a planet's sprites, a star's shader, an NPC's ship
	vec3_t		pos, ang;
	float		scale, solid;		// solid: the sphere ships bounce off (0 none; a field: its rocks are)
	float		dock;				// a station's: how near a ship docks (0 none)
	float		size;				// a planet's or a star's radius
	std::string	shape;				// a field's: sphere or ring, its rocks' count, spread, scales, models, seed
	int			count;
	unsigned	seed;
	float		spread, minScale, maxScale;
	std::vector<std::string>	models;
	std::string	name;				// what it's called on the maps (a planet's, a star's, a station's; an NPC's; a beacon's)
	std::string	server, place;		// a planet's: the game server it's landed on (ip:port or host:port), and where there
	std::string	npcMode;			// an NPC's (count is how many C1B3R keeps), and seconds before one's put back
	float		respawn;
	// a planet (generated: cl_spaceplanet.cpp) and a star; colours 0 to 1
	std::string	type;				// terran ocean forest desert ice lava gas barren city toxic
	vec3_t		colors[3];
	int			numColors;
	float		clouds, atmoStrength, atmoSize, lights;
	vec3_t		cloudColor, atmoColor;
	qboolean	rings;
	float		ringInner, ringOuter, ringTilt, tilt, spin;
	vec3_t		ringColor;
	unsigned	ringSeed;
	vec3_t		color;				// a star's
	float		corona, rays;
	qboolean	small;				// its maps made small (the galaxy map's card)
	std::string	look;				// the planet's maps made for this look (its key); "" not yet
	qhandle_t	hSurface, hClouds, hLights, hRing, hAtmo;
	qhandle_t	hModel, hShader;
	std::vector<qhandle_t>	hParts;		// a model in parts (the catalog's): the others, drawn with hModel
	std::vector<qhandle_t>	hRocks;
	std::vector<spRock_t>	rocks;
	float		bound;				// a field's rocks all within this of its middle
} spThing_t;

typedef struct {
	std::string	kind, label, path;
	float		size;				// a model's radius at scale 1, or a planet's or star's size to start from
	std::vector<std::string>	extra;	// a planet type's look (key=value, as a thing's)
	std::vector<std::string>	parts;	// a model too big for one md3: its other parts (parts=a,b), drawn with it
	float		scale;				// the scale it's put at to start with (scale=n), 0 the usual
} spCatalog_t;

typedef struct {
	std::string	id, name, sky;
	float		galaxyX, galaxyY;	// where it is on the galaxy map (0 to 10)
	float		radius;
	int			version;			// C1B3R's: counted up when it's changed (the ROSTER says)
	vec4_t		spawn;
	std::string	faction;			// whose it is ("": no one's)
	int			traffic;			// its ambient traffic: 0 none, 1 light, 2 busy
	// its look (C1B3R's): the nebula (how much, its colours, its shape), the light between the stars, its sun's strength
	float		nebula, ambient, sun;
	vec3_t		nebulaColor, nebulaAccent;
	unsigned	nebulaSeed;
	std::vector<spThing_t>	things;
	qhandle_t	hSky;
} spSector_t;

// who holds sectors (C1B3R's: made on the web pages)
typedef struct {
	std::string	name;
	vec3_t		color;
} spFaction_t;

// where we are and what jump's under way, for the galaxy map
typedef struct {
	const spSector_t	*here;
	std::string	dest;				// a jump's: calculated (state 1) or counted down (2)
	int			state;
	float		done;				// the calculation, 0 to 1
	qboolean	docked, jumping;
} sgNow_t;

extern const char *spKindNames[SPT_KINDS];

// the sector map's (cl_spacemap.cpp): a ship, and a marker
typedef struct {
	int			id;
	vec3_t		pos;
	float		yaw, speed;
	vec4_t		color;
	std::string	name;
	qboolean	me, target, wingmate;
	int			kind;				// 0 a player's, 1 passive, 2 aggressive, 3 traffic
} smShip_t;

typedef struct {
	int			kind;				// 1 distress, 2 convoy, 3 waypoint
	vec3_t		pos, color;
	std::string	name;
} smMark_t;

// cl_space.cpp, for the build mode
spSector_t	*SPB_Sector( void );						// the sector we fly in, NULL none
const std::vector<spCatalog_t> &SPB_Catalog( void );
const spCatalog_t	*SPB_CatalogEntry( const std::string &path );	// a model's entry, NULL none
void		SPB_AddThingModel( const spThing_t &t, const vec3_t pos, const vec3_t ang, float scale, const vec3_t cam, int alpha );	// with its parts
void		SPB_Ships( std::vector<std::string> &ids, std::vector<std::string> &names );	// ships an NPC can be
qboolean	SPB_Pose( vec3_t pos, vec3_t ang, vec3_t axis[3] );	// the ship we fly (qfalse: not piloting)
void		SPB_RegisterThing( spThing_t &t );			// its models or shader; a field's rocks made
void		SPB_ThingDefaults( spThing_t &t );
void		SPB_ReadExtra( spThing_t &t, const std::string &k, const std::string &v );	// a key=value setting
void		SPB_AddModel( qhandle_t model, const vec3_t pos, const vec3_t ang, float scale, const vec3_t cam, int alpha );
void		SPB_AddFar( const vec3_t at, float size, qhandle_t shader, const vec3_t cam, int alpha );
void		SPB_AddMarker( const vec3_t at, float radius, const vec3_t cam, const byte *rgba );
void		SPB_Message( const char *text );
void		SPB_Refresh( void );						// the sector's lines asked again (changed by us)
void		SPB_CourseTo( const vec3_t at );			// the autopilot toward a point
void		SPB_Halt( void );							// the ship slows to a stop, left alone (building)
const char	*SPB_OtherName( int id );					// a ship's name, as the roster has it
qboolean	SPB_FreeFlight( void );						// flying a ship of our own (not a map's)
qboolean	SPB_OwnPos( vec3_t out );					// where the ship we're on is (qfalse: not in space)
qboolean	SPB_OtherPose( int id, vec3_t pos, vec3_t ang, float *speed );	// another ship, as the snapshots have it
float		SPB_Radius( void );							// our ship's radius
int			SPB_OwnId( void );							// our ship's id in the sector's snapshots
void		SPB_MapShips( std::vector<smShip_t> &out );	// every ship we know of in the sector, us too
qboolean	SPB_MapOpen( void );
void		SPB_SkyVec( float s, float t, int face, vec3_t out );	// a sky box face's point (s, t from -1 to 1)
void		SPB_AddSprite( const vec3_t at, const vec3_t cam, float radius, qhandle_t shader, const byte *rgba );
void		SPB_AddSpriteTurned( const vec3_t at, const vec3_t cam, float radius, qhandle_t shader, const byte *rgba, float rotation );
qboolean	SPB_View( vec3_t cam, vec3_t axis[3], float *fovX, float *fovY );	// the view space is seen from
void		SPB_Follow( qboolean on );					// the autopilot keeps our wing slot (CL_SpaceLife_FollowSlot)
qboolean	SPB_Following( void );

std::map<std::string, spSector_t>	&SPB_Sectors( void );
std::map<std::string, spFaction_t>	&SPB_Factions( void );
void		SPB_GalaxyNow( sgNow_t &now );
void		SPB_HyperAsk( const char *sector );			// a jump there asked for; "" calls it off

// cl_spacelife.cpp: talking, hails, landing, traffic's comings and goings, admins' events, markers
void		CL_SpaceLife_Event( const char *what, const char *ship, int count, const char *mode, int at, int to, float minutes, const char *name );
void		CL_SpaceLife_Hook( char **argv, int argc, const char *message );	// cmd:space/...
void		CL_SpaceLife_Marks( const uint8_t *data, int len );
void		CL_SpaceLife_Hyper( const vec3_t pos, qboolean in );	// an NPC in or out of hyperspace there
void		CL_SpaceLife_Ended( void );					// the flight's over
void		CL_SpaceLife_Frame( void );
qboolean	CL_SpaceLife_Typing( void );
void		CL_SpaceLife_Char( int ch );
qboolean	CL_SpaceLife_Key( int key, qboolean down );	// qtrue: taken
qboolean	CL_SpaceLife_Escape( void );
void		CL_SpaceLife_Draw( void );
void		CL_SpaceLife_Radar( float rx, float ry, float rr, float range, const vec3_t me, float cs, float sn );
void		CL_SpaceLife_AddScene( const vec3_t cam );
qboolean	CL_SpaceLife_Command( const char *what );	// /space say|hail|answer|waypoint|event|land|wing|scan: qtrue if it was one
qboolean	CL_SpaceLife_Wingmate( int id );			// that ship is in our wing
qboolean	CL_SpaceLife_FollowSlot( vec3_t at, float *speed );	// where our wing slot is now, and the leader's speed
int			CL_SpaceLife_Leader( void );				// our wing's leader's ship id (0: none, or it's us)
void		CL_SpaceLife_MapMarks( std::vector<smMark_t> &out );

// cl_spacelook.cpp: how space looks: its sun's light, the nebula, the sun's glare, dust and haze
void		SLK_SunOf( const spSector_t *s, const vec3_t at, vec3_t dir, vec3_t color );	// toward the nearest star, its colour
void		SLK_Light( const spSector_t *s, const vec3_t cam );	// the models of the next scene lit by the sector's sun
void		SLK_LightOff( void );
const qhandle_t *SLK_Nebula( const spSector_t *s );	// its six sky faces (made a face a frame), NULL not yet or none
void		SLK_AddDust( const spSector_t *s, const vec3_t cam );
void		SLK_AddFineStars( const spSector_t *s, const vec3_t cam );	// faint points over the sky's stars
void		SLK_AddClouds( const spSector_t *s, const vec3_t cam );	// the nebula's clouds round the camera, flown through
float		SLK_CloudAt( const spSector_t *s, const vec3_t at );	// how thick its clouds are there, 0 to 1
qboolean	SLK_Shells( qhandle_t *fill, qhandle_t *rim );
qhandle_t	SLK_Halo( void );						// the glow round bright things' shader, 0 if not drawn (cl_spaceGlow)	// the ships' light shells' shaders, qfalse if not drawn
void		SLK_Draw2D( const spSector_t *s );			// the sun's glare, a planet's haze: over the view, under the HUD
void		SLK_Forget( void );

// cl_spacemap.cpp: the sector map (M)
void		SM_Draw( void );
void		SM_Wheel( qboolean up );
void		SM_SetZoom( float zoom );
void		SM_Forget( void );						// the renderer restarted

// cl_spacegalaxy.cpp: the galaxy map
qboolean	SG_IsOpen( void );
void		SG_Open( qboolean open );
void		SG_Draw( void );
void		SG_Mouse( int dx, int dy );
void		SG_Wheel( qboolean up );
qboolean	SG_Key( int key, qboolean down );
void		SG_Forget( void );						// the renderer restarted
void		SG_Textures( qhandle_t *glow, qhandle_t *ring, qhandle_t *stars );	// its soft glow, thin ring and starfield

// cl_spaceplanet.cpp: planets made from their settings, drawn as spheres; stars with a corona
void		SPP_ReadColor( const std::string &hex, vec3_t out );
qhandle_t	SPP_Shader( const char *name, const char *body );	// a shader of our own (a .shader file's body)
double		SPP_Noise( double x, double y, double z, int octaves, unsigned seed );	// 0 to 1
void		SPP_Forget( void );						// the renderer restarted: every planet's maps made again
void		SPP_AddStars( const spSector_t *s, const vec3_t cam );	// into the background pass
// the planets round the camera, each in a pass of its own (farthest first), view as the scene's; ghost: a
// planet being placed (build mode), at ghostPos, or NULL
void		SPP_RenderPlanets( const spSector_t *s, const vec3_t cam, refdef_t *view, spThing_t *ghost, const vec3_t ghostPos, qboolean skyScene );

// cl_spacebuild.cpp
qboolean	SB_IsOpen( void );
spThing_t	*SB_GhostPlanet( vec3_t pos );			// the planet being placed, NULL none
void		SB_Toggle( void );
void		SB_Close( void );
qboolean	SB_KeyEvent( int key, qboolean down );		// qtrue: taken (not flown with)
qboolean	SB_MouseEvent( int dx, int dy );			// qtrue: the panel's pointer moved
qboolean	SB_Wheel( int key );
qboolean	SB_Escape( void );
qboolean	SB_HoldsFire( void );						// Mouse1 places, it doesn't fire
void		SB_AddScene( const vec3_t cam );			// the ghost, and what's picked
void		SB_Draw( void );
void		SB_Frame( void );
qboolean	SB_Camera( vec3_t org, vec3_t axis[3] );	// building: its free camera (qfalse: the ship's view)

// cl_spacemoves.cpp: maneuvers (pilot skills), in C1B3R's order (space.py MOVES)
enum { SMV_JUKE, SMV_ROLL, SMV_BREAK, SMV_CARTWHEEL, SMV_KOIOGRAN, SMV_DIVE, SMV_COUNT };
typedef struct {
	float	roll, pitch, yaw;		// degrees, added up from its start
	float	side;					// units to its right, as it was at the start
	float	speed;					// times its top speed; 0: as the throttle has it
} smvPose_t;
int			SMV_Find( const char *name );			// -1: none
const char	*SMV_Name( int i );
const char	*SMV_Label( int i );
int			SMV_Ms( int i );
int			SMV_Cooldown( int i );
void		SMV_Pose( int i, float p, qboolean right, smvPose_t *out );

