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

// cl_inventory.cpp -- /inventory: what your RPMod account carries, as C1B3R keeps it (its /v2/inv,
// see OpenJK-rpmod-c1b3r's characters.py), on the C1B3R session (cl_presence.cpp). A window of its
// own, like the other tools: the items on the left, the one picked on the right.
//
// Every account gets a datapad, a commlink and the hilt of the saber it carries; staff give more,
// in Discord (/item) or here, on the Staff page, when the server says you're an RPMod admin. An item
// can be used (the datapad opens; another datapad on its own notes; a visor, gear, is put on: its
// vision, night or thermal, cl_vision.cpp), shown on Inspect, and given to
// another player on the server whose game is linked. An admin can put a datapad in the world, its
// notes in it, for anyone to pick up (cl_worlditems.cpp).
//
// C1B3R tells every game on the server when a character changes (cmd:char/<client>/<version>):
// yours is asked again then.

#include <string>
#include "client.h"
#include "cl_presence.h"
#include "cl_widgets.h"
#include "cl_space.h"

#define INV_CMD				"inventory"
#define INV_MAX				100
#define INV_GIVE_RANGE		1024.0f
#define INV_MESSAGE_MS		5000

#define IV_X			40.0f
#define IV_Y			34.0f
#define IV_W			560.0f
#define IV_H			412.0f
#define IV_TOP			( IV_Y + 42 )
#define IV_LIST_X		( IV_X + 12 )
#define IV_LIST_W		210.0f
#define IV_ROW_H		28.0f
#define IV_LIST_H		( IV_ROW_H * 12 )
#define IV_DET_X		( IV_LIST_X + IV_LIST_W + 14 )
#define IV_DET_W		( IV_X + IV_W - 12 - IV_DET_X )
#define IV_VIEW			150.0f
#define IV_CTRL_H		16.0f
#define IV_TEXT			0.8f
#define IV_SMALL		0.65f
#define IV_ITEM			0.6f

static const float ivPanel[4]		= { 0.0f, 0.0f, 0.08f, 0.88f };
static const float ivBorder[4]		= { 0.5f, 0.5f, 0.7f, 1.0f };
static const float ivItem[4]		= { 0.15f, 0.15f, 0.25f, 0.8f };
static const float ivItemHover[4]	= { 0.25f, 0.25f, 0.4f, 0.9f };
static const float ivItemOn[4]		= { 0.35f, 0.24f, 0.05f, 0.9f };
static const float ivField[4]		= { 0.05f, 0.05f, 0.12f, 0.95f };
static const float ivOrange[4]		= { 1.0f, 0.682f, 0.0f, 1.0f };
static const float ivWhite[4]		= { 1.0f, 1.0f, 1.0f, 1.0f };
static const float ivDim[4]			= { 0.6f, 0.6f, 0.7f, 1.0f };
static const float ivYellow[4]		= { 1.0f, 0.85f, 0.3f, 1.0f };
static const float ivGreen[4]		= { 0.4f, 1.0f, 0.4f, 1.0f };

typedef enum {
	INV_MINE,
	INV_STAFF
} invPage_t;

static const char *invKinds[] = { "misc", "datapad", "commlink", "hilt", "instrument", "gear", "ship", "component" };	// a ship, a component: its type as its model
static const char *invKindLabels[] = { "misc", "datapad", "commlink", "hilt", "instrument", "gear", "ship", "ship component" };	// as the choice shows them
#define INV_KIND_INSTRUMENT	4
#define INV_KIND_GEAR		5
// gear: what it is, and its technical setting (a visor's: the vision it gives), as C1B3R keeps them (lower case)
static const char *invGears[] = { "Visor" };
static const char *invTechs[] = { "Night", "Thermal" };
#define INV_NUM_GEARS	( (int)ARRAY_LEN( invGears ) )
#define INV_NUM_TECHS	( (int)ARRAY_LEN( invTechs ) )
// an instrument item's instrument, as C1B3R keeps it (lower case); the first: none, its name says
static const char *invInstruments[] = { "(by its name)", "Harp", "Lute", "Keys", "Flute", "Chimes", "Marimba", "Horn", "Drums", "Kazoo", "Guitar", "Banjo", "Violin" };
#define INV_NUM_INSTRUMENTS	( (int)ARRAY_LEN( invInstruments ) )
#define INV_NUM_KINDS	( (int)ARRAY_LEN( invKinds ) )

typedef struct {
	int			id;
	char		kind[16];
	qboolean	shown;			// on Inspect
	char		name[64];
	char		desc[320];
	char		model[MAX_QPATH];
	char		saber[MAX_QPATH];	// a hilt's saber
	char		shipType[32];	// a ship's: its ship file
	char		instrument[16];	// an instrument's: which it plays ("" its name says)
	char		gear[16];		// gear's: what it is (visor)
	char		tech[16];		// gear's technical setting (a visor's vision: night, thermal)
	qboolean	starter;		// one every character's given
} invItem_t;

#define INV_MAX_CREW	16

static struct {
	qboolean	open;
	int			font, titleFont;
	sfxHandle_t	clickSound;
	float		cursorX, cursorY;
	qboolean	click;
	float		clickX, clickY;
	int			wheel;			// the wheel's steps for an open list (negative up)

	invPage_t	page;
	qboolean	known;			// asked since it was opened, or changed
	qboolean	refused;		// C1B3R said why not: in refusal
	char		refusal[256];
	invItem_t	items[INV_MAX];
	int			num;
	int			sel;			// the item picked, by id
	int			discardAsk;		// Throw away pressed on this item: its id, waiting to be sure (0 none)
	int			scroll;
	int			tab;			// INV_TAB_*: the list's items, ships or components

	qboolean	giving;			// the picked item's page shows whom to give it to
	int			giveTo;			// a client number, -1 none
	int			giveScroll;

	// a ship's look being changed (C1B3R's /v2/space/look): its skin, paint, trim, parts; the 3D view shows it
	qboolean	looking;
	int			lookOf;			// the ship (item id) the look below is; 0 asked anew
	qboolean	lookKnown, lookDirty;
	char		lookSkin[32];
	byte		lookPaint[4], lookTrim[4];
	struct { char model[96]; float org[3], ang[3], scale; qhandle_t h; } lookPart[16];
	int			numParts, partSel, partPick;	// partSel INV_ENGINE: the engine
	qboolean	lookEngine;		// its engine placed by hand: where, its jet's pitch and yaw, two glows apart, size
	float		engineOrg[3], enginePitch, engineYaw, engineSpread, engineSize;

	// a ship's gear (C1B3R's /v2/space/fit): its slots, what's fitted, the components carried
	qboolean	fitting;
	int			fitOf;			// the ship (item id) the fitting below is
	int			fitSlot;		// the slot picked, -1 none
	char		fitSlotName[10][16], fitComp[10][64];
	int			fitCompId[10], numSlots;
	struct { char kind[16]; float damage, refire; int ammo; } fitGun[2];	// what it fires: Mouse1's, Mouse2's
	int			numGuns;
	struct { int id, where; char name[64], slot[16], says[96]; float mass, energy; } fitHave[32];
	int			numHave, fitScroll;
	struct { char key[16]; float base, fitted; } fitStat[16];
	int			numStats;
	float		fitBudget[4];	// mass, its limit, energy drawn, energy there

	qboolean	mapping;		// a ship's page shows its map (RPMod admins)
	int			mapOf;			// the ship (item id) its map was asked for
	qboolean	crewing;		// a ship's page shows its crew
	int			crewOf;			// the ship (item id) the crew below is
	char		crew[INV_MAX_CREW][64];	// accounts
	int			numCrew;
	int			crewScroll;

	// the staff page
	int			target;			// a client number, -1 the account typed
	char		account[64];
	int			kind;
	int			instrument;		// an instrument's: 0 by its name, else invInstruments' one
	int			gear, tech;		// gear's: invGears', invTechs' one
	char		name[64], desc[300], model[MAX_QPATH];
	int			focus;			// 0 none, 1 account, 2 name, 3 description, 4 model
	invItem_t	theirs[INV_MAX];
	int			numTheirs;
	char		theirsOf[64];
	int			theirsScroll;

	char		message[160];
	int			messageTime;
	qboolean	messageBad;
} inv;

// the 3D view of an item's model
static struct {
	char			path[MAX_QPATH];
	qhandle_t		model;
	CGhoul2Info_v	*g2;
	vec3_t			mins, maxs;
	qboolean		tried;		// path looked at: ok if it's shown
	qboolean		ok;
	float			g2Scale;	// a Ghoul2 model drawn smaller (its axes whole): its parts' too
	qhandle_t		skin;		// a Ghoul2 model's textures (its default skin, else its first)
} invView;

static httpRequest_t invListHttp, invActHttp, invTheirsHttp, invCrewHttp, invFitHttp, invLookHttp;
static void INV_ReadLook( const char *answer );
#define INV_ENGINE		100			// partSel: the engine, not a part
static char invActWhat[16];

/*
===============================================================================

Talking to C1B3R

===============================================================================
*/

static void INV_Message( const char *text, qboolean bad ) {
	Q_strncpyz( inv.message, text, sizeof( inv.message ) );
	for ( char *nl = strchr( inv.message, '\n' ); nl; nl = NULL )
		*nl = '\0';
	inv.messageTime = cls.realtime;
	inv.messageBad = bad;
}

static qboolean INV_Post( httpRequest_t *req, const char *path, const std::string &fields ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session ) {
		INV_Message( "Not connected to C1B3R: the inventory needs it (/c1b3r says why)", qtrue );
		return qfalse;
	}
	if ( req->state == HTTP_BUSY )
		return qfalse;
	CL_Presence_Json( body, session );
	body += fields + "}";
	return CL_Presence_Post( req, path, body );
}

static std::string INV_Str( const char *name, const char *value ) {
	std::string out = va( ",\"%s\":", name );

	CL_Presence_Json( out, value );
	return out;
}

// one at a time; its answer said in a message
static void INV_Act( const char *what, const char *path, const std::string &fields ) {
	if ( invActHttp.state == HTTP_BUSY ) {
		INV_Message( "Wait: the last one is still going", qtrue );
		return;
	}
	Q_strncpyz( invActWhat, what, sizeof( invActWhat ) );
	INV_Post( &invActHttp, path, fields );
}

static void INV_AskList( void ) {
	if ( invListHttp.state != HTTP_BUSY && INV_Post( &invListHttp, "/v2/inv/list", "" ) )
		inv.known = qtrue;
}

// the staff page is only for the character played: a Tester's (no admin) tester character
static qboolean INV_OnlyMine( void ) {
	const char *rank = CL_RpAdmin_Rank();

	return (qboolean)( !( rank && rank[0] ) && CL_Characters_PlaysTester() );
}

// for whom, on the staff page: "client":n or "account":"..."; a Tester names nobody (their own)
static std::string INV_Whom( void ) {
	if ( INV_OnlyMine() )
		return "";
	if ( inv.account[0] )
		return INV_Str( "account", inv.account );
	return va( ",\"client\":%i", inv.target );
}

static void INV_AskTheirs( void ) {
	const qboolean mine = INV_OnlyMine();

	if ( !mine && !inv.account[0] && inv.target < 0 ) {
		INV_Message( "Pick a player, or type an account", qtrue );
		return;
	}
	if ( INV_Post( &invTheirsHttp, "/v2/inv/staff", ",\"action\":\"list\"" + INV_Whom() ) )
		Q_strncpyz( inv.theirsOf, mine ? CL_Characters_ActiveName() : inv.account[0] ? inv.account : CL_PlayerSlotName( inv.target ), sizeof( inv.theirsOf ) );
}

// a line's tab-separated fields: how many
static int INV_Split( char *line, char **field, int max ) {
	int n = 0;

	for ( char *f = line; f && n < max; n++ ) {
		field[n] = f;
		f = strchr( f, '\t' );
		if ( f )
			*f++ = '\0';
	}
	return n;
}

// a string's value in C1B3R's JSON of the item, "" when it hasn't it
static void INV_JsonString( const char *json, const char *key, char *out, int size ) {
	const char *at = strstr( json, va( "\"%s\"", key ) );
	int n = 0;

	out[0] = '\0';
	if ( !at || !( at = strchr( at + strlen( key ) + 2, '"' ) ) )
		return;
	for ( at++; *at && *at != '"' && n < size - 1; at++ ) {
		if ( *at == '\\' && at[1] )
			at++;
		out[n++] = *at;
	}
	out[n] = '\0';
}

// item <id> <kind> <shown> <name> <desc> <model> <data json>, after ok
static int INV_ReadItems( const char *answer, invItem_t *items, int max ) {
	std::string all( answer );
	size_t at = 0;
	int num = 0;

	while ( at < all.size() && num < max ) {
		size_t end = all.find( '\n', at );
		char line[2048], *f[8];

		if ( end == std::string::npos )
			end = all.size();
		Q_strncpyz( line, all.substr( at, end - at ).c_str(), sizeof( line ) );
		at = end + 1;
		if ( strncmp( line, "item\t", 5 ) || INV_Split( line, f, 8 ) < 8 )
			continue;
		invItem_t *it = &items[num++];

		memset( it, 0, sizeof( *it ) );
		it->id = atoi( f[1] );
		Q_strncpyz( it->kind, f[2], sizeof( it->kind ) );
		it->shown = (qboolean)( atoi( f[3] ) != 0 );
		Q_strncpyz( it->name, CL_Presence_Unfield( f[4] ).c_str(), sizeof( it->name ) );
		Q_strncpyz( it->desc, CL_Presence_Unfield( f[5] ).c_str(), sizeof( it->desc ) );
		Q_strncpyz( it->model, CL_Presence_Unfield( f[6] ).c_str(), sizeof( it->model ) );
		{
			const std::string data = CL_Presence_Unfield( f[7] );

			INV_JsonString( data.c_str(), "saber", it->saber, sizeof( it->saber ) );
			INV_JsonString( data.c_str(), "type", it->shipType, sizeof( it->shipType ) );
			INV_JsonString( data.c_str(), "instrument", it->instrument, sizeof( it->instrument ) );
			INV_JsonString( data.c_str(), "gear", it->gear, sizeof( it->gear ) );
			INV_JsonString( data.c_str(), "tech", it->tech, sizeof( it->tech ) );
			it->starter = (qboolean)( strstr( data.c_str(), "\"starter\": 1" ) || strstr( data.c_str(), "\"starter\":1" )
				|| strstr( data.c_str(), "\"starter\": true" ) || strstr( data.c_str(), "\"starter\":true" ) );
		}
	}
	return num;
}

static invItem_t *INV_Item( int id ) {
	for ( int i = 0; i < inv.num; i++ ) {
		if ( inv.items[i].id == id )
			return &inv.items[i];
	}
	return NULL;
}

