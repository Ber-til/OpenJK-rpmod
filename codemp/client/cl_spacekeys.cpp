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

// cl_spacekeys.cpp -- the keys flown with: each action's own setting (cl_spaceKey<Action>, up to two
// keys, saved), apart from the binds walked with, so W can throttle in space and walk on the ground.
// The Esc menu's Controls has them on its Space tab. A key none of them uses runs its bind if that's
// a space command (bind q "space move roll left").

#include "cl_space.h"

typedef struct {
	const char	*cvar;
	const char	*label;
	const char	*def;		// the key names, a space between two
	const char	*desc;
	const char	*command;	// run on the key going down (a maneuver), NULL the flight's own
} spkDef_t;

static const spkDef_t spkDefs[SPK_NUM] = {
	{ "cl_spaceKeyThrottleUp",		"Throttle up",				"w",			"Held: more throttle", NULL },
	{ "cl_spaceKeyThrottleDown",	"Throttle down",			"s",			"Held: less throttle", NULL },
	{ "cl_spaceKeyStop",			"Stop",						"x",			"Throttle to nothing", NULL },
	{ "cl_spaceKeyRollLeft",		"Roll left",				"a",			NULL, NULL },
	{ "cl_spaceKeyRollRight",		"Roll right",				"d",			NULL, NULL },
	{ "cl_spaceKeyBoost",			"Boost",					"shift",		"Held, while the Boost bar lasts", NULL },
	{ "cl_spaceKeyFire",			"Fire weapon 1",			"mouse1",		NULL, NULL },
	{ "cl_spaceKeyFire2",			"Fire weapon 2",			"mouse2",		"Ships with two weapon slots", NULL },
	{ "cl_spaceKeyTarget",			"Target the nearest",		"t",			"Again: the next. With Shift: the nearest NPC attacking", NULL },
	{ "cl_spaceKeyTargetAttacker",	"Target an attacker",		"",				"The nearest NPC attacking", NULL },
	{ "cl_spaceKeyTargetAim",		"Target under the crosshair", "mouse3",		NULL, NULL },
	{ "cl_spaceKeyTargetNone",		"Target none",				"backspace",	"Also puts a scan's card away", NULL },
	{ "cl_spaceKeyLookBack",		"Look back",				"b",			"Held: the ship from behind", NULL },
	{ "cl_spaceKeyView",			"Change the view",			"v",			"Cockpit or outside", NULL },
	{ "cl_spaceKeyDock",			"Dock or land",				"f",			"At a station, or on a planet", NULL },
	{ "cl_spaceKeyHyper",			"Galaxy map, hyperspace",	"h",			NULL, NULL },
	{ "cl_spaceKeyMap",				"Sector map",				"m",			NULL, NULL },
	{ "cl_spaceKeyTalk",			"Talk",						"y",			"To the sector, a linked ship or your wing (Tab)", NULL },
	{ "cl_spaceKeyScan",			"Scan",						"g",			"Held 3 seconds on the target", NULL },
	{ "cl_spaceKeyFollow",			"Follow the wing's leader",	"j",			NULL, NULL },
	{ "cl_spaceKeyBuild",			"Build mode (admins)",		"n",			NULL, NULL },
	{ "cl_spaceKeyJukeLeft",		"Juke left",				"",				"Maneuvers: the ship flies it by itself, each with its own wait", "space move juke left" },
	{ "cl_spaceKeyJukeRight",		"Juke right",				"",				NULL, "space move juke right" },
	{ "cl_spaceKeyRollManLeft",		"Barrel roll left",			"",				NULL, "space move roll left" },
	{ "cl_spaceKeyRollManRight",	"Barrel roll right",		"",				NULL, "space move roll right" },
	{ "cl_spaceKeyBreakLeft",		"Break turn left",			"",				NULL, "space move break left" },
	{ "cl_spaceKeyBreakRight",		"Break turn right",			"",				NULL, "space move break right" },
	{ "cl_spaceKeyCartwheelLeft",	"Evasive cartwheel left",	"",				NULL, "space move cartwheel left" },
	{ "cl_spaceKeyCartwheelRight",	"Evasive cartwheel right",	"",				NULL, "space move cartwheel right" },
	{ "cl_spaceKeyKoiogran",		"Koiogran turn",			"",				NULL, "space move koiogran" },
	{ "cl_spaceKeyDiveLeft",		"Afterburner dive left",	"",				NULL, "space move dive left" },
	{ "cl_spaceKeyDiveRight",		"Afterburner dive right",	"",				NULL, "space move dive right" },
};

