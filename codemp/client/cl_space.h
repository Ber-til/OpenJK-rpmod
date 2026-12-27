// cl_space.h -- space travel (0.11.0): flights in a galaxy shared by every server's games, through C1B3R

#pragma once

#include "client.h"
#include <stdint.h>

// cl_sha256.cpp
void		CL_Sha256( const void *data, size_t len, uint8_t out[32] );
void		CL_HmacSha256( const uint8_t *key, size_t keyLen, const void *data, size_t len, uint8_t out[32] );

// cl_spacekeys.cpp: the keys flown with, each action's own (cl_spaceKey<Action>), apart from the binds walked with
typedef enum {
	SPK_THROTTLE_UP, SPK_THROTTLE_DOWN, SPK_STOP, SPK_ROLL_LEFT, SPK_ROLL_RIGHT, SPK_BOOST, SPK_FIRE, SPK_FIRE2,
	SPK_TARGET, SPK_TARGET_ATTACKER, SPK_TARGET_AIM, SPK_TARGET_NONE, SPK_LOOK_BACK, SPK_VIEW, SPK_DOCK, SPK_HYPER,
	SPK_MAP, SPK_TALK, SPK_SCAN, SPK_FOLLOW, SPK_BUILD,
	SPK_JUKE_L, SPK_JUKE_R, SPK_ROLLMAN_L, SPK_ROLLMAN_R, SPK_BREAK_L, SPK_BREAK_R, SPK_CARTWHEEL_L, SPK_CARTWHEEL_R,
	SPK_KOIOGRAN, SPK_DIVE_L, SPK_DIVE_R,
	SPK_NUM
} spKey_t;
void		CL_SpaceKeys_Init( void );
int			SPK_Norm( int key );					// a letter as its capital, the right Shift/Ctrl/Alt as the left
int			SPK_Twin( int key );					// the other way that key comes, -1 none
void		SPK_Keys( int action, int keys[2] );	// its keys (normalized), -1 none
qboolean	SPK_Is( int key, int action );
int			SPK_Action( int key );					// the first action the key is for, -1 none
const char	*SPK_Command( int action );				// a maneuver's command, NULL the flight's own
const char	*SPK_Name( int action );				// "W", "W or Q", "(unbound)"
// the Controls page's Space tab
int			CL_SpaceKeys_Count( void );
const char	*CL_SpaceKeys_Row( int i, const char **label, const char **desc );	// its cvar, NULL past the end
qboolean	CL_SpaceKeys_Is( const char *cvar );
int			CL_SpaceKeys_Get( const char *cvar, int keys[2] );
void		CL_SpaceKeys_Set( const char *cvar, int key );
void		CL_SpaceKeys_Clear( const char *cvar );
void		CL_SpaceKeys_Defaults( void );

// cl_space.cpp: the flight (view, controls, HUD), and space drawn where a ship map's sky is
void		CL_Space_Init( void );
void		CL_Space_Frame( void );
void		CL_Space_SkyScene( const refdef_t *fd );		// before a world view: space as its sky
qboolean	CL_Space_RenderScene( const refdef_t *fd );		// flying: the view is space (qtrue: drawn)
void		CL_Space_Draw( void );							// the HUD
void		CL_Space_Sounds( const vec3_t head, const matrix3_t axis );	// the engines, with the cgame's looping sounds
qboolean	CL_Space_Hide2D( float x, float y, float w, float h );	// flying: the cgame's 2D hidden
void		CL_Space_FilterCmd( usercmd_t *cmd );			// flying: the character on the ground stays still
void		CL_Space_KeyEvent( int key, qboolean down );
qboolean	CL_Space_Wheel( int key );						// a gunner's view zoomed by the wheel: qtrue if taken
void		CL_Space_MouseEvent( int dx, int dy );
void		CL_Space_Escape( void );
qboolean	CL_Space_BuildTyping( void );					// building: a name typed in, or a number
void		CL_Space_BuildChar( int ch );
void		CL_Space_RendererRestarted( void );
void		CL_Space_Command( const char *what, const char *arg1, const char *arg2 );	// /space launch|leave
int			CL_Space_TargetId( void );						// the ship in the target box, -1 none
void		CL_Space_Target( const char *how );				// /space target nearest|next|hostile|crosshair|clear
// from cl_spacenet.cpp
void		CL_Space_Launched( const char *sector, const char *ship, int id, const vec3_t pos, float yaw, qboolean docked, const char *name, const char *stats, int item, int look,
				const char *role, const char *moves );