void CL_Inventory_Frame( void ) {
	if ( HTTP_Poll( &invListHttp ) ) {
		if ( invListHttp.status == 200 && !strncmp( invListHttp.answer, "ok", 2 ) ) {
			inv.num = INV_ReadItems( invListHttp.answer, inv.items, INV_MAX );
			inv.refused = qfalse;
			// the visor worn given away, or taken: off
			if ( CL_Vision_GearItem() >= 0 && !INV_Item( CL_Vision_GearItem() ) )
				CL_Vision_SetGear( -1, NULL );
			// the one picked given away, or taken: the first instead
			if ( !INV_Item( inv.sel ) ) {
				inv.sel = inv.num ? inv.items[0].id : 0;
				inv.giving = qfalse;
			}
		} else {
			inv.refused = qtrue;
			Q_strncpyz( inv.refusal, invListHttp.answer[0] ? invListHttp.answer : "C1B3R didn't answer", sizeof( inv.refusal ) );
		}
	}
	if ( HTTP_Poll( &invActHttp ) ) {
		if ( invActHttp.status != 200 ) {
			INV_Message( invActHttp.answer[0] ? invActHttp.answer : "C1B3R didn't answer", qtrue );
		} else if ( !strcmp( invActWhat, "give" ) ) {
			INV_Message( va( "Given to %s", CL_PlayerSlotName( inv.giveTo ) ), qfalse );
			inv.giving = qfalse;
		} else if ( !strcmp( invActWhat, "grant" ) ) {
			INV_Message( va( "Granted: %s", inv.name ), qfalse );
			inv.name[0] = inv.desc[0] = inv.model[0] = '\0';
			INV_AskTheirs();
		} else if ( !strcmp( invActWhat, "take" ) ) {
			INV_Message( "Taken", qfalse );
			INV_AskTheirs();
		} else if ( !strcmp( invActWhat, "discard" ) ) {
			const int n = strchr( invActHttp.answer, '\t' ) ? atoi( strchr( invActHttp.answer, '\t' ) + 1 ) : 1;

			INV_Message( n > 1 ? va( "Thrown away: %i items", n ) : "Thrown away", qfalse );
			inv.fitOf = 0;		// a component gone may have been in a ship's gear
		}
		// what changed comes back as cmd:char too; asked now, so it shows at once
		inv.known = qfalse;
	}
	if ( HTTP_Poll( &invCrewHttp ) ) {
		inv.numCrew = 0;
		if ( invCrewHttp.status == 200 && !strncmp( invCrewHttp.answer, "ok", 2 ) ) {
			for ( const char *l = strchr( invCrewHttp.answer, '\n' ); l && inv.numCrew < INV_MAX_CREW; l = strchr( l, '\n' ) ) {
				l++;
				if ( !strncmp( l, "crew\t", 5 ) ) {
					const char *e = strchr( l + 5, '\n' );
					const int n = Q_min( e ? (int)( e - l - 5 ) : (int)strlen( l + 5 ), 63 );

					Q_strncpyz( inv.crew[inv.numCrew], l + 5, n + 1 );
					inv.numCrew++;
				}
			}
		} else {
			INV_Message( invCrewHttp.answer[0] ? invCrewHttp.answer : "C1B3R didn't answer", qtrue );
		}
	}
	if ( HTTP_Poll( &invLookHttp ) ) {
		if ( invLookHttp.status == 200 && !strncmp( invLookHttp.answer, "ok\t", 3 ) ) {
			const int version = atoi( invLookHttp.answer + 3 );

			INV_ReadLook( invLookHttp.answer );
			if ( inv.lookDirty ) {
				// it was a save: the ship drawn in space takes it
				CL_Space_LookChanged( inv.lookOf, version );
				INV_Message( "Look saved", qfalse );
			}
			inv.lookDirty = qfalse;
		} else {
			INV_Message( invLookHttp.answer[0] ? invLookHttp.answer : "C1B3R didn't answer", qtrue );
		}
	}
	if ( HTTP_Poll( &invFitHttp ) ) {
		if ( invFitHttp.status == 200 && !strncmp( invFitHttp.answer, "ok", 2 ) ) {
			inv.numSlots = inv.numHave = inv.numStats = inv.numGuns = 0;
			for ( const char *l = strchr( invFitHttp.answer, '\n' ); l; l = strchr( l, '\n' ) ) {
				char line[512], *f[10];
				int n = 0;

				l++;
				Q_strncpyz( line, l, sizeof( line ) );
				line[strcspn( line, "\n" )] = '\0';
				for ( char *p = line; p && n < 10; n++ ) {
					f[n] = p;
					p = strchr( p, '\t' );
					if ( p )
						*p++ = '\0';
				}
				if ( !strcmp( f[0], "budget" ) && n >= 5 ) {
					for ( int k = 0; k < 4; k++ )
						inv.fitBudget[k] = (float)atof( f[k + 1] );
				} else if ( !strcmp( f[0], "slot" ) && n >= 5 && inv.numSlots < (int)ARRAY_LEN( inv.fitSlotName ) ) {
					Q_strncpyz( inv.fitSlotName[inv.numSlots], f[1], sizeof( inv.fitSlotName[0] ) );
					inv.fitCompId[inv.numSlots] = strcmp( f[2], "-" ) ? atoi( f[2] ) : 0;
					Q_strncpyz( inv.fitComp[inv.numSlots], strcmp( f[3], "-" ) ? f[3] : "", sizeof( inv.fitComp[0] ) );
					inv.numSlots++;
				} else if ( !strcmp( f[0], "have" ) && n >= 9 && inv.numHave < (int)ARRAY_LEN( inv.fitHave ) ) {
					auto &h = inv.fitHave[inv.numHave++];

					h.id = atoi( f[1] );
					Q_strncpyz( h.name, f[2], sizeof( h.name ) );
					Q_strncpyz( h.slot, f[3], sizeof( h.slot ) );
					h.where = strcmp( f[5], "-" ) ? atoi( f[5] ) : 0;
					h.mass = (float)atof( f[6] );
					h.energy = (float)atof( f[7] );
					Q_strncpyz( h.says, strcmp( f[8], "-" ) ? f[8] : "", sizeof( h.says ) );
				} else if ( !strcmp( f[0], "stat" ) && n >= 4 && inv.numStats < (int)ARRAY_LEN( inv.fitStat ) ) {
					auto &st = inv.fitStat[inv.numStats++];

					Q_strncpyz( st.key, f[1], sizeof( st.key ) );
					st.base = (float)atof( f[2] );
					st.fitted = (float)atof( f[3] );
				} else if ( !strcmp( f[0], "gun" ) && n >= 6 && inv.numGuns < 2 ) {
					// gun <1|2> <kind> <damage> <ms between shots> <shots|0>
					auto &g = inv.fitGun[inv.numGuns++];

					Q_strncpyz( g.kind, f[2], sizeof( g.kind ) );
					g.damage = (float)atof( f[3] );
					g.refire = (float)atof( f[4] );
					g.ammo = atoi( f[5] );
				} else if ( !strcmp( f[0], "live" ) && n >= 2 ) {
					CL_Space_Refit( f[1] );		// docked in it: it flies by the new numbers from now
				}
			}
		} else {
			INV_Message( invFitHttp.answer[0] ? invFitHttp.answer : "C1B3R didn't answer", qtrue );
		}
	}
	if ( HTTP_Poll( &invTheirsHttp ) ) {
		if ( invTheirsHttp.status == 200 && !strncmp( invTheirsHttp.answer, "ok", 2 ) ) {
			inv.numTheirs = INV_ReadItems( invTheirsHttp.answer, inv.theirs, INV_MAX );
			inv.theirsScroll = 0;
		} else {
			inv.numTheirs = 0;
			inv.theirsOf[0] = '\0';
			INV_Message( invTheirsHttp.answer[0] ? invTheirsHttp.answer : "C1B3R didn't answer", qtrue );
		}
	}
	// asked while it's open; and while a visor's worn, so one given away (or another character played) comes off
	if ( ( inv.open || CL_Vision_GearItem() >= 0 ) && !inv.known && CL_Presence_Session() )
		INV_AskList();
}

// whether you carry an item of that kind whose name has the word in it (any case, NULL: any name):
// 1 yes, 0 no (or C1B3R won't say), -1 not known yet (asked now)
int CL_Inventory_Carries( const char *kind, const char *word ) {
	if ( !CL_Presence_Session() )
		return 0;
	if ( !inv.known ) {
		INV_AskList();
		return inv.known ? -1 : 0;
	}
	if ( invListHttp.state == HTTP_BUSY )
		return -1;
	if ( inv.refused )
		return 0;
	for ( int i = 0; i < inv.num; i++ ) {
		const invItem_t *it = &inv.items[i];

		if ( Q_stricmp( it->kind, kind ) )
			continue;
		// an instrument's own, or (none said) its name
		if ( !word || ( it->instrument[0] ? !Q_stricmp( it->instrument, word ) : Q_stristr( it->name, word ) != NULL ) )
			return 1;
	}
	return 0;
}

// cmd:char/<client>/<version>: a character changed on this server; ours asked again
void CL_Inventory_CharHook( char **argv, int argc ) {
	if ( argc >= 1 && argv[0][0] && atoi( argv[0] ) == clc.clientNum )
		inv.known = qfalse;
}

/*
===============================================================================

An item's model, turning

===============================================================================
*/

static void INV_FreeView( void ) {
	CL_G2_FreeLater( &invView.g2 );		// Launch closes it while its preview is still to be drawn
	memset( &invView, 0, sizeof( invView ) );
}

// the saber a hilt is: the one it was made for, or the one carried
static const char *INV_SaberOf( const invItem_t *it ) {
	return it->saber[0] ? it->saber : Cvar_VariableString( "saber1" );
}

// the model an item is shown with: its own, or a hilt's saber's
static const char *INV_ModelOf( const invItem_t *it ) {
	static clSaber_t saber;
	static char saberOf[MAX_QPATH];

	if ( it->model[0] )
		return it->model;
	// a datapad: the one held in the hand (the holster's)
	if ( !Q_stricmp( it->kind, "datapad" ) )
		return CL_Holster_DatapadModel();
	if ( Q_stricmp( it->kind, "hilt" ) )
		return "";
	if ( Q_stricmp( INV_SaberOf( it ), saberOf ) ) {
		Q_strncpyz( saberOf, INV_SaberOf( it ), sizeof( saberOf ) );
		if ( !CL_Saber_Find( saberOf, &saber ) )
			memset( &saber, 0, sizeof( saber ) );
	}
	return saber.model;
}

static void INV_SetView( const char *path ) {
	if ( invView.tried && !Q_stricmp( invView.path, path ) )
		return;
	INV_FreeView();
	invView.tried = qtrue;
	Q_strncpyz( invView.path, path, sizeof( invView.path ) );
	if ( !path[0] || FS_ReadFile( path, NULL ) <= 0 )
		return;
	if ( !Q_stricmp( COM_GetExtension( path ), "glm" ) ) {
		if ( CL_GlmBounds( path, invView.mins, invView.maxs ) )
			return;
		if ( re->G2API_InitGhoul2Model( &invView.g2, path, 0, 0, 0, 0, 0 ) < 0 || !invView.g2 ) {
			invView.g2 = NULL;
			return;
		}
		invView.skin = CL_Space_DefaultSkin( path );
	} else {
		invView.model = re->RegisterModel( path );
		if ( !invView.model )
			return;
		re->ModelBounds( invView.model, invView.mins, invView.maxs );
	}
	invView.ok = qtrue;
}

/*
===============================================================================

Drawing: the tools' look

===============================================================================
*/

static void INV_Fill( float x, float y, float w, float h, const float *color ) {
	re->SetColor( color );
	re->DrawStretchPic( x, y, w, h, 0, 0, 0, 0, cls.whiteShader );
	re->SetColor( NULL );
}

static void INV_Box( float x, float y, float w, float h, const float *fill ) {
	INV_Fill( x, y, w, h, fill );
	INV_Fill( x, y, w, 1, ivBorder );
	INV_Fill( x, y + h - 1, w, 1, ivBorder );
	INV_Fill( x, y, 1, h, ivBorder );
	INV_Fill( x + w - 1, y, 1, h, ivBorder );
}

// one line, colour codes in it drawn as colours (RPMod's too); cut with ... to fit w
static void INV_Text( float x, float y, float w, const char *text, const float *color, int font, float scale, qboolean centred ) {
	WG_TypedText( x, y, w, text, color, font, scale, centred, qtrue );
}

static qboolean INV_InRect( float x, float y, float w, float h ) {
	if ( WG_PopupHover( inv.cursorX, inv.cursorY ) )
		return qfalse;
	return (qboolean)( inv.cursorX >= x && inv.cursorX < x + w && inv.cursorY >= y && inv.cursorY < y + h );
}

static qboolean INV_Clicked( float x, float y, float w, float h ) {
	if ( !inv.click || inv.clickX < x || inv.clickX >= x + w || inv.clickY < y || inv.clickY >= y + h )
		return qfalse;
	inv.click = qfalse;
	if ( inv.clickSound )
		S_StartLocalSound( inv.clickSound, CHAN_LOCAL_SOUND );
	return qtrue;
}

// the shared - value + control, in the window's look and with its mouse (the wheel for an open list)
static void INV_PopStyle( wgStyle_t *style ) {
	memset( style, 0, sizeof( *style ) );
	style->font = inv.font;
	style->scale = IV_TEXT;
	style->lineH = IV_CTRL_H;
	style->padX = 4.0f;
	style->padY = 2.0f;
	style->fill = ivItem;
	style->border = ivBorder;
	style->text = ivWhite;
	style->dim = ivDim;
}

static void INV_PopMouse( wgMouse_t *m ) {
	const qboolean over = WG_PopupHover( inv.cursorX, inv.cursorY );

	m->cursorX = over ? -1.0f : inv.cursorX;
	m->cursorY = over ? -1.0f : inv.cursorY;
	m->click = &inv.click;
	m->clickX = inv.clickX;
	m->clickY = inv.clickY;
	m->wheel = WG_PopupOpen() ? &inv.wheel : NULL;
}

static qboolean INV_Button( float x, float y, float w, const char *label, qboolean on, qboolean enabled ) {
	INV_Box( x, y, w, IV_CTRL_H, on ? ivItemOn : enabled && INV_InRect( x, y, w, IV_CTRL_H ) ? ivItemHover : ivItem );
	INV_Text( x, y + 2, w, label, enabled ? ivWhite : ivDim, inv.font, IV_TEXT, qtrue );
	return enabled ? INV_Clicked( x, y, w, IV_CTRL_H ) : qfalse;
}

static void INV_Style( wgStyle_t *style ) {
	memset( style, 0, sizeof( *style ) );
	style->font = inv.font;
	style->scale = IV_TEXT;
	style->lineH = 13.0f;
	style->padX = 4;
	style->padY = 2;
	style->fill = ivField;
	style->border = ivBorder;
	style->text = ivWhite;
	style->dim = ivDim;
}

// wrapped text at x, y in w, at most maxH tall: the height it took
static float INV_Para( float x, float y, float w, float maxH, const char *text, const float *color ) {
	wgStyle_t style;
	int lines;

	INV_Style( &style );
	lines = Q_min( WG_TextLines( &style, text, w ), (int)( maxH / style.lineH ) );
	WG_DrawText( &style, x, y, w, text, 0, lines, color );
	return lines * style.lineH;
}

// a text field, known by its number
static void INV_Field( float x, float y, float w, float h, char *buf, int which, const char *placeholder, qboolean box ) {
	wgStyle_t style;

	INV_Style( &style );
	INV_Box( x, y, w, h, ivField );
	if ( inv.focus == which )
		INV_Fill( x, y + h - 1, w, 1, ivOrange );		// the one typed in
	if ( box )
		WG_TextBox( &style, x, y, w, h, buf, (qboolean)( inv.focus == which ), placeholder, inv.cursorX, inv.cursorY );
	else
		WG_Field( &style, x, y, w, h, buf, (qboolean)( inv.focus == which ), placeholder, inv.cursorX, inv.cursorY );
	// a field grows down while it's typed in; a box doesn't
	if ( INV_Clicked( x, y, w, box ? h : WG_FieldHeight( &style, w, h, buf, (qboolean)( inv.focus == which ) ) ) ) {
		if ( inv.focus != which )
			WG_EditReset();
		inv.focus = which;
		WG_FieldClick( buf, inv.clickX, inv.clickY );
	}
}