static struct {
	cvar_t	*cv[SPK_NUM];
	int		mod[SPK_NUM];		// the cvar's modificationCount its keys were read at
	int		keys[SPK_NUM][2];	// one key each way of writing it (SPK_Norm), -1 none
} spk;

// one key however it comes: a letter as its capital, the right Shift, Ctrl and Alt as the left
int SPK_Norm( int key ) {
	if ( key >= A_LOW_A && key <= A_LOW_Z )
		return key - A_LOW_A + A_CAP_A;
	if ( key == A_SHIFT2 )	return A_SHIFT;
	if ( key == A_CTRL2 )	return A_CTRL;
	if ( key == A_ALT2 )	return A_ALT;
	return key;
}

// the other way it comes (a letter's small one, the right Shift...), -1 none
int SPK_Twin( int key ) {
	if ( key >= A_CAP_A && key <= A_CAP_Z )
		return key - A_CAP_A + A_LOW_A;
	if ( key == A_SHIFT )	return A_SHIFT2;
	if ( key == A_CTRL )	return A_CTRL2;
	if ( key == A_ALT )		return A_ALT2;
	return -1;
}

void CL_SpaceKeys_Init( void ) {
	for ( int i = 0; i < SPK_NUM; i++ ) {
		const spkDef_t *d = &spkDefs[i];

		spk.cv[i] = Cvar_Get( d->cvar, d->def, CVAR_ARCHIVE_ND, va( "Space: the key for %s (two with a space between; Esc menu, Controls, Space)", d->label ) );
		spk.mod[i] = -1;
	}
}

static void SPK_Read( int a ) {
	char buf[64], *p, *word;

	if ( !spk.cv[a] || spk.mod[a] == spk.cv[a]->modificationCount )
		return;
	spk.mod[a] = spk.cv[a]->modificationCount;
	spk.keys[a][0] = spk.keys[a][1] = -1;
	Q_strncpyz( buf, spk.cv[a]->string, sizeof( buf ) );
	p = buf;
	for ( int n = 0; n < 2; ) {
		int k;

		while ( *p == ' ' )
			p++;
		if ( !*p )
			break;
		word = p;
		while ( *p && *p != ' ' )
			p++;
		if ( *p )
			*p++ = '\0';
		k = Key_StringToKeynum( word );
		if ( k > 0 && k < MAX_KEYS )
			spk.keys[a][n++] = SPK_Norm( k );
	}
}

void SPK_Keys( int a, int keys[2] ) {
	keys[0] = keys[1] = -1;
	if ( a < 0 || a >= SPK_NUM )
		return;
	SPK_Read( a );
	keys[0] = spk.keys[a][0];
	keys[1] = spk.keys[a][1];
}

qboolean SPK_Is( int key, int a ) {
	int keys[2];

	if ( key <= 0 )
		return qfalse;
	SPK_Keys( a, keys );
	key = SPK_Norm( key );
	return (qboolean)( key == keys[0] || key == keys[1] );
}

// the first action that key is for, -1 none
int SPK_Action( int key ) {
	for ( int a = 0; a < SPK_NUM; a++ ) {
		if ( SPK_Is( key, a ) )
			return a;
	}
	return -1;
}