void		CL_Space_Moved( int id, int move, qboolean right );	// another ship flying a maneuver
void		CL_Space_Message( const char *text );
void		CL_SpaceNet_Move( int move, qboolean right );	// a maneuver flown (its number in C1B3R's order)
// a ship item's map (its inside), asked (get) or set by an RPMod admin standing on it: set, helm, turret (arc), clearturrets, clear
void		CL_SpaceNet_ShipMap( int item, const char *action, float arc );
const char	*CL_SpaceNet_ShipMapState( int item );	// "<map|->|<helm|->|<turrets>" as C1B3R last said it, NULL unknown
const char	*CL_Space_MapName( void );				// the map we're on, lowercased, no path ("" none)
void		CL_Space_Refit( const char *stats );		// fitted anew while docked: the numbers it flies by now
void		CL_Space_LaunchFailed( const char *why );
void		CL_Space_Ended( void );
void		CL_Space_Other( int id, const vec3_t pos, const vec3_t ang, const vec3_t vel, float hull, float shield );
void		CL_Space_Status( float hull, float shield, float heat, qboolean overheated, int ammo1, int ammo2 );	// our own ship's, 0 to 1 (heat -1: nothing off the bar; ammo -1: not a weapon with shots)
void		CL_Space_Bolt( int owner, const vec3_t pos, const vec3_t dir, float speed, int kind, int target );	// kind: SPW_*; target -1 none
void		CL_Space_Hit( int target, const vec3_t pos, qboolean down, int kind );
void		CL_Space_Versions( int listVersion, int sectorVersion );	// the ROSTER's: the sector list's, and our sector's
void		CL_Space_Roster( int id, const char *ship, const char *name, int kind, int item, int look );	// kind: 0 a player's, 1 a passive NPC, 2 an aggressive one
// a ship type's model and its skins (C1B3R's content): for the Inventory's Looks; 0 skins, "" model if unknown
const char	*CL_Space_ShipModel( const char *type );
qhandle_t	CL_Space_DefaultSkin( const char *model );	// a Ghoul2 model's textures: model_default.skin, else its first skin
int			CL_Space_ShipSkins( const char *type, char skins[][32], int max );
void		CL_Space_LookChanged( int item, int version );	// a ship's look saved: asked anew where it's drawn
void		CL_Space_Correct( const vec3_t pos, const vec3_t ang, const vec3_t vel );
void		CL_Space_Sector( int number, int id, const char *sector, const vec3_t pos, float yaw );	// out of hyperspace
void		CL_Space_Docked( qboolean docked, int why );
void		CL_Space_Hyper( int state, int msLeft, const char *sector );	// where a jump is at: 0 none, 1 calculating, 2 counting down

// cl_spacenet.cpp: the flight's UDP to C1B3R (packets signed with the flight's key)
qboolean	CL_Space_Packet( const netadr_t *from, msg_t *msg );	// qtrue: it was ours, taken
void		CL_SpaceNet_Init( void );
void		CL_SpaceNet_Frame( void );
void		CL_SpaceNet_Shutdown( void );		// a disconnect: the flight ends
void		CL_SpaceNet_Launch( const char *ship, const char *sector );
void		CL_SpaceNet_Leave( qboolean tell );
void		CL_SpaceNet_Aboard( const char *path, const char *mapname, int item );	// /v2/space/helm (item: the ship picked) or board
qboolean	CL_Space_OnShipMap( void );						// this map is a ship's inside: its helm flies the ship picked
qboolean	CL_SpaceNet_Busy( void );
void		CL_SpaceNet_SendPose( const vec3_t pos, const vec3_t ang, const vec3_t vel, float throttle );
void		CL_SpaceNet_Fire( const vec3_t dir, int weapon, int target );	// weapon 0 or 1; target: what a torpedo or missile homes in on, -1 none
void		CL_SpaceNet_Hyper( const char *sector );		// the jump asked for, from the galaxy map ("": called off)
void		CL_SpaceNet_Dock( qboolean dock );
int			CL_SpaceNet_Silence( void );		// ms since C1B3R was last heard; 0 not flying
qboolean	CL_SpaceNet_Flying( void );
void		CL_SpaceNet_Npc( void );			// /space npc ...: for RPMod admins, through /v2/space/npc