// each kind's picture, drawn in its square
static void INV_Icon( const char *kind, float x, float y, float size ) {
	INV_Box( x, y, size, size, ivField );
	if ( !Q_stricmp( kind, "datapad" ) ) {
		INV_Fill( x + size * 0.28f, y + size * 0.15f, size * 0.44f, size * 0.7f, ivOrange );
		INV_Fill( x + size * 0.34f, y + size * 0.22f, size * 0.32f, size * 0.4f, ivField );
	} else if ( !Q_stricmp( kind, "commlink" ) ) {
		INV_Fill( x + size * 0.36f, y + size * 0.35f, size * 0.28f, size * 0.5f, ivOrange );
		INV_Fill( x + size * 0.56f, y + size * 0.12f, size * 0.06f, size * 0.25f, ivWhite );
	} else if ( !Q_stricmp( kind, "hilt" ) ) {
		INV_Fill( x + size * 0.44f, y + size * 0.38f, size * 0.12f, size * 0.5f, ivOrange );
		INV_Fill( x + size * 0.4f, y + size * 0.32f, size * 0.2f, size * 0.08f, ivWhite );
		INV_Fill( x + size * 0.47f, y + size * 0.1f, size * 0.06f, size * 0.22f, ivGreen );
	} else if ( !Q_stricmp( kind, "component" ) ) {
		INV_Fill( x + size * 0.28f, y + size * 0.3f, size * 0.44f, size * 0.4f, ivOrange );
		INV_Fill( x + size * 0.36f, y + size * 0.2f, size * 0.08f, size * 0.6f, ivWhite );
		INV_Fill( x + size * 0.56f, y + size * 0.2f, size * 0.08f, size * 0.6f, ivWhite );
	} else if ( !Q_stricmp( kind, "gear" ) ) {
		// a visor: its band, two lenses
		INV_Fill( x + size * 0.14f, y + size * 0.4f, size * 0.72f, size * 0.1f, ivOrange );
		INV_Fill( x + size * 0.2f, y + size * 0.36f, size * 0.24f, size * 0.24f, ivGreen );
		INV_Fill( x + size * 0.56f, y + size * 0.36f, size * 0.24f, size * 0.24f, ivGreen );
	} else if ( !Q_stricmp( kind, "ship" ) ) {
		INV_Fill( x + size * 0.18f, y + size * 0.46f, size * 0.64f, size * 0.12f, ivOrange );
		INV_Fill( x + size * 0.42f, y + size * 0.25f, size * 0.16f, size * 0.5f, ivWhite );
	} else {
		INV_Fill( x + size * 0.24f, y + size * 0.32f, size * 0.52f, size * 0.44f, ivOrange );
		INV_Fill( x + size * 0.24f, y + size * 0.32f, size * 0.52f, size * 0.08f, ivWhite );
	}
}

// a row of a list: its picture, name and what it is; qtrue when clicked
static qboolean INV_Row( float x, float y, float w, const invItem_t *it, qboolean on ) {
	const qboolean hover = INV_InRect( x, y, w, IV_ROW_H - 2 );

	INV_Box( x, y, w, IV_ROW_H - 2, on ? ivItemOn : hover ? ivItemHover : ivItem );
	INV_Icon( it->kind, x + 3, y + 3, IV_ROW_H - 8 );
	INV_Text( x + IV_ROW_H, y + 2, w - IV_ROW_H - 4, it->name, on || hover ? ivWhite : ivOrange, inv.titleFont, IV_ITEM, qfalse );
	INV_Text( x + IV_ROW_H, y + 14, w - IV_ROW_H - 4, va( "%s%s", !Q_stricmp( it->kind, "component" ) && it->shipType[0] ? it->shipType : it->kind, it->shown ? "  -  on Inspect" : "" ), ivDim, inv.font, IV_SMALL, qfalse );
	return INV_Clicked( x, y, w, IV_ROW_H - 2 );
}

/*
===============================================================================

The list's tabs: Items (everything else), Ships, and under Ships its Components, by their slot

===============================================================================
*/

enum { INV_TAB_ITEMS, INV_TAB_SHIPS, INV_TAB_COMPONENTS };

// the components' categories, in the Gear's order: a component's type starts with its slot's word (shield_mk1)
static const char *invCategories[][2] = {
	{ "booster", "Boosters" }, { "shield", "Shield generators" }, { "armor", "Armor" }, { "frame", "Frames" },
	{ "capacitor", "Capacitors" }, { "weapon", "Weapons" }, { "droid", "Droid interfaces" }, { "", "Other" },
};
#define INV_NUM_CATEGORIES	( (int)ARRAY_LEN( invCategories ) )
#define IV_HEAD_H			16.0f		// a category's header row

static int INV_Category( const invItem_t *it ) {
	static const char *weapons[] = { "weapon", "laser", "ion", "torpedo", "missile" };		// every kind of gun is a weapon
	const char *type = it->shipType;
	const size_t len = strcspn( type, "_" );

	for ( size_t i = 0; i < ARRAY_LEN( weapons ); i++ )
		if ( len == strlen( weapons[i] ) && !Q_stricmpn( type, weapons[i], (int)len ) )
			return 5;
	for ( int c = 0; c < INV_NUM_CATEGORIES - 1; c++ )
		if ( len == strlen( invCategories[c][0] ) && !Q_stricmpn( type, invCategories[c][0], (int)len ) )
			return c;
	return INV_NUM_CATEGORIES - 1;
}

static int INV_TabOf( const invItem_t *it ) {
	return !Q_stricmp( it->kind, "ship" ) ? INV_TAB_SHIPS : !Q_stricmp( it->kind, "component" ) ? INV_TAB_COMPONENTS : INV_TAB_ITEMS;
}

static int INV_TabCount( int tab ) {
	int n = 0;

	for ( int i = 0; i < inv.num; i++ )
		n += INV_TabOf( &inv.items[i] ) == tab;
	return n;
}

// a row of the list: an item (its index in inv.items), or a category's header (item -1)
typedef struct {
	int		item;
	int		category;
} invViewRow_t;

static qboolean INV_ViewBefore( const invItem_t *a, const invItem_t *b ) {
	const int t = Q_stricmp( a->shipType, b->shipType );

	return (qboolean)( t ? t < 0 : Q_stricmp( a->name, b->name ) < 0 );
}

// the tab's rows: in C1B3R's order, components by category (a header over each), then type, then name
static int INV_BuildView( int tab, invViewRow_t *out, int max ) {
	int n = 0;

	if ( tab != INV_TAB_COMPONENTS ) {
		for ( int i = 0; i < inv.num && n < max; i++ )
			if ( INV_TabOf( &inv.items[i] ) == tab )
				out[n++] = { i, -1 };
		return n;
	}
	for ( int c = 0; c < INV_NUM_CATEGORIES; c++ ) {
		const int head = n;

		for ( int i = 0; i < inv.num && n < max; i++ ) {
			const invItem_t *it = &inv.items[i];
			int at;

			if ( INV_TabOf( it ) != INV_TAB_COMPONENTS || INV_Category( it ) != c )
				continue;
			if ( n == head ) {
				out[n++] = { -1, c };
				if ( n >= max )
					break;
			}
			// kept in order as it goes in
			for ( at = n; at > head + 1 && INV_ViewBefore( it, &inv.items[out[at - 1].item] ); at-- )
				out[at] = out[at - 1];
			out[at] = { i, c };
			n++;
		}
	}
	return n;
}

static float INV_ViewRowH( const invViewRow_t *r ) {
	return r->item < 0 ? IV_HEAD_H : IV_ROW_H;
}

// the tab's list in its box, scrolled by rows: the item clicked (its index in inv.items), -1 none
static int INV_ViewList( float x, float y, float w, float h, const invViewRow_t *rows, int num, int *scroll, int on ) {
	const float bottom = y + h;
	float tail = 0.0f;
	int maxScroll = num;
	qboolean bar;
	float rw;
	int clicked = -1;

	// the furthest it scrolls: the last rows just filling the box
	while ( maxScroll > 0 && tail + INV_ViewRowH( &rows[maxScroll - 1] ) <= h ) {
		maxScroll--;
		tail += INV_ViewRowH( &rows[maxScroll] );
	}
	bar = WG_Scrollbar( x + w - WG_SCROLL_W, y, h, num, num - maxScroll, scroll, inv.cursorX, inv.cursorY, &inv.click, inv.clickX, inv.clickY );
	rw = w - ( bar ? WG_SCROLL_W + 2 : 0 );
	*scroll = Com_Clampi( 0, maxScroll, *scroll );
	for ( int r = *scroll; r < num; r++ ) {
		const float rh = INV_ViewRowH( &rows[r] );

		if ( y + rh > bottom + 0.5f )
			break;
		if ( rows[r].item < 0 ) {
			INV_Text( x + 2, y + 3, rw - 4, invCategories[rows[r].category][1], ivYellow, inv.font, IV_SMALL, qfalse );
		} else if ( INV_Row( x, y, rw, &inv.items[rows[r].item], (qboolean)( inv.items[rows[r].item].id == on ) ) ) {
			clicked = rows[r].item;
		}
		y += rh;
	}
	return clicked;
}

// the tabs over the list: Items and Ships, and under Ships, Ships and Components; how far down they reach
static float INV_DrawTabs( float x, float y, float w ) {
	const int ships = INV_TabCount( INV_TAB_SHIPS ), comps = INV_TabCount( INV_TAB_COMPONENTS );
	const float half = ( w - 4 ) * 0.5f;
	const qboolean space = (qboolean)( inv.tab != INV_TAB_ITEMS );
	int want = inv.tab;

	if ( INV_Button( x, y, half, va( "Items (%i)", INV_TabCount( INV_TAB_ITEMS ) ), (qboolean)!space, qtrue ) )
		want = INV_TAB_ITEMS;
	if ( INV_Button( x + half + 4, y, half, va( "Ships (%i)", ships + comps ), space, qtrue ) && !space )
		want = INV_TAB_SHIPS;
	y += IV_CTRL_H + 4;
	if ( space ) {
		const float sub = ( w - 16 - 4 ) * 0.5f;

		if ( INV_Button( x + 16, y, sub, va( "Ships (%i)", ships ), (qboolean)( inv.tab == INV_TAB_SHIPS ), qtrue ) )
			want = INV_TAB_SHIPS;
		if ( INV_Button( x + 16 + sub + 4, y, sub, va( "Components (%i)", comps ), (qboolean)( inv.tab == INV_TAB_COMPONENTS ), qtrue ) )
			want = INV_TAB_COMPONENTS;
		y += IV_CTRL_H + 4;
	}
	if ( want != inv.tab ) {
		inv.tab = want;
		inv.scroll = 0;
	}
	return y;
}

/*
===============================================================================

A ship's look: skin, paint, trim, parts (space travel; C1B3R keeps it)

===============================================================================
*/

// parts to bolt on: the base game's own models
static const char *invParts[][2] = {
	{ "Antenna", "models/map_objects/imperial/antenna.md3" }, { "Dish", "models/map_objects/imperial/dish.md3" },
	{ "Turret", "models/map_objects/hoth/turret_top_new.md3" }, { "Fin", "models/map_objects/hoth/ion_bigfin.md3" },
	{ "Fuel tank", "models/map_objects/imperial/tank.md3" }, { "Engine pods", "models/map_objects/bespin/twinpodcc.md3" },
	{ "Hull plate", "models/map_objects/danger/ship_part01.md3" }, { "Hull section", "models/map_objects/danger/ship_part03.md3" },
	{ "Hull wing", "models/map_objects/danger/ship_part05.md3" }, { "Rocket pod", "models/items/rockets.md3" },
	{ "Landing light", "models/map_objects/desert/landing_light.md3" }, { "Vent", "models/map_objects/factory/vent.md3" },
	{ "Pipes", "models/map_objects/hoth/pipes.md3" }, { "Cargo", "models/map_objects/danger/ship_item02.md3" },
};
// paint: none, then colours (how strong: the look's 4th byte)
static const byte invSwatches[][3] = { { 0, 0, 0 }, { 235, 235, 230 }, { 35, 35, 38 }, { 120, 120, 125 }, { 185, 40, 35 }, { 220, 115, 30 },
	{ 215, 190, 45 }, { 50, 140, 60 }, { 40, 145, 150 }, { 45, 80, 185 }, { 115, 60, 165 }, { 165, 135, 95 } };

static const char *INV_PartName( const char *model ) {
	for ( size_t i = 0; i < ARRAY_LEN( invParts ); i++ )
		if ( !Q_stricmp( model, invParts[i][1] ) )
			return invParts[i][0];
	return COM_SkipPath( (char *)model );
}

static void INV_ReadLook( const char *answer ) {
	const char *l = answer;

	inv.lookSkin[0] = '\0';
	inv.lookEngine = qfalse;
	memset( inv.lookPaint, 0, 4 );
	memset( inv.lookTrim, 0, 4 );
	inv.numParts = 0;
	while ( ( l = strchr( l, '\n' ) ) != NULL ) {
		char line[512], *tab;

		l++;
		Q_strncpyz( line, l, sizeof( line ) );
		line[strcspn( line, "\n" )] = '\0';
		if ( !( tab = strchr( line, '\t' ) ) )
			continue;
		*tab++ = '\0';
		if ( !strcmp( line, "skin" ) ) {
			Q_strncpyz( inv.lookSkin, tab, sizeof( inv.lookSkin ) );
		} else if ( !strcmp( line, "paint" ) || !strcmp( line, "trim" ) ) {
			int c[4] = { 0, 0, 0, 0 };
			byte *out = !strcmp( line, "paint" ) ? inv.lookPaint : inv.lookTrim;

			sscanf( tab, "%i %i %i %i", &c[0], &c[1], &c[2], &c[3] );
			for ( int k = 0; k < 4; k++ )
				out[k] = (byte)Com_Clampi( 0, 255, c[k] );
		} else if ( !strcmp( line, "engine" ) ) {
			inv.lookEngine = (qboolean)( sscanf( tab, "%f %f %f %f %f %f %f", &inv.engineOrg[0], &inv.engineOrg[1], &inv.engineOrg[2],
				&inv.enginePitch, &inv.engineYaw, &inv.engineSpread, &inv.engineSize ) == 7 );
		} else if ( !strcmp( line, "part" ) && inv.numParts < (int)ARRAY_LEN( inv.lookPart ) ) {
			auto &p = inv.lookPart[inv.numParts];
			char *nums = strchr( tab, '\t' );

			if ( !nums )
				continue;
			*nums++ = '\0';
			Q_strncpyz( p.model, tab, sizeof( p.model ) );
			if ( sscanf( nums, "%f %f %f %f %f %f %f", &p.org[0], &p.org[1], &p.org[2], &p.ang[0], &p.ang[1], &p.ang[2], &p.scale ) == 7 ) {
				p.h = re->RegisterModel( p.model );
				inv.numParts++;
			}
		}
	}
	inv.lookKnown = qtrue;
	if ( inv.partSel != INV_ENGINE )
		inv.partSel = Com_Clampi( -1, inv.numParts - 1, inv.partSel );
}