const char *SPK_Command( int a ) {
	return a >= 0 && a < SPK_NUM ? spkDefs[a].command : NULL;
}

// "W" or "W or Q", for the HUD's hints; "(unbound)" none
const char *SPK_Name( int a ) {
	static char out[32][48];		// a few lines' worth at once (the help line has 18)
	static int which;
	int keys[2];
	char *s = out[which++ & 31];

	SPK_Keys( a, keys );
	if ( keys[0] < 0 )
		return "(unbound)";
	Q_strncpyz( s, Key_KeynumToString( keys[0] ), sizeof( out[0] ) );
	if ( keys[1] >= 0 )
		Q_strcat( s, sizeof( out[0] ), va( " or %s", Key_KeynumToString( keys[1] ) ) );
	return s;
}

/*
===============================================================================

The Controls page's Space tab (cl_escpages.cpp): its rows, and a key set or cleared

===============================================================================
*/

int CL_SpaceKeys_Count( void ) {
	return SPK_NUM;
}

const char *CL_SpaceKeys_Row( int i, const char **label, const char **desc ) {
	if ( i < 0 || i >= SPK_NUM )
		return NULL;
	*label = spkDefs[i].label;
	*desc = spkDefs[i].desc ? spkDefs[i].desc : "";
	return spkDefs[i].cvar;
}

static int SPK_ByCvar( const char *cvar ) {
	for ( int a = 0; a < SPK_NUM; a++ ) {
		if ( !Q_stricmp( cvar, spkDefs[a].cvar ) )
			return a;
	}
	return -1;
}

qboolean CL_SpaceKeys_Is( const char *cvar ) {
	return (qboolean)( SPK_ByCvar( cvar ) >= 0 );
}

// its keys, as the bind rows have theirs: how many
int CL_SpaceKeys_Get( const char *cvar, int keys[2] ) {
	SPK_Keys( SPK_ByCvar( cvar ), keys );
	return ( keys[0] >= 0 ) + ( keys[1] >= 0 );
}

static void SPK_Write( int a, const int keys[2] ) {
	char buf[64] = "";

	for ( int i = 0; i < 2; i++ ) {
		if ( keys[i] < 0 )
			continue;
		if ( buf[0] )
			Q_strcat( buf, sizeof( buf ), " " );
		Q_strcat( buf, sizeof( buf ), Key_KeynumToString( keys[i] ) );
	}
	Cvar_Set( spkDefs[a].cvar, buf );
}

void CL_SpaceKeys_Clear( const char *cvar ) {
	const int a = SPK_ByCvar( cvar );
	const int none[2] = { -1, -1 };

	if ( a >= 0 )
		SPK_Write( a, none );
}

// as the bind rows: a first or second key added, a third (or the same again) the only one; taken from
// any other space action that had it, so a key does one thing in flight
void CL_SpaceKeys_Set( const char *cvar, int key ) {
	const int a = SPK_ByCvar( cvar );
	int keys[2];

	if ( a < 0 )
		return;
	key = SPK_Norm( key );
	for ( int o = 0; o < SPK_NUM; o++ ) {
		int ok[2];

		if ( o == a )
			continue;
		SPK_Keys( o, ok );
		if ( ok[0] == key || ok[1] == key ) {
			const int left[2] = { ok[0] == key ? ok[1] : ok[0], -1 };

			SPK_Write( o, left );
		}
	}
	SPK_Keys( a, keys );
	if ( keys[0] >= 0 && keys[1] < 0 && keys[0] != key ) {
		keys[1] = key;
	} else {
		keys[0] = key;
		keys[1] = -1;
	}
	SPK_Write( a, keys );
}

// Defaults on the Space tab: every space key as it came
void CL_SpaceKeys_Defaults( void ) {
	for ( int a = 0; a < SPK_NUM; a++ )
		Cvar_Set( spkDefs[a].cvar, spkDefs[a].def );
}