static void INV_Look( int item, qboolean save ) {
	std::string lines;

	if ( invLookHttp.state == HTTP_BUSY )
		return;
	inv.lookOf = item;
	if ( !save ) {
		INV_Post( &invLookHttp, "/v2/space/look", va( ",\"item\":%i", item ) );
		return;
	}
	if ( inv.lookSkin[0] )
		lines += va( "skin\t%s\n", inv.lookSkin );
	if ( inv.lookPaint[3] )
		lines += va( "paint\t%i %i %i %i\n", inv.lookPaint[0], inv.lookPaint[1], inv.lookPaint[2], inv.lookPaint[3] );
	if ( inv.lookTrim[3] )
		lines += va( "trim\t%i %i %i %i\n", inv.lookTrim[0], inv.lookTrim[1], inv.lookTrim[2], inv.lookTrim[3] );
	if ( inv.lookEngine )
		lines += va( "engine\t%g %g %g %g %g %g %g\n", inv.engineOrg[0], inv.engineOrg[1], inv.engineOrg[2], inv.enginePitch, inv.engineYaw,
			inv.engineSpread, inv.engineSize );
	for ( int i = 0; i < inv.numParts; i++ ) {
		const auto &p = inv.lookPart[i];

		lines += va( "part\t%s\t%g %g %g %g %g %g %g\n", p.model, p.org[0], p.org[1], p.org[2], p.ang[0], p.ang[1], p.ang[2], p.scale );
	}
	INV_Post( &invLookHttp, "/v2/space/look", va( ",\"item\":%i,\"action\":\"set\"", item ) + INV_Str( "look", lines.c_str() ) );
}

// the look on the 3D view's model: its skin, paint, its parts and their trim
static void INV_AddLookPreview( refEntity_t *ent ) {
	static qhandle_t paint;
	char dir[MAX_QPATH];

	if ( !paint )
		paint = re->RegisterShader( "rpmod/paint" );
	if ( inv.lookSkin[0] ) {
		Q_strncpyz( dir, invView.path, sizeof( dir ) );
		*( strrchr( dir, '/' ) ? strrchr( dir, '/' ) : dir ) = '\0';
		ent->customSkin = re->RegisterSkin( va( "%s/model_%s.skin", dir, inv.lookSkin ) );
	}
	re->AddRefEntityToScene( ent );
	if ( inv.lookPaint[3] && paint ) {
		refEntity_t p = *ent;
		const float k = inv.lookPaint[3] / 255.0f;

		p.customShader = paint;
		p.customSkin = 0;
		for ( int i = 0; i < 3; i++ )
			p.shaderRGBA[i] = (byte)( 255.0f + ( inv.lookPaint[i] - 255.0f ) * k );
		re->AddRefEntityToScene( &p );
	}
	// its engine, placed by hand: the glow and its jet, where they'll be (blinking while it's picked)
	if ( inv.lookEngine && !( inv.partSel == INV_ENGINE && ( cls.realtime / 250 ) & 1 ) ) {
		static qhandle_t engine;
		const byte glow[4] = { 255, 200, 150, 255 };
		vec3_t at, dirAng, local, back, axis[3];
		const float size = 40.0f * inv.engineSize;

		if ( !engine )
			engine = re->RegisterShader( "gfx/effects/engine" );
		for ( int i = 0; i < 3; i++ ) {
			VectorCopy( ent->axis[i], axis[i] );
			VectorNormalize( axis[i] );
		}
		VectorSet( dirAng, inv.enginePitch, 180.0f + inv.engineYaw, 0.0f );
		AngleVectors( dirAng, local, NULL, NULL );
		for ( int c = 0; c < 3; c++ )
			back[c] = local[0] * axis[0][c] + local[1] * axis[1][c] + local[2] * axis[2][c];
		for ( int n = 0; n < ( inv.engineSpread > 0.0f ? 2 : 1 ); n++ ) {
			refEntity_t g;

			VectorCopy( ent->origin, at );
			for ( int i = 0; i < 3; i++ )
				VectorMA( at, inv.engineOrg[i] * invView.g2Scale, ent->axis[i], at );
			if ( inv.engineSpread > 0.0f )
				VectorMA( at, ( n ? 0.5f : -0.5f ) * inv.engineSpread * invView.g2Scale, ent->axis[1], at );
			memset( &g, 0, sizeof( g ) );
			g.reType = RT_SPRITE;
			VectorCopy( at, g.origin );
			g.radius = size * 0.5f;
			g.customShader = engine;
			memcpy( g.shaderRGBA, glow, 4 );
			re->AddRefEntityToScene( &g );
			g.reType = RT_LINE;
			VectorMA( at, size * 2.0f, back, g.oldorigin );
			g.radius = size * 0.2f;
			re->AddRefEntityToScene( &g );
		}
	}
	for ( int n = 0; n < inv.numParts; n++ ) {
		const auto &lp = inv.lookPart[n];
		refEntity_t part;
		vec3_t pa[3];

		if ( !lp.h )
			continue;
		memset( &part, 0, sizeof( part ) );
		part.reType = RT_MODEL;
		part.hModel = lp.h;
		part.renderfx = RF_NOSHADOW;
		VectorCopy( ent->origin, part.origin );
		for ( int i = 0; i < 3; i++ )
			VectorMA( part.origin, lp.org[i] * invView.g2Scale, ent->axis[i], part.origin );
		AnglesToAxis( lp.ang, pa );
		for ( int i = 0; i < 3; i++ )
			for ( int c = 0; c < 3; c++ )
				part.axis[i][c] = ( pa[i][0] * ent->axis[0][c] + pa[i][1] * ent->axis[1][c] + pa[i][2] * ent->axis[2][c] ) * lp.scale * invView.g2Scale;
		part.nonNormalizedAxes = qtrue;
		// the part picked blinks, to find it
		part.shaderRGBA[0] = part.shaderRGBA[1] = part.shaderRGBA[2] = part.shaderRGBA[3] = 255;
		if ( n == inv.partSel && ( cls.realtime / 250 ) & 1 )
			continue;
		re->AddRefEntityToScene( &part );
		if ( inv.lookTrim[3] && paint ) {
			const float k = inv.lookTrim[3] / 255.0f;

			part.customShader = paint;
			for ( int i = 0; i < 3; i++ )
				part.shaderRGBA[i] = (byte)( 255.0f + ( inv.lookTrim[i] - 255.0f ) * k );
			re->AddRefEntityToScene( &part );
		}
	}
}

static void INV_DrawView( float x, float y, float w, float h ) {
	const float xScale = cls.glconfig.vidWidth / (float)SCREEN_WIDTH, yScale = cls.glconfig.vidHeight / (float)SCREEN_HEIGHT;
	refdef_t refdef;
	refEntity_t ent;
	vec3_t center, size, angles;
	float radius, fovX, fovY = 30.0f;

	INV_Box( x, y, w, h, ivField );
	if ( !invView.ok ) {
		INV_Text( x, y + h * 0.5f - 6, w, invView.path[0] ? "You don't have its model" : "No model", ivDim, inv.font, IV_SMALL, qtrue );
		return;
	}
	VectorAdd( invView.mins, invView.maxs, center );
	VectorScale( center, 0.5f, center );
	VectorSubtract( invView.maxs, invView.mins, size );
	radius = Q_max( 2.0f, VectorLength( size ) * 0.5f );
	// a big one (a freighter) drawn smaller: the camera would be past what's drawn with no map (2048)
	{
		const float k = Q_min( 1.0f, 400.0f / radius );

		VectorScale( center, k, center );
		radius *= k;
		invView.g2Scale = k;
	}

	memset( &refdef, 0, sizeof( refdef ) );
	refdef.x = (int)( x * xScale ) + 1;
	refdef.y = (int)( y * yScale ) + 1;
	refdef.width = (int)( w * xScale ) - 2;
	refdef.height = (int)( h * yScale ) - 2;
	fovX = RAD2DEG( 2.0f * atanf( tanf( DEG2RAD( fovY * 0.5f ) ) * refdef.width / (float)refdef.height ) );
	refdef.fov_x = fovX;
	refdef.fov_y = fovY;
	VectorSet( angles, 10.0f, 180.0f, 0 );
	AnglesToAxis( angles, refdef.viewaxis );
	{
		const float dist = radius / sinf( DEG2RAD( Q_min( fovX, fovY ) * 0.5f ) ) * 1.05f;
		vec3_t fwd;

		AngleVectors( angles, fwd, NULL, NULL );
		VectorScale( fwd, -dist, refdef.vieworg );
	}
	refdef.rdflags = RDF_NOWORLDMODEL;
	refdef.time = cl.serverTime;

	// turning about its middle, which stays where the camera looks
	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_MODEL;
	ent.renderfx = RF_NOSHADOW;
	VectorSet( ent.angles, 0, (float)( cls.realtime % 10000 ) * 0.036f, 0 );
	AnglesToAxis( ent.angles, ent.axis );
	for ( int k = 0; k < 3; k++ )
		ent.origin[k] = -( ent.axis[0][k] * center[0] + ent.axis[1][k] * center[1] + ent.axis[2][k] * center[2] );
	ent.radius = radius;
	if ( invView.g2 ) {
		// a Ghoul2 model's textures come from its default skin (its own names aren't textures)
		char dir[MAX_QPATH];

		ent.ghoul2 = invView.g2;
		VectorSet( ent.modelScale, invView.g2Scale, invView.g2Scale, invView.g2Scale );
		(void)dir;
		ent.customSkin = invView.skin;
	} else {
		ent.hModel = invView.model;
		if ( invView.g2Scale < 1.0f ) {
			for ( int i = 0; i < 3; i++ )
				VectorScale( ent.axis[i], invView.g2Scale, ent.axis[i] );
			ent.nonNormalizedAxes = qtrue;
		}
		invView.g2Scale = 1.0f;		// its axes carry it: its parts' with them
	}

	re->ClearScene();
	if ( inv.looking && inv.lookKnown && inv.lookOf == inv.sel )
		INV_AddLookPreview( &ent );
	else
		re->AddRefEntityToScene( &ent );
	re->RenderScene( &refdef );
}

/*
===============================================================================

Your items

===============================================================================
*/

// the players on this server but you, the one aimed at first
static int INV_Players( int *out, int max ) {
	const int aimed = CL_AimedPlayer( INV_GIVE_RANGE );
	int n = 0;

	if ( aimed >= 0 && CL_PlayerSlotName( aimed )[0] )
		out[n++] = aimed;
	for ( int c = 0; c < MAX_CLIENTS && n < max; c++ ) {
		if ( c != clc.clientNum && c != aimed && CL_PlayerSlotName( c )[0] )
			out[n++] = c;
	}
	return n;
}

static void INV_Close( void );

// a visor that gives a vision: its technical setting says which
static qboolean INV_IsVisor( const invItem_t *it ) {
	return (qboolean)( !Q_stricmp( it->kind, "gear" ) && !Q_stricmp( it->gear, "visor" )
		&& ( !Q_stricmp( it->tech, "night" ) || !Q_stricmp( it->tech, "thermal" ) ) );
}

// a new gear item's, for C1B3R: ,"gear":"visor","tech":"night"
static std::string INV_GearFields( void ) {
	char gear[16], tech[16];

	Q_strncpyz( gear, invGears[Com_Clampi( 0, INV_NUM_GEARS - 1, inv.gear )], sizeof( gear ) );
	Q_strncpyz( tech, invTechs[Com_Clampi( 0, INV_NUM_TECHS - 1, inv.tech )], sizeof( tech ) );
	return INV_Str( "gear", Q_strlwr( gear ) ) + INV_Str( "tech", Q_strlwr( tech ) );
}

// what using it does: the datapad opens; qfalse when it's not for using
static qboolean INV_Usable( const invItem_t *it ) {
	return (qboolean)( !Q_stricmp( it->kind, "datapad" ) || !Q_stricmp( it->kind, "ship" ) || !Q_stricmp( it->kind, "instrument" ) || INV_IsVisor( it ) );
}

// your own datapad opens as it is; another opens on its own notes
static void INV_Use( const invItem_t *it ) {
	if ( !Q_stricmp( it->kind, "ship" ) ) {
		// flown from space; on a ship map, its helm taken with it (the map its inside)
		const int id = it->id;

		INV_Close();
		Cbuf_AddText( va( CL_Space_OnShipMap() ? "space helm %i\n" : "space launch %i\n", id ) );
		return;
	}
	if ( !Q_stricmp( it->kind, "datapad" ) ) {
		INV_Close();
		if ( it->starter )
			Cbuf_AddText( "datapad open\n" );
		else
			CL_Datapad_OpenItem( it->id, it->name, 0 );
	} else if ( !Q_stricmp( it->kind, "instrument" ) ) {
		// played: /instrument on the one it is (its own, or the one its name says)
		const char *which = it->instrument[0] ? it->instrument : "";

		for ( int i = 1; !which[0] && i < INV_NUM_INSTRUMENTS; i++ ) {
			if ( Q_stristr( it->name, invInstruments[i] ) )
				which = invInstruments[i];
		}
		INV_Close();
		Cbuf_AddText( va( "instrument %s\n", which ) );
	} else if ( INV_IsVisor( it ) ) {
		// put on (another worn comes off), or taken off
		if ( CL_Vision_GearItem() == it->id ) {
			CL_Vision_SetGear( it->id, NULL );
			INV_Message( va( "%s taken off", it->name ), qfalse );
		} else {
			CL_Vision_SetGear( it->id, it->tech );
			INV_Message( va( "%s on: %s vision", it->name, it->tech ), qfalse );
		}
	}
}

// one anyone can drop in the world (not the ones every character has)
// what can be thrown away from here: ships and ship components (anything else, staff take)
static qboolean INV_Discardable( const invItem_t *it ) {
	return (qboolean)( !Q_stricmp( it->kind, "ship" ) || !Q_stricmp( it->kind, "component" ) );
}

// a component's others of its type (its "type" is read as shipType), this one not counted
static int INV_Alike( const invItem_t *it ) {
	int n = 0;

	if ( Q_stricmp( it->kind, "component" ) || !it->shipType[0] )
		return 0;
	for ( int i = 0; i < inv.num; i++ ) {
		const invItem_t *o = &inv.items[i];

		if ( o->id != it->id && !Q_stricmp( o->kind, "component" ) && !Q_stricmp( o->shipType, it->shipType ) )
			n++;
	}
	return n;
}

static void INV_Discard( int item, qboolean same ) {
	INV_Act( "discard", "/v2/inv/discard", va( ",\"item\":%i%s", item, same ? ",\"same\":1" : "" ) );
}

static qboolean INV_Placeable( const invItem_t *it ) {
	return (qboolean)( !it->starter && Q_stricmp( it->kind, "ship" ) );
}

// a ship's crew: asked, added to (a player here) or taken from
static void INV_Crew( int item, const char *action, const std::string &whom ) {
	if ( invCrewHttp.state == HTTP_BUSY )
		return;
	inv.crewOf = item;
	INV_Post( &invCrewHttp, "/v2/space/crew", va( ",\"item\":%i,\"action\":\"%s\"", item, action ) + whom );
}

// who may fly it besides you, and the players here to add
static void INV_DrawCrew( const invItem_t *it, float x, float y, float w, float bottom ) {
	int players[MAX_CLIENTS], num;
	const float half = ( bottom - y - 14 ) * 0.45f;
	float ly;

	if ( inv.crewOf != it->id ) {
		inv.numCrew = 0;
		INV_Crew( it->id, "list", "" );
	}
	INV_Text( x, y, w, "Its crew: they may fly it too (from space, or its map's helm)", ivYellow, inv.font, IV_SMALL, qfalse );
	y += 14;
	if ( invCrewHttp.state == HTTP_BUSY && !inv.numCrew )
		INV_Text( x, y + 2, w, "Asking C1B3R...", ivDim, inv.font, IV_TEXT, qfalse );
	else if ( !inv.numCrew )
		INV_Text( x, y + 2, w, "No crew yet", ivDim, inv.font, IV_TEXT, qfalse );
	ly = y;
	for ( int i = 0; i < inv.numCrew && ly + 16 <= y + half; i++, ly += 18 ) {
		INV_Box( x, ly, w, 16, ivItem );
		INV_Text( x + 6, ly + 1, w - 80, inv.crew[i], ivWhite, inv.font, IV_TEXT, qfalse );
		if ( INV_Button( x + w - 70, ly, 70, "Remove", qfalse, qtrue ) ) {
			INV_Crew( it->id, "remove", INV_Str( "account", inv.crew[i] ) );
			return;
		}
	}
	y += half + 4;
	INV_Text( x, y, w, "Add a player here (their game must be linked):", ivYellow, inv.font, IV_SMALL, qfalse );
	y += 14;
	num = INV_Players( players, MAX_CLIENTS );
	if ( !num ) {
		INV_Text( x, y + 2, w, "Nobody else is on the server (or add an account on the web)", ivDim, inv.font, IV_TEXT, qfalse );
		return;
	}
	{
		const int visible = Q_max( 1, (int)( ( bottom - y ) / 18 ) );
		const qboolean bar = WG_Scrollbar( x + w - WG_SCROLL_W, y, visible * 18, num, visible, &inv.crewScroll, inv.cursorX, inv.cursorY,
			&inv.click, inv.clickX, inv.clickY );
		const float rw = w - ( bar ? WG_SCROLL_W + 2 : 0 );

		inv.crewScroll = Com_Clampi( 0, Q_max( 0, num - visible ), inv.crewScroll );
		for ( int i = inv.crewScroll; i < num && i < inv.crewScroll + visible; i++ ) {
			const float ry = y + ( i - inv.crewScroll ) * 18;

			INV_Box( x, ry, rw, 16, INV_InRect( x, ry, rw, 16 ) ? ivItemHover : ivItem );
			INV_Text( x + 6, ry + 1, rw - 60, CL_PlayerSlotName( players[i] ), ivWhite, inv.font, IV_TEXT, qfalse );
			INV_Text( x + rw - 40, ry + 2, 36, "add", ivDim, inv.font, IV_SMALL, qfalse );
			if ( INV_Clicked( x, ry, rw, 16 ) ) {
				INV_Crew( it->id, "add", va( ",\"client\":%i", players[i] ) );
				return;
			}
		}
	}
}

// the ship's fitting asked, or a component fitted into a slot (0: taken out)
static void INV_Fit( int item, const char *action, const char *slot, int component ) {
	if ( invFitHttp.state == HTTP_BUSY )
		return;
	inv.fitOf = item;
	INV_Post( &invFitHttp, "/v2/space/fit", va( ",\"item\":%i,\"action\":\"%s\"", item, action )
		+ ( slot ? INV_Str( "slot", slot ) : std::string() ) + ( component ? va( ",\"component\":%i", component ) : "" ) );
}

static const char *INV_StatName( const char *key ) {
	static const char *names[][2] = { { "hull", "Hull" }, { "armor", "Armor %" }, { "shield", "Shield" }, { "shieldRegen", "Shield regen" }, { "maxSpeed", "Speed" },
		{ "accel", "Acceleration" }, { "turnRate", "Turning" }, { "boost", "Boost" }, { "boostTime", "Boost time" }, { "damage", "Damage" },
		{ "refire", "Refire (ms)" }, { "heatShots", "Shots till hot" }, { "hyperTime", "Jump time %" }, { "massLimit", "Mass limit" } };

	for ( size_t i = 0; i < ARRAY_LEN( names ); i++ )
		if ( !Q_stricmp( key, names[i][0] ) )
			return names[i][1];
	return key;
}

// its slots (click one), what fits it, and what it all makes of the ship; mass and energy over it
static void INV_DrawFit( const invItem_t *it, float x, float y, float w, float bottom ) {
	const float colW = ( w - 4 ) * 0.5f;

	if ( inv.fitOf != it->id ) {
		inv.numSlots = inv.numHave = inv.numStats = 0;
		inv.fitSlot = -1;
		INV_Fit( it->id, "list", NULL, 0 );
	}
	if ( !inv.numSlots ) {
		INV_Text( x, y + 2, w, invFitHttp.state == HTTP_BUSY ? "Asking C1B3R..." : "No gear known", ivDim, inv.font, IV_TEXT, qfalse );
		return;
	}
	{
		const qboolean heavy = (qboolean)( inv.fitBudget[0] > inv.fitBudget[1] ), hungry = (qboolean)( inv.fitBudget[2] > inv.fitBudget[3] );

		INV_Text( x, y, colW, va( "Mass %g / %g", inv.fitBudget[0], inv.fitBudget[1] ), heavy ? ivOrange : ivYellow, inv.font, IV_SMALL, qfalse );
		INV_Text( x + colW + 4, y, colW, va( "Energy %g / %g", inv.fitBudget[2], inv.fitBudget[3] ), hungry ? ivOrange : ivYellow, inv.font, IV_SMALL, qfalse );
	}
	y += 14;
	// the slots, two columns
	for ( int i = 0; i < inv.numSlots; i++ ) {
		const float sx = x + ( i & 1 ) * ( colW + 4 ), sy = y + ( i / 2 ) * 18;
		const qboolean picked = (qboolean)( i == inv.fitSlot );

		INV_Box( sx, sy, colW, 16, picked ? ivItemHover : INV_InRect( sx, sy, colW, 16 ) ? ivItemHover : ivItem );
		INV_Text( sx + 4, sy + 2, 52, !strcmp( inv.fitSlotName[i], "weapon2" ) ? "Weapon 2" : va( "%c%s", toupper( inv.fitSlotName[i][0] ), inv.fitSlotName[i] + 1 ),
			ivDim, inv.font, IV_SMALL, qfalse );
		INV_Text( sx + 58, sy + 1, colW - 60, inv.fitComp[i][0] ? inv.fitComp[i] : "empty", inv.fitComp[i][0] ? ivWhite : ivDim, inv.font, IV_SMALL, qfalse );
		if ( INV_Clicked( sx, sy, colW, 16 ) ) {
			inv.fitSlot = picked ? -1 : i;
			inv.fitScroll = 0;
			return;
		}
	}
	y += ( ( inv.numSlots + 1 ) / 2 ) * 18 + 4;
	if ( inv.fitSlot >= 0 ) {
		// what this character carries for that slot: click one to fit it
		const char *slot = inv.fitSlotName[inv.fitSlot];
		const char *takes = !strcmp( slot, "weapon2" ) ? "weapon" : slot;		// the second weapon slot takes weapons
		int shown = 0;

		INV_Text( x, y, w - 84, !strcmp( slot, "weapon2" ) ? "Put in Weapon 2 (the right mouse button):" : va( "Put in the %s:", slot ),
			ivYellow, inv.font, IV_SMALL, qfalse );
		if ( inv.fitCompId[inv.fitSlot] && INV_Button( x + w - 80, y - 2, 80, "Take it out", qfalse, qtrue ) ) {
			INV_Fit( it->id, "unfit", slot, 0 );
			return;
		}
		y += 16;
		{
			// those of that slot, scrolled when they don't all fit under the slots
			int match[ARRAY_LEN( inv.fitHave )];
			const int visible = Q_max( 1, (int)( ( bottom - y + 2 ) / 28 ) );

			for ( int i = 0; i < inv.numHave; i++ ) {
				if ( !Q_stricmp( inv.fitHave[i].slot, takes ) )
					match[shown++] = i;
			}
			if ( shown ) {
				const qboolean bar = WG_Scrollbar( x + w - WG_SCROLL_W, y, visible * 28 - 2, shown, visible, &inv.fitScroll, inv.cursorX, inv.cursorY,
					&inv.click, inv.clickX, inv.clickY );
				const float rw = w - ( bar ? WG_SCROLL_W + 2 : 0 );

				inv.fitScroll = Com_Clampi( 0, Q_max( 0, shown - visible ), inv.fitScroll );
				for ( int r = inv.fitScroll; r < shown && r < inv.fitScroll + visible; r++ ) {
					const auto &h = inv.fitHave[match[r]];
					const qboolean here = (qboolean)( h.id == inv.fitCompId[inv.fitSlot] );

					INV_Box( x, y, rw, 26, here ? ivItemHover : INV_InRect( x, y, rw, 26 ) ? ivItemHover : ivItem );
					INV_Text( x + 4, y + 1, rw - 8, va( "%s%s", h.name, here ? "  (fitted)" : h.where ? va( "  (in ship #%i)", h.where ) : "" ),
						ivWhite, inv.font, IV_SMALL, qfalse );
					INV_Text( x + 4, y + 13, rw - 8, va( "mass %g, energy %g: %s", h.mass, h.energy, h.says ), ivDim, inv.font, IV_SMALL * 0.9f, qfalse );
					if ( !here && INV_Clicked( x, y, rw, 26 ) ) {
						INV_Fit( it->id, "fit", slot, h.id );
						return;
					}
					y += 28;
				}
			}
		}
		if ( !shown )
			INV_Text( x, y, w, "This character carries none (staff grant components)", ivDim, inv.font, IV_SMALL, qfalse );
		return;
	}
	// what it fires, then what it all makes of it: two columns, the unfitted number and the fitted one
	if ( !inv.numGuns ) {
		INV_Text( x, y, w, "Fires nothing: fit a weapon (lasers, ions, torpedoes, missiles)", ivOrange, inv.font, IV_SMALL, qfalse );
	} else {
		std::string fires = "Fires:";

		for ( int i = 0; i < inv.numGuns; i++ ) {
			const auto &g = inv.fitGun[i];

			fires += va( "%s %s %s, %g damage%s", i ? ";" : "", i ? "Mouse2" : "Mouse1", g.kind, g.damage,
				g.ammo ? va( ", %i shots", g.ammo ) : va( " every %g ms", g.refire ) );
		}
		INV_Text( x, y, w, fires.c_str(), ivGreen, inv.font, IV_SMALL, qfalse );
	}
	y += 14;
	INV_Text( x, y, w, "Click a slot to change it. What it flies by, bare -> geared:", ivYellow, inv.font, IV_SMALL, qfalse );
	y += 14;
	for ( int i = 0; i < inv.numStats; i++ ) {
		const auto &st = inv.fitStat[i];
		const float sx = x + ( i & 1 ) * ( colW + 4 ), sy = y + ( i / 2 ) * 12;
		const qboolean better = (qboolean)( !Q_stricmp( st.key, "refire" ) || !Q_stricmp( st.key, "hyperTime" ) ? st.fitted < st.base : st.fitted > st.base );

		if ( sy + 12 > bottom )
			break;
		INV_Text( sx, sy, colW, va( "%s %g -> %g", INV_StatName( st.key ), st.base, st.fitted ),
			st.fitted == st.base ? ivDim : better ? ivGreen : ivOrange, inv.font, IV_SMALL, qfalse );
	}
}

// a row of colours to pick: the first is none
static void INV_Swatches( float x, float y, float w, const char *label, byte *rgba, byte strength ) {
	const float sw = Q_min( 18.0f, ( w - 46 ) / (float)ARRAY_LEN( invSwatches ) );

	INV_Text( x, y + 2, 44, label, ivDim, inv.font, IV_SMALL, qfalse );
	for ( size_t i = 0; i < ARRAY_LEN( invSwatches ); i++ ) {
		const float sx = x + 46 + i * sw;
		const qboolean on = (qboolean)( i ? rgba[3] && !memcmp( rgba, invSwatches[i], 3 ) : !rgba[3] );
		const vec4_t c = { invSwatches[i][0] / 255.0f, invSwatches[i][1] / 255.0f, invSwatches[i][2] / 255.0f, 1.0f };

		INV_Box( sx, y, sw - 2, 14, on ? ivOrange : ivItem );
		if ( i )
			INV_Fill( sx + 2, y + 2, sw - 6, 10, c );
		else
			INV_Text( sx, y + 1, sw - 2, "-", ivDim, inv.font, IV_SMALL, qtrue );
		if ( INV_Clicked( sx, y, sw - 2, 14 ) ) {
			memcpy( rgba, invSwatches[i], 3 );
			rgba[3] = i ? strength : 0;
			inv.lookDirty = qtrue;
		}
	}
}

// a ship's look: skin, paint, trim, parts (the 3D view above shows it); Save sends it to C1B3R
static void INV_DrawLooks( const invItem_t *it, float x, float y, float w, float bottom ) {
	char skins[32][32];
	const int numSkins = CL_Space_ShipSkins( it->shipType, skins, 32 );
	const float bw = ( w - 4 ) / 4.0f;

	if ( inv.lookOf != it->id ) {
		inv.lookKnown = inv.lookDirty = qfalse;
		inv.partSel = -1;
		INV_Look( it->id, qfalse );
	}
	if ( !inv.lookKnown ) {
		INV_Text( x, y + 2, w, invLookHttp.state == HTTP_BUSY ? "Asking C1B3R..." : "No look known", ivDim, inv.font, IV_TEXT, qfalse );
		return;
	}
	// its skin
	if ( numSkins ) {
		int at = 0;

		for ( int i = 0; i < numSkins; i++ )
			if ( !Q_stricmp( skins[i], inv.lookSkin[0] ? inv.lookSkin : "default" ) )
				at = i;
		INV_Text( x, y + 2, 44, "Skin", ivDim, inv.font, IV_SMALL, qfalse );
		if ( INV_Button( x + 46, y, 20, "<", qfalse, qtrue ) || INV_Button( x + w - 20, y, 20, ">", qfalse, qtrue ) ) {
			at = ( at + ( INV_InRect( x + 46, y, 20, IV_CTRL_H ) ? numSkins - 1 : 1 ) ) % numSkins;
			Q_strncpyz( inv.lookSkin, Q_stricmp( skins[at], "default" ) ? skins[at] : "", sizeof( inv.lookSkin ) );
			inv.lookDirty = qtrue;
		}
		INV_Text( x + 70, y + 2, w - 94, inv.lookSkin[0] ? inv.lookSkin : "default", ivWhite, inv.font, IV_SMALL, qtrue );
		y += IV_CTRL_H + 3;
	}
	INV_Swatches( x, y, w, "Paint", inv.lookPaint, 215 );
	y += 17;
	INV_Swatches( x, y, w, "Trim", inv.lookTrim, 235 );
	y += 19;
	// parts: one to add, those on it (click one to pick it)
	INV_Text( x, y + 2, 44, va( "Parts %i", inv.numParts ), ivDim, inv.font, IV_SMALL, qfalse );
	if ( INV_Button( x + 46, y, 20, "<", qfalse, qtrue ) )
		inv.partPick = ( inv.partPick + (int)ARRAY_LEN( invParts ) - 1 ) % (int)ARRAY_LEN( invParts );
	INV_Text( x + 70, y + 2, w - 160, invParts[inv.partPick][0], ivWhite, inv.font, IV_SMALL, qtrue );
	if ( INV_Button( x + w - 86, y, 20, ">", qfalse, qtrue ) )
		inv.partPick = ( inv.partPick + 1 ) % (int)ARRAY_LEN( invParts );
	if ( INV_Button( x + w - 62, y, 62, "Add it", qfalse, (qboolean)( inv.numParts < (int)ARRAY_LEN( inv.lookPart ) ) ) ) {
		auto &p = inv.lookPart[inv.numParts];

		Q_strncpyz( p.model, invParts[inv.partPick][1], sizeof( p.model ) );
		VectorClear( p.org );
		VectorClear( p.ang );
		p.org[2] = 24.0f;
		p.scale = 0.5f;
		p.h = re->RegisterModel( p.model );
		inv.partSel = inv.numParts++;
		inv.lookDirty = qtrue;
	}
	y += IV_CTRL_H + 3;
	// the engine first, then the parts: click one to pick it
	for ( int c = 0; c <= inv.numParts; c++ ) {
		const int i = c ? c - 1 : INV_ENGINE;
		const float cw = ( w - 4 ) / 4.0f, cx = x + ( c % 4 ) * ( cw + 1.33f ), cy = y + ( c / 4 ) * 15;

		INV_Box( cx, cy, cw, 13, i == inv.partSel ? ivOrange : INV_InRect( cx, cy, cw, 13 ) ? ivItemHover : ivItem );
		INV_Text( cx + 2, cy, cw - 4, i == INV_ENGINE ? ( inv.lookEngine ? "Engine" : "Engine (none)" ) : INV_PartName( inv.lookPart[i].model ),
			i == INV_ENGINE ? ivYellow : ivWhite, inv.font, IV_SMALL * 0.9f, qfalse );
		if ( INV_Clicked( cx, cy, cw, 13 ) ) {
			inv.partSel = i == inv.partSel ? -1 : i;
			if ( inv.partSel == INV_ENGINE && !inv.lookEngine ) {
				// one placed from now (none's drawn without): near the stern, pointing straight back
				const float back = Q_max( fabsf( invView.mins[0] ), fabsf( invView.mins[1] ) );

				inv.lookEngine = qtrue;
				VectorSet( inv.engineOrg, -back * 0.8f, 0.0f, 0.0f );
				inv.enginePitch = inv.engineYaw = inv.engineSpread = 0.0f;
				inv.engineSize = 1.0f;
				inv.lookDirty = qtrue;
			}
		}
	}
	y += ( ( inv.numParts + 4 ) / 4 ) * 15 + 2;
	// the engine picked: moved, aimed (yaw, pitch), split in two (roll), sized, removed
	if ( inv.partSel == INV_ENGINE && inv.lookEngine ) {
		static const char *labels[] = { "Back", "Fore", "Left", "Right", "Down", "Up", "Aim L", "Aim R", "Aim up", "Aim dn", "Join", "Split",
			"Smaller", "Bigger", "", "Remove" };
		const float sw = ( w - 7 ) / 8.0f;

		for ( int b = 0; b < 16 && y + 16 * ( b / 8 + 1 ) <= bottom - 20; b++ ) {
			const float bx = x + ( b % 8 ) * ( sw + 1 ), by = y + ( b / 8 ) * 16;

			if ( !labels[b][0] || !INV_Button( bx, by, sw, labels[b], qfalse, qtrue ) )
				continue;
			inv.lookDirty = qtrue;
			if ( b < 6 )
				inv.engineOrg[b / 2] += ( b & 1 ) ? 8.0f : -8.0f;
			else if ( b == 6 || b == 7 )
				inv.engineYaw += b == 6 ? 10.0f : -10.0f;
			else if ( b == 8 || b == 9 )
				inv.enginePitch += b == 8 ? 10.0f : -10.0f;
			else if ( b == 10 || b == 11 )
				inv.engineSpread = Q_max( 0.0f, inv.engineSpread + ( b == 11 ? 16.0f : -16.0f ) );
			else if ( b == 12 || b == 13 )
				inv.engineSize = Com_Clamp( 0.2f, 5.0f, inv.engineSize * ( b == 13 ? 1.15f : 1.0f / 1.15f ) );
			else if ( b == 15 ) {
				inv.lookEngine = qfalse;
				inv.partSel = -1;
			}
		}
	}
	// the part picked: moved, turned, sized, taken off
	else if ( inv.partSel >= 0 && inv.partSel < inv.numParts ) {
		auto &p = inv.lookPart[inv.partSel];
		static const char *labels[] = { "Back", "Fore", "Left", "Right", "Down", "Up", "Yaw-", "Yaw+", "Pitch-", "Pitch+", "Roll-", "Roll+",
			"Smaller", "Bigger", "Copy", "Remove" };
		const float sw = ( w - 7 ) / 8.0f;

		for ( int b = 0; b < 16 && y + 16 * ( b / 8 + 1 ) <= bottom - 20; b++ ) {
			const float bx = x + ( b % 8 ) * ( sw + 1 ), by = y + ( b / 8 ) * 16;

			if ( !INV_Button( bx, by, sw, labels[b], qfalse, qtrue ) )
				continue;
			inv.lookDirty = qtrue;
			if ( b < 6 )
				p.org[b / 2] += ( b & 1 ) ? 8.0f : -8.0f;			// x fore, y left (the model's), z up
			else if ( b < 12 )
				p.ang[b == 6 || b == 7 ? YAW : b < 10 ? PITCH : ROLL] += ( b & 1 ) ? 15.0f : -15.0f;
			else if ( b == 12 || b == 13 )
				p.scale = Com_Clamp( 0.05f, 5.0f, p.scale * ( b == 13 ? 1.15f : 1.0f / 1.15f ) );
			else if ( b == 14 && inv.numParts < (int)ARRAY_LEN( inv.lookPart ) ) {
				// its twin, the other side (mirrored left-right)
				inv.lookPart[inv.numParts] = p;
				inv.lookPart[inv.numParts].org[1] = -p.org[1];
				inv.lookPart[inv.numParts].ang[YAW] = -p.ang[YAW];
				inv.lookPart[inv.numParts].ang[ROLL] = -p.ang[ROLL];
				inv.partSel = inv.numParts++;
				break;
			} else if ( b == 15 ) {
				for ( int k = inv.partSel; k + 1 < inv.numParts; k++ )
					inv.lookPart[k] = inv.lookPart[k + 1];
				inv.numParts--;
				inv.partSel = -1;
				break;
			}
		}
	}
	// save, or back to what C1B3R has
	if ( INV_Button( x, bottom - 18, bw * 2, inv.lookDirty ? "Save the look" : "Saved", qfalse, inv.lookDirty ) )
		INV_Look( it->id, qtrue );
	if ( INV_Button( x + bw * 2 + 4, bottom - 18, bw * 2, "Undo changes", qfalse, inv.lookDirty ) ) {
		inv.lookDirty = qfalse;
		inv.lookOf = 0;
	}
}

// whom to give it to: the players here, then the button
// a ship's map, its inside (RPMod admins, standing on it): launched from that map, everyone on it is aboard
static void INV_DrawShipMap( const invItem_t *it, float x, float y, float w, float bottom ) {
	const char *state = CL_SpaceNet_ShipMapState( it->id );
	const char *here = CL_Space_MapName();
	const float bw = ( w - 4 ) / 2.0f;
	char map[64] = "", helm[64] = "";
	int turrets = 0;

	if ( inv.mapOf != it->id ) {
		inv.mapOf = it->id;
		CL_SpaceNet_ShipMap( it->id, "get", 0.0f );
	}
	INV_Text( x, y, w, "Its map: launched from that map, everyone on it is aboard, with the helm and turrets set here;"
		" from anywhere else it flies alone", ivYellow, inv.font, IV_SMALL, qfalse );
	y += 28;
	if ( !state ) {
		INV_Text( x, y, w, "Asking C1B3R...", ivDim, inv.font, IV_TEXT, qfalse );
	} else {
		// <map|-> | <helm|-> | <turrets>
		sscanf( state, "%63[^|]|%63[^|]|%i", map, helm, &turrets );
		if ( !strcmp( map, "-" ) )
			INV_Text( x, y, w, "No map: it flies alone", ivWhite, inv.font, IV_TEXT, qfalse );
		else
			INV_Text( x, y, w, va( "Its inside: %s   helm %s   %i turret%s", map, strcmp( helm, "-" ) ? "set" : "not set (anywhere)",
				turrets, turrets == 1 ? "" : "s" ), ivWhite, inv.font, IV_TEXT, qfalse );
	}
	y += 18;
	INV_Text( x, y, w, va( "You're on %s", here[0] ? here : "no map" ), ivDim, inv.font, IV_TEXT, qfalse );
	y += 20;
	if ( y + IV_CTRL_H > bottom )
		return;
	if ( INV_Button( x, y, bw, "This map is its inside", qfalse, (qboolean)( here[0] != '\0' ) ) )
		CL_SpaceNet_ShipMap( it->id, "set", 0.0f );
	if ( INV_Button( x + bw + 4, y, bw, "No map", qfalse, (qboolean)( state && strcmp( map, "-" ) ) ) )
		CL_SpaceNet_ShipMap( it->id, "clear", 0.0f );
	y += IV_CTRL_H + 4;
	INV_Text( x, y, w, "Stand on the spot, facing the way the ship's nose points:", ivYellow, inv.font, IV_SMALL, qfalse );
	y += 14;
	if ( y + IV_CTRL_H > bottom )
		return;
	if ( INV_Button( x, y, bw, "Helm here", qfalse, (qboolean)( state && strcmp( map, "-" ) ) ) )
		CL_SpaceNet_ShipMap( it->id, "helm", 0.0f );
	if ( INV_Button( x + bw + 4, y, bw, "Clear turrets", qfalse, (qboolean)( turrets > 0 ) ) )
		CL_SpaceNet_ShipMap( it->id, "clearturrets", 0.0f );
	y += IV_CTRL_H + 4;
	if ( y + IV_CTRL_H > bottom )
		return;
	{
		const float b3 = ( w - 8 ) / 3.0f;
		const float arcs[3] = { 360.0f, 180.0f, 90.0f };
		const char *labels[3] = { "Turret here (all round)", "Turret here (180)", "Turret here (90)" };

		for ( int i = 0; i < 3; i++ )
			if ( INV_Button( x + i * ( b3 + 4 ), y, b3, labels[i], qfalse, (qboolean)( state && strcmp( map, "-" ) ) ) )
				CL_SpaceNet_ShipMap( it->id, "turret", arcs[i] );
	}
}

static void INV_DrawGive( const invItem_t *it, float x, float y, float w, float bottom ) {
	const int aimed = CL_AimedPlayer( INV_GIVE_RANGE );
	int players[MAX_CLIENTS], num, visible;

	INV_Text( x, y, w, "Give it to whom? Their game must be linked too.", ivYellow, inv.font, IV_SMALL, qfalse );
	y += 14;
	num = INV_Players( players, MAX_CLIENTS );
	if ( !num ) {
		INV_Text( x, y + 6, w, "Nobody else is on the server", ivDim, inv.font, IV_TEXT, qfalse );
	} else {
		const float listH = bottom - y - IV_CTRL_H - 8;
		qboolean bar;
		float rw;

		visible = Q_max( 1, (int)( listH / 18 ) );
		bar = WG_Scrollbar( x + w - WG_SCROLL_W, y, visible * 18, num, visible, &inv.giveScroll, inv.cursorX, inv.cursorY, &inv.click, inv.clickX, inv.clickY );
		rw = w - ( bar ? WG_SCROLL_W + 2 : 0 );
		inv.giveScroll = Com_Clampi( 0, Q_max( 0, num - visible ), inv.giveScroll );
		for ( int i = inv.giveScroll; i < num && i < inv.giveScroll + visible; i++ ) {
			const int c = players[i];
			const float ry = y + ( i - inv.giveScroll ) * 18;
			const qboolean on = (qboolean)( c == inv.giveTo ), hover = INV_InRect( x, ry, rw, 16 );

			INV_Box( x, ry, rw, 16, on ? ivItemOn : hover ? ivItemHover : ivItem );
			INV_Text( x + 6, ry + 1, rw - 70, CL_PlayerSlotName( c ), ivWhite, inv.font, IV_TEXT, qfalse );
			if ( c == aimed )
				INV_Text( x + rw - 64, ry + 2, 60, "aimed at", ivDim, inv.font, IV_SMALL, qfalse );
			if ( INV_Clicked( x, ry, rw, 16 ) )
				inv.giveTo = c;
		}
	}
	y = bottom - IV_CTRL_H;
	if ( INV_Button( x, y, 70, "Cancel", qfalse, qtrue ) )
		inv.giving = qfalse;
	{
		const qboolean can = (qboolean)( inv.giveTo >= 0 && CL_PlayerSlotName( inv.giveTo )[0] );

		if ( INV_Button( x + 76, y, w - 76, can ? va( "Give it to %s", CL_PlayerSlotName( inv.giveTo ) ) : "Pick someone", can, can ) )
			INV_Act( "give", "/v2/inv/give", va( ",\"item\":%i,\"client\":%i", it->id, inv.giveTo ) );
	}
}

static void INV_DrawDetail( void ) {
	const float x = IV_DET_X, w = IV_DET_W, bottom = IV_TOP + IV_LIST_H;
	invItem_t *it = INV_Item( inv.sel );
	float y = IV_TOP, ty;

	INV_Box( x - 6, IV_TOP - 4, w + 12, IV_LIST_H + 8, ivItem );
	if ( !it )
		return;
	INV_SetView( INV_ModelOf( it ) );
	INV_DrawView( x, y, IV_VIEW, IV_VIEW );

	// beside the model: what it is, and what's done with it
	{
		const float tx = x + IV_VIEW + 10, tw = w - IV_VIEW - 10;

		ty = y;
		INV_Text( tx, ty, tw, it->name, ivOrange, inv.titleFont, IV_ITEM + 0.1f, qfalse );
		ty += 22;
		INV_Text( tx, ty, tw, va( "Kind: %s", it->kind ), ivDim, inv.font, IV_TEXT, qfalse );
		ty += 14;
		if ( !Q_stricmp( it->kind, "ship" ) ) {
			INV_Text( tx, ty, tw, va( "Ship: %s", it->shipType[0] ? it->shipType : "?" ), ivDim, inv.font, IV_TEXT, qfalse );
			ty += 14;
		}
		if ( !Q_stricmp( it->kind, "hilt" ) ) {
			clSaber_t saber;

			INV_Text( tx, ty, tw, va( "Saber: %s", CL_Saber_Find( INV_SaberOf( it ), &saber ) ? saber.name : INV_SaberOf( it ) ),
				ivDim, inv.font, IV_TEXT, qfalse );
			ty += 14;
		}
		if ( !Q_stricmp( it->kind, "gear" ) && it->gear[0] ) {
			INV_Text( tx, ty, tw, va( "Gear: %s%s%s", it->gear, it->tech[0] ? ", " : "", it->tech ), ivDim, inv.font, IV_TEXT, qfalse );
			ty += 14;
		}
		ty = y + IV_VIEW - ( !Q_stricmp( it->kind, "ship" ) || INV_Placeable( it ) ? 4 : 3 ) * ( IV_CTRL_H + 4 ) + 4;
		if ( INV_Usable( it ) && INV_Button( tx, ty, tw, !Q_stricmp( it->kind, "ship" ) ? ( CL_Space_OnShipMap() ? "Take the helm" : "Launch" )
				: !Q_stricmp( it->kind, "instrument" ) ? "Play"
				: INV_IsVisor( it ) ? ( CL_Vision_GearItem() == it->id ? "Take off" : "Put on" )
				: Q_stricmp( it->kind, "datapad" ) || it->starter ? "Use" : "Open its notes", (qboolean)( INV_IsVisor( it ) && CL_Vision_GearItem() == it->id ), qtrue ) ) {
			INV_Use( it );
			return;
		}
		ty += IV_CTRL_H + 4;
		if ( !Q_stricmp( it->kind, "ship" ) ) {
			// its crew, fitting and look: one row (and its map, for RPMod admins)
			const qboolean admin = CL_WorldItems_Admin();		// offered till the server says no rank
			const float bw3 = admin ? ( tw - 6 ) / 4.0f : ( tw - 4 ) / 3.0f;

			if ( INV_Button( tx, ty, bw3, "Crew", inv.crewing, qtrue ) ) {
				inv.crewing = (qboolean)!inv.crewing;
				inv.giving = inv.fitting = inv.looking = qfalse;
				inv.mapping = qfalse;
				inv.crewOf = 0;
				inv.crewScroll = 0;
			}
			if ( INV_Button( tx + bw3 + 2, ty, bw3, "Gear", inv.fitting, qtrue ) ) {
				inv.fitting = (qboolean)!inv.fitting;
				inv.giving = inv.crewing = inv.looking = qfalse;
				inv.mapping = qfalse;
				inv.fitOf = 0;
			}
			if ( INV_Button( tx + 2 * ( bw3 + 2 ), ty, bw3, "Looks", inv.looking, qtrue ) ) {
				inv.looking = (qboolean)!inv.looking;
				inv.giving = inv.crewing = inv.fitting = qfalse;
				inv.mapping = qfalse;
				inv.lookOf = 0;
			}
			if ( admin && INV_Button( tx + 3 * ( bw3 + 2 ), ty, bw3, "Map", inv.mapping, qtrue ) ) {
				const qboolean on = (qboolean)!inv.mapping;

				inv.giving = inv.crewing = inv.fitting = inv.looking = qfalse;
				inv.mapping = on;
				inv.mapOf = 0;
			}
			ty += IV_CTRL_H + 4;
		} else if ( INV_Placeable( it ) ) {
			if ( INV_Button( tx, ty, tw, "Drop", qfalse, qtrue ) ) {
				const int id = it->id;
				char name[64];

				Q_strncpyz( name, it->name, sizeof( name ) );
				INV_Close();
				CL_WorldItems_Drop( id, name );
				return;
			}
			ty += IV_CTRL_H + 4;
		}
		if ( INV_Button( tx, ty, tw, it->shown ? "Shown on Inspect" : "Hidden from Inspect", it->shown, qtrue ) )
			INV_Act( "show", "/v2/inv/show", va( ",\"item\":%i,\"shown\":%i", it->id, it->shown ? 0 : 1 ) );
		ty += IV_CTRL_H + 4;
		if ( INV_Discardable( it ) && inv.discardAsk == it->id ) {
			// sure? this one, every spare one like it (a component), or keep it
			const int alike = INV_Alike( it );
			const int n = alike ? 3 : 2;
			const float bw = ( tw - 2.0f * ( n - 1 ) ) / n;

			if ( INV_Button( tx, ty, bw, alike ? "This one" : "Sure: throw it away", qtrue, qtrue ) ) {
				inv.discardAsk = 0;
				INV_Discard( it->id, qfalse );
				return;
			}
			if ( alike && INV_Button( tx + bw + 2, ty, bw, "Every spare one", qtrue, qtrue ) ) {
				inv.discardAsk = 0;
				INV_Discard( it->id, qtrue );		// C1B3R keeps the ones fitted into a ship
				return;
			}
			if ( INV_Button( tx + ( n - 1 ) * ( bw + 2 ), ty, bw, "Keep it", qfalse, qtrue ) )
				inv.discardAsk = 0;
		} else {
			const float gw = INV_Discardable( it ) ? ( tw - 2.0f ) * 0.5f : tw;

			if ( INV_Button( tx, ty, gw, "Give...", inv.giving, qtrue ) ) {
				inv.giving = (qboolean)!inv.giving;
				inv.crewing = inv.fitting = inv.looking = qfalse;
				inv.mapping = qfalse;
				inv.giveTo = CL_AimedPlayer( INV_GIVE_RANGE );
				inv.giveScroll = 0;
			}
			if ( INV_Discardable( it ) && INV_Button( tx + gw + 2, ty, gw, "Throw away", qfalse, qtrue ) )
				inv.discardAsk = it->id;
		}
	}

	// under it: its description, or whom to give it to
	y += IV_VIEW + 10;
	if ( inv.giving )
		INV_DrawGive( it, x, y, w, bottom );
	else if ( inv.crewing && !Q_stricmp( it->kind, "ship" ) )
		INV_DrawCrew( it, x, y, w, bottom );
	else if ( inv.fitting && !Q_stricmp( it->kind, "ship" ) )
		INV_DrawFit( it, x, y, w, bottom );
	else if ( inv.looking && !Q_stricmp( it->kind, "ship" ) )
		INV_DrawLooks( it, x, y, w, bottom );
	else if ( inv.mapping && !Q_stricmp( it->kind, "ship" ) )
		INV_DrawShipMap( it, x, y, w, bottom );
	else if ( it->desc[0] )
		INV_Para( x, y, w, bottom - y, it->desc, ivWhite );
	else
		INV_Text( x, y, w, "No description", ivDim, inv.font, IV_TEXT, qfalse );
}

static void INV_DrawMine( void ) {
	if ( !CL_Presence_Session() ) {
		INV_Text( IV_X, IV_TOP + 120, IV_W, "Not connected to C1B3R", ivOrange, inv.titleFont, IV_ITEM + 0.1f, qtrue );
		INV_Text( IV_X, IV_TOP + 146, IV_W, "Your inventory is kept there: /c1b3r says why it isn't connected", ivDim, inv.font, IV_TEXT, qtrue );
		return;
	}
	if ( inv.refused ) {
		INV_Text( IV_X, IV_TOP + 110, IV_W, "Your inventory needs your game linked", ivOrange, inv.titleFont, IV_ITEM + 0.1f, qtrue );
		INV_Para( IV_X + 100, IV_TOP + 136, IV_W - 200, 80, inv.refusal, ivDim );
		return;
	}
	if ( !inv.num ) {
		INV_Text( IV_X, IV_TOP + 120, IV_W, invListHttp.state == HTTP_BUSY || !inv.known ? "Asking C1B3R..." : "You carry nothing",
			ivDim, inv.font, IV_TEXT, qtrue );
		return;
	}
	{
		static invViewRow_t rows[INV_MAX + INV_NUM_CATEGORIES];
		const float top = INV_DrawTabs( IV_LIST_X, IV_TOP, IV_LIST_W );
		const int num = INV_BuildView( inv.tab, rows, (int)ARRAY_LEN( rows ) );
		const invItem_t *picked = INV_Item( inv.sel );
		int first = -1, clicked;

		for ( int r = 0; r < num && first < 0; r++ )
			if ( rows[r].item >= 0 )
				first = rows[r].item;
		// the one picked is in the tab shown, else its first
		if ( !picked || INV_TabOf( picked ) != inv.tab ) {
			inv.sel = first >= 0 ? inv.items[first].id : 0;
			inv.giving = inv.crewing = inv.fitting = inv.looking = qfalse;
			inv.mapping = qfalse;
		}
		if ( first < 0 ) {
			INV_Text( IV_LIST_X, top + 40, IV_LIST_W, inv.tab == INV_TAB_SHIPS ? "No ships yet (staff grant them)"
				: inv.tab == INV_TAB_COMPONENTS ? "No components yet (staff grant them)" : "Nothing else", ivDim, inv.font, IV_TEXT, qtrue );
			return;
		}
		clicked = INV_ViewList( IV_LIST_X, top, IV_LIST_W, IV_TOP + IV_LIST_H - top, rows, num, &inv.scroll, inv.sel );
		if ( clicked >= 0 && inv.items[clicked].id != inv.sel ) {
			inv.sel = inv.items[clicked].id;
			inv.giving = qfalse;
			inv.crewing = inv.fitting = inv.looking = qfalse;
			inv.mapping = qfalse;
		}
	}
	INV_DrawDetail();
}

/*
===============================================================================

The staff page

===============================================================================
*/

// the staff page's players to pick from, as this frame has them
static int invPickPlayers[MAX_CLIENTS], invPickNum;

static const char *INV_PlayerAt( int i, void *ctx ) {
	static char name[MAX_NAME_LENGTH * 2];

	if ( i < 0 || i >= invPickNum )
		return "";
	Q_strncpyz( name, CL_PlayerSlotName( invPickPlayers[i] ), sizeof( name ) );
	Q_StripColor( name );
	return name;
}

static void INV_DrawStaff( void ) {
	const float x = IV_LIST_X, w = 250, label = 76, fx = x + label, fw = w - label;
	const float rx = x + w + 14, rw = IV_X + IV_W - 12 - rx;
	const qboolean mine = INV_OnlyMine();
	float y = IV_TOP;

	// whom it's for: a player here (aimed at first), or an account by its name; a Tester's, only theirs
	INV_Text( x, y + 2, label, mine ? "For" : "Player", ivOrange, inv.font, IV_TEXT, qfalse );
	if ( mine ) {
		INV_Text( fx, y + 2, fw, CL_Characters_ActiveName(), ivWhite, inv.font, IV_TEXT, qfalse );
	} else {
		// the players here (aimed at first), picked from a list; kept by client number
		static int pick;
		wgStyle_t style;
		wgMouse_t m;

		invPickNum = INV_Players( invPickPlayers, MAX_CLIENTS );
		for ( pick = 0; pick < invPickNum && invPickPlayers[pick] != inv.target; pick++ )
			;
		if ( pick == invPickNum )
			pick = -1;
		INV_PopStyle( &style );
		INV_PopMouse( &m );
		if ( !invPickNum ) {
			INV_Button( fx, y, fw, "Nobody else here", qfalse, qfalse );
		} else if ( WG_Choice( &style, &m, fx, y, fw, IV_CTRL_H, &pick, invPickNum, INV_PlayerAt, NULL, qtrue ) && pick >= 0 ) {
			inv.target = invPickPlayers[pick];
			inv.account[0] = '\0';
			inv.focus = 0;
		}
		if ( invPickNum && pick < 0 )
			INV_Text( fx + IV_CTRL_H, y + 2, fw - IV_CTRL_H * 2, "Pick one", ivDim, inv.font, IV_TEXT, qtrue );
	}
	y += IV_CTRL_H + 4;
	if ( !mine ) {
		INV_Text( x, y + 2, label, "or account", ivOrange, inv.font, IV_TEXT, qfalse );
		INV_Field( fx, y, fw, IV_CTRL_H, inv.account, 1, "an RPMod account", qfalse );
		y += IV_CTRL_H + 4;
	}
	y += 10;

	INV_Text( x, y + 2, label, "Kind", ivOrange, inv.font, IV_TEXT, qfalse );
	{
		wgStyle_t style;
		wgMouse_t m;

		INV_PopStyle( &style );
		INV_PopMouse( &m );
		WG_ChoiceBox( &style, &m, fx, y, fw, IV_CTRL_H, &inv.kind, invKindLabels, INV_NUM_KINDS );
	}
	y += IV_CTRL_H + 4;
	// an instrument: which it plays
	if ( inv.kind == INV_KIND_INSTRUMENT ) {
		wgStyle_t style;
		wgMouse_t m;

		INV_Text( x, y + 2, label, "Instrument", ivOrange, inv.font, IV_TEXT, qfalse );
		INV_PopStyle( &style );
		INV_PopMouse( &m );
		WG_ChoiceBox( &style, &m, fx, y, fw, IV_CTRL_H, &inv.instrument, invInstruments, INV_NUM_INSTRUMENTS );
		y += IV_CTRL_H + 4;
	}
	// gear: what it is, and its technical setting
	if ( inv.kind == INV_KIND_GEAR ) {
		wgStyle_t style;
		wgMouse_t m;

		INV_Text( x, y + 2, label, "Gear", ivOrange, inv.font, IV_TEXT, qfalse );
		INV_PopStyle( &style );
		INV_PopMouse( &m );
		WG_ChoiceBox( &style, &m, fx, y, fw, IV_CTRL_H, &inv.gear, invGears, INV_NUM_GEARS );
		y += IV_CTRL_H + 4;
		INV_Text( x, y + 2, label, "Technical", ivOrange, inv.font, IV_TEXT, qfalse );
		INV_PopMouse( &m );
		WG_ChoiceBox( &style, &m, fx, y, fw, IV_CTRL_H, &inv.tech, invTechs, INV_NUM_TECHS );
		y += IV_CTRL_H + 4;
	}
	INV_Text( x, y + 2, label, "Name", ivOrange, inv.font, IV_TEXT, qfalse );
	INV_Field( fx, y, fw, IV_CTRL_H, inv.name, 2, "what it's called", qfalse );
	y += IV_CTRL_H + 4;
	INV_Text( x, y + 2, label, "Description", ivOrange, inv.font, IV_TEXT, qfalse );
	INV_Field( fx, y, fw, 70, inv.desc, 3, "what it is (optional)", qtrue );
	y += 74;
	{
		const qboolean ship = (qboolean)!Q_stricmp( invKinds[inv.kind], "ship" ), comp = (qboolean)!Q_stricmp( invKinds[inv.kind], "component" );

		INV_Text( x, y + 2, label, ship ? "Ship type" : comp ? "Ship component" : "Model", ivOrange, inv.font, IV_TEXT, qfalse );
		INV_Field( fx, y, fw, IV_CTRL_H, inv.model, 4, ship ? "xwing, z95, tiefighter, jedi_shuttle..."
			: comp ? "shield_mk1, armor_mk2, weapon_mk1, droid_mk1..." : "models/... (optional)", qfalse );
	}
	y += IV_CTRL_H + 14;

	if ( INV_Button( fx, y, fw, "Grant", qfalse, qtrue ) ) {
		inv.focus = 0;
		if ( !mine && !inv.account[0] && inv.target < 0 )
			INV_Message( "Pick a player, or type an account", qtrue );
		else if ( !inv.name[0] && Q_stricmp( invKinds[inv.kind], "component" ) )
			INV_Message( "Give it a name", qtrue );
		else if ( !Q_stricmp( invKinds[inv.kind], "component" ) && !inv.model[0] )
			INV_Message( "Which component? Its type: shield_mk1, armor_mk2, weapon_mk1...", qtrue );
		else if ( !Q_stricmp( invKinds[inv.kind], "ship" ) && !inv.model[0] )
			INV_Message( "Which ship? Its type: xwing, z95, tiefighter, jedi_shuttle...", qtrue );
		else
			INV_Act( "grant", "/v2/inv/staff", ",\"action\":\"grant\"" + INV_Whom() + INV_Str( "kind", invKinds[inv.kind] )
				+ INV_Str( "name", inv.name ) + INV_Str( "desc", inv.desc ) + INV_Str( "model", inv.model )
				+ ( inv.kind == INV_KIND_INSTRUMENT && inv.instrument > 0 ? INV_Str( "instrument", Q_strlwr( va( "%s", invInstruments[inv.instrument] ) ) )
					: std::string() )
				+ ( inv.kind == INV_KIND_GEAR ? INV_GearFields() : std::string() ) );
	}
	y += IV_CTRL_H + 14;
	INV_Para( x, y, w, 60, mine ? "For your tester character only: whatever you want to try. Its items stay with it: "
		"they can't be given, dropped or put in the world." : "Whom it's for: a player on this server, or any account by its name. "
		"Grants and takes are logged. Staff can also use /item in Discord.", ivDim );

	// on the right: what they carry, to take back
	INV_Box( rx - 6, IV_TOP - 4, rw + 12, IV_LIST_H + 8, ivItem );
	if ( INV_Button( rx, IV_TOP, rw, inv.theirsOf[0] ? va( "%s's items (%i): ask again", inv.theirsOf, inv.numTheirs ) : mine ? "Its items" : "Their items", qfalse, qtrue ) ) {
		inv.focus = 0;
		INV_AskTheirs();
	}
	if ( inv.theirsOf[0] && !inv.numTheirs ) {
		INV_Text( rx, IV_TOP + 30, rw, mine ? "It carries nothing" : "They carry nothing", ivDim, inv.font, IV_TEXT, qtrue );
	} else if ( inv.numTheirs ) {
		const float ly = IV_TOP + IV_CTRL_H + 8, lh = IV_LIST_H - IV_CTRL_H - 8;
		const int visible = (int)( lh / IV_ROW_H );

		inv.theirsScroll = Com_Clampi( 0, Q_max( 0, inv.numTheirs - visible ), inv.theirsScroll );
		for ( int i = inv.theirsScroll; i < inv.numTheirs && i < inv.theirsScroll + visible; i++ ) {
			const float ry = ly + ( i - inv.theirsScroll ) * IV_ROW_H;

			INV_Row( rx, ry, rw - 58, &inv.theirs[i], qfalse );
			if ( INV_Button( rx + rw - 54, ry + 5, 54, "Take", qfalse, qtrue ) )
				INV_Act( "take", "/v2/inv/staff", va( ",\"action\":\"take\",\"item\":%i", inv.theirs[i].id ) );
		}
	}
}

/*
===============================================================================

The window

===============================================================================
*/

static void INV_Close( void ) {
	if ( !inv.open )
		return;
	WG_PopupClose();
	inv.open = qfalse;
	inv.focus = 0;
	inv.giving = qfalse;
	inv.crewing = inv.fitting = inv.looking = qfalse;
	inv.mapping = qfalse;
	INV_FreeView();
	Key_SetCatcher( Key_GetCatcher() & ~KEYCATCH_INVENTORY );
}

void CL_Inventory_Close( void ) {
	INV_Close();
}

static void INV_Open( void ) {
	if ( cls.state != CA_ACTIVE || !cls.cgameStarted ) {
		Com_Printf( "Inventory: join a server first\n" );
		return;
	}
	if ( inv.open || CL_Characters_NeedSetup( "Inventory" ) )
		return;
	CL_ModelManager_Close();
	CL_NpcManager_Close();
	CL_ShaderManager_Close();
	CL_EffectManager_Close();
	CL_Storyteller_Close();
	CL_RpCinematic_EditorClose();
	CL_MapEditor_Close();
	CL_SoundManager_Close();
	CL_AnimManager_Close();
	CL_Presets_Close();
	CL_AssetManager_Close();
	CL_RadialMenu_CloseSettings();
	CL_Languages_Close();
	CL_SpecialMoves_Close();
	CL_ChatLog_Close();
	CL_Inspect_Close();
	CL_Holster_Close();
	CL_Characters_Close();
	CL_Datapad_Close();

	inv.font = re->RegisterFont( "arialnb" );
	if ( !inv.font )
		inv.font = cls.menuFont;
	inv.titleFont = re->RegisterFont( "ergoec" );
	if ( !inv.titleFont )
		inv.titleFont = inv.font;
	inv.clickSound = S_RegisterSound( "sound/interface/button1.wav" );
	inv.cursorX = SCREEN_WIDTH * 0.5f;
	inv.cursorY = SCREEN_HEIGHT * 0.5f;
	inv.click = qfalse;
	inv.known = qfalse;
	inv.giving = qfalse;
	inv.open = qtrue;
	Key_SetCatcher( Key_GetCatcher() | KEYCATCH_INVENTORY );
}

void CL_Inventory_Draw( void ) {
	const char *rank = CL_RpAdmin_Rank();
	const qboolean admin = (qboolean)( rank && rank[0] ), staff = (qboolean)( admin || CL_Characters_PlaysTester() );

	if ( !inv.open )
		return;
	{
		wgMouse_t m;

		INV_PopMouse( &m );
		WG_PopupBegin( &m );
		if ( WG_PopupTyping() )
			inv.focus = 0;
	}
	if ( inv.page == INV_STAFF && !staff )
		inv.page = INV_MINE;
	INV_Box( IV_X, IV_Y, IV_W, IV_H, ivPanel );
	INV_Text( IV_LIST_X, IV_Y + 8, 300, inv.page != INV_STAFF ? "INVENTORY" : admin ? "INVENTORY: STAFF" : "INVENTORY: TESTER", ivOrange, inv.titleFont, IV_ITEM + 0.2f, qfalse );
	if ( inv.page == INV_MINE && inv.num )
		INV_Text( IV_LIST_X + 200, IV_Y + 13, 120, va( "%i item%s", inv.num, inv.num == 1 ? "" : "s" ), ivDim, inv.font, IV_TEXT, qfalse );
	if ( INV_Button( IV_X + IV_W - 12 - 56, IV_Y + 10, 56, "Close", qfalse, qtrue ) ) {
		INV_Close();
		return;
	}
	if ( staff && INV_Button( IV_X + IV_W - 12 - 56 - 6 - 90, IV_Y + 10, 90, inv.page == INV_STAFF ? "Your items" : admin ? "Staff" : "Get items", (qboolean)( inv.page == INV_STAFF ), qtrue ) ) {
		inv.page = inv.page == INV_STAFF ? INV_MINE : INV_STAFF;
		inv.focus = 0;
	}

	if ( inv.page == INV_STAFF )
		INV_DrawStaff();
	else
		INV_DrawMine();

	if ( inv.message[0] && cls.realtime - inv.messageTime < INV_MESSAGE_MS )
		INV_Text( IV_LIST_X, IV_Y + IV_H - 20, IV_W - 24, inv.message, inv.messageBad ? ivYellow : ivGreen, inv.font, IV_TEXT, qfalse );
	else if ( inv.page == INV_MINE )
		INV_Text( IV_LIST_X, IV_Y + IV_H - 20, IV_W - 24, "Kept by C1B3R for your RPMod account. Items shown on Inspect are what others see you carry.",
			ivDim, inv.font, IV_TEXT, qfalse );
	inv.click = qfalse;
	inv.wheel = 0;
	WG_DrawOverlay();
	re->SetColor( NULL );
	re->DrawStretchPic( inv.cursorX, inv.cursorY, 32, 32, 0, 0, 1, 1, cls.cursorShader );
}

/*
===============================================================================

Keys, the mouse, and the command

===============================================================================
*/

static char *INV_FocusedBuf( int *size ) {
	switch ( inv.focus ) {
	case 1: *size = sizeof( inv.account );	return inv.account;
	case 2: *size = sizeof( inv.name );		return inv.name;
	case 3: *size = sizeof( inv.desc );		return inv.desc;
	case 4: *size = sizeof( inv.model );	return inv.model;
	default: return NULL;
	}
}

static qboolean INV_IsToggleKey( int key ) {
	const char *binding = Key_GetBinding( key );

	return (qboolean)( VALIDSTRING( binding ) && !Q_stricmp( binding, INV_CMD ) );
}

void CL_Inventory_KeyEvent( int key, qboolean down ) {
	int size;
	char *buf;

	if ( !inv.open || !down )
		return;
	if ( key == A_MOUSE1 ) {
		inv.click = qtrue;
		inv.clickX = inv.cursorX;
		inv.clickY = inv.cursorY;
		return;
	}
	// an open list first: the wheel scrolls it
	if ( WG_PopupOpen() && ( key == A_MWHEELUP || key == A_MWHEELDOWN ) ) {
		inv.wheel += key == A_MWHEELUP ? -1 : 1;
		return;
	}
	if ( WG_PopupKey( key ) )
		return;
	buf = INV_FocusedBuf( &size );
	if ( buf ) {
		if ( ( key == A_ENTER || key == A_KP_ENTER ) && inv.focus == 3 ) {
			WG_EditChar( buf, size, '\n', NULL );
		} else if ( key == A_ENTER || key == A_KP_ENTER || key == A_TAB ) {
			inv.focus = key == A_TAB ? inv.focus % 4 + 1 : 0;
			WG_EditReset();
		} else {
			if ( inv.focus == 1 && WG_EditKey( buf, size, key, NULL ) == WG_EDIT_CHANGED )
				inv.target = -1;		// an account typed: it's for them
			else if ( inv.focus != 1 )
				WG_EditKey( buf, size, key, NULL );
		}
		return;
	}
	if ( INV_IsToggleKey( key ) ) {
		INV_Close();
		return;
	}
	switch ( key ) {
	case A_MWHEELUP:
	case A_CURSOR_UP:
		if ( inv.page == INV_STAFF )
			inv.theirsScroll = Q_max( 0, inv.theirsScroll - 1 );
		else if ( inv.giving )
			inv.giveScroll = Q_max( 0, inv.giveScroll - 1 );
		else
			inv.scroll = Q_max( 0, inv.scroll - 1 );
		break;
	case A_MWHEELDOWN:
	case A_CURSOR_DOWN:
		// held in range as they're drawn
		if ( inv.page == INV_STAFF )
			inv.theirsScroll++;
		else if ( inv.giving )
			inv.giveScroll++;
		else
			inv.scroll++;
		break;
	default:
		break;
	}
}

void CL_Inventory_CharEvent( int ch ) {
	int size;
	char *buf = INV_FocusedBuf( &size );

	if ( inv.open && WG_PopupChar( ch ) )
		return;
	if ( !buf )
		return;
	if ( inv.focus == 1 )
		inv.target = -1;
	WG_EditChar( buf, size, ch, NULL );
}

void CL_Inventory_MouseEvent( int dx, int dy ) {
	inv.cursorX = Com_Clamp( 0, SCREEN_WIDTH, inv.cursorX + dx );
	inv.cursorY = Com_Clamp( 0, SCREEN_HEIGHT, inv.cursorY + dy );
}

// a field typed in first, then whom to give to, then closed
void CL_Inventory_Escape( void ) {
	if ( WG_PopupOpen() ) {
		WG_PopupClose();
		return;
	}
	if ( inv.focus ) {
		inv.focus = 0;
		WG_EditReset();
		return;
	}
	if ( inv.giving ) {
		inv.giving = qfalse;
		return;
	}
	INV_Close();
}

// the item picked in the window (not one every character has): its id, and its name in name; 0 none
int CL_Inventory_Picked( char *name, int size ) {
	const invItem_t *it = INV_Item( inv.sel );

	if ( !it || it->starter || inv.page != INV_MINE )
		return 0;
	Q_strncpyz( name, it->name, size );
	return it->id;
}

void CL_Inventory_Disconnect( void ) {
	INV_Close();
	inv.giveTo = inv.target = -1;
	inv.numTheirs = 0;
	inv.theirsOf[0] = '\0';
	inv.page = INV_MINE;
}

// the renderer's models are gone with it: the view's dropped, not freed
void CL_Inventory_RendererRestarted( void ) {
	memset( &invView, 0, sizeof( invView ) );
}

static void INV_Inventory_f( void ) {
	const char *arg = Cmd_Argv( 1 );

	if ( !arg[0] ) {
		if ( inv.open )
			INV_Close();
		else
			INV_Open();
	} else if ( !Q_stricmp( arg, "items" ) || !Q_stricmp( arg, "ships" ) || !Q_stricmp( arg, "components" ) ) {
		// opened on that tab (the Space entry and /space launch open it on Ships)
		if ( !inv.open )
			INV_Open();
		inv.page = INV_MINE;
		inv.tab = !Q_stricmp( arg, "ships" ) ? INV_TAB_SHIPS : !Q_stricmp( arg, "components" ) ? INV_TAB_COMPONENTS : INV_TAB_ITEMS;
		inv.scroll = 0;
	} else if ( !Q_stricmp( arg, "staff" ) ) {
		INV_Open();
		inv.page = INV_STAFF;
	} else if ( !Q_stricmp( arg, "list" ) ) {
		for ( int i = 0; i < inv.num; i++ )
			Com_Printf( "#%i  %-9s %s%s\n", inv.items[i].id, inv.items[i].kind, inv.items[i].name, inv.items[i].shown ? "  (shown)" : "" );
		if ( !inv.num )
			Com_Printf( "Nothing known yet: open it once (/" INV_CMD ")\n" );
	} else if ( !Q_stricmp( arg, "give" ) && Cmd_Argc() >= 3 ) {
		const int client = Cmd_Argc() >= 4 ? atoi( Cmd_Argv( 3 ) ) : CL_AimedPlayer( INV_GIVE_RANGE );

		if ( client < 0 ) {
			Com_Printf( "Aim at someone, or name their client number: " INV_CMD " give <item> <client>\n" );
			return;
		}
		inv.giveTo = client;
		INV_Act( "give", "/v2/inv/give", va( ",\"item\":%i,\"client\":%i", atoi( Cmd_Argv( 2 ) ), client ) );
	} else if ( ( !Q_stricmp( arg, "gear" ) || !Q_stricmp( arg, "fit" ) ) && Cmd_Argc() >= 3 ) {
		// a ship's gear shown; with a slot, a component put in it (none: taken out). fit: its old name
		const int ship = atoi( Cmd_Argv( 2 ) );

		if ( !inv.open )
			INV_Open();
		inv.page = INV_MINE;
		inv.tab = INV_TAB_SHIPS;
		inv.sel = ship;
		inv.fitting = qtrue;
		inv.crewing = inv.giving = inv.looking = qfalse;
		inv.mapping = qfalse;
		inv.fitSlot = -1;
		if ( Cmd_Argc() >= 5 )
			INV_Fit( ship, Q_stricmp( Cmd_Argv( 4 ), "none" ) ? "fit" : "unfit", Cmd_Argv( 3 ), atoi( Cmd_Argv( 4 ) ) );
		else
			inv.fitOf = 0;
	} else if ( !Q_stricmp( arg, "looks" ) && Cmd_Argc() >= 3 ) {
		// a ship's look shown (for a bind, and to see it)
		if ( !inv.open )
			INV_Open();
		inv.page = INV_MINE;
		inv.tab = INV_TAB_SHIPS;
		inv.sel = atoi( Cmd_Argv( 2 ) );
		inv.looking = qtrue;
		inv.crewing = inv.giving = inv.fitting = qfalse;
		inv.mapping = qfalse;
		inv.lookOf = 0;
	} else if ( !Q_stricmp( arg, "discard" ) && Cmd_Argc() >= 3 ) {
		// a ship or component thrown away; all: every spare component of its type too
		INV_Discard( atoi( Cmd_Argv( 2 ) ), (qboolean)!Q_stricmp( Cmd_Argv( 3 ), "all" ) );
	} else if ( !Q_stricmp( arg, "show" ) || !Q_stricmp( arg, "hide" ) ) {
		INV_Act( "show", "/v2/inv/show", va( ",\"item\":%i,\"shown\":%i", atoi( Cmd_Argv( 2 ) ), !Q_stricmp( arg, "show" ) ) );
	} else {
		Com_Printf( "usage: " INV_CMD "                       opens your inventory, or closes it\n" );
		Com_Printf( "       " INV_CMD " items|ships|components  opens it on that tab\n" );
		Com_Printf( "       " INV_CMD " staff                 opens it on the staff page (RPMod admins)\n" );
		Com_Printf( "       " INV_CMD " list                  your items, as last asked\n" );
		Com_Printf( "       " INV_CMD " gear <ship> [<slot> <component|none>]  a ship's gear; a component put in a slot\n" );
		Com_Printf( "       " INV_CMD " give <item> [client]  to the player you aim at, or that client\n" );
		Com_Printf( "       " INV_CMD " show|hide <item>      on Inspect, or not\n" );
		Com_Printf( "       " INV_CMD " discard <item> [all]  throws a ship or component away; all: every spare one of its type too\n" );
	}
}

void CL_Inventory_Init( void ) {
	memset( &inv, 0, sizeof( inv ) );
	inv.giveTo = inv.target = -1;
	Cmd_AddCommand( INV_CMD, INV_Inventory_f, "Your inventory, kept by C1B3R: what you carry, shown on Inspect and given to others" );
}

void CL_Inventory_Shutdown( void ) {
	INV_Close();
}
