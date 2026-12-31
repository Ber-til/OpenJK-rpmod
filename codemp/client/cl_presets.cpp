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

// cl_presets.cpp -- characters saved and swapped to in one click (/presets, or PRESETS in the
// in-game menu)
//
// A preset is who you are: your name, model and skin, its colours, and your sabers and their
// colours, saved with the date. Each shows as a card: the name, the character standing with its
// hilts in hand, the skin, the sabers and when it was saved. One clicked becomes you at once.
// Kept in presets.txt. A star makes one a favorite; they're searched (name, model, sabers), shown
// favorites only, and paged through.
//
// /skinselect shows the skins of your model the same way, every model_<skin>.skin of it, worn in a
// click; a model with head_, torso_ and lower_ skins has a card to put them together, a part at
// a time. (All models, every model installed as a
// card, is gone: each model shown stays loaded until the next map, and big model folders ran the
// 32-bit game out of memory.)
//
// A preset's Link (and /outfits) shows the character's outfits, one a page, a card for each look: the
// presets /hood, /cloak and /mask change between (cl_outfit.cpp). A preset not linked yet is asked
// for its place there; a look's Pick goes to the presets, where the one clicked is it.

#include "client.h"
#include "ghoul2/G2.h"
#include "cl_widgets.h"
#include "cl_outfit.h"

#define PR_FILE				"presets.txt"
#define PR_CMD				"presets"
#define PR_SKIN_CMD			"skinselect"
#define PR_MAX				256
#define PR_MAX_SKINS		256
#define PR_MAX_PARTS		128
#define PR_VALUE_LEN		64
#define PR_MESSAGE_MS		5000
#define PR_CONFIRM_MS		3000

#define PR_TEXT_SCALE		0.8f
#define PR_CTRL_H			15.0f
#define PR_COLS				4
#define PR_ROWS				2
#define PR_CARD_W			146.0f
#define PR_CARD_H			186.0f
#define PR_CARD_GAP			6.0f
#define PR_GRID_X			( ( SCREEN_WIDTH - ( PR_COLS * PR_CARD_W + ( PR_COLS - 1 ) * PR_CARD_GAP ) ) * 0.5f )
#define PR_GRID_Y			60.0f
#define PR_VIEW_H			110.0f
#define PR_CARD_LOOKS		16			// linked presets named on their card, two columns
#define PR_CARD_VIEW_H		96.0f		// a preset card's: its own name's field under it

// what a preset keeps: the userinfo that makes a character
static const char *prKeys[] = {
	"name", "model", "char_color_red", "char_color_green", "char_color_blue",
	"saber1", "saber2", "color1", "color2"
};
#define PR_NUM_KEYS			( (int)ARRAY_LEN( prKeys ) )
enum { PR_K_NAME, PR_K_MODEL, PR_K_RED, PR_K_GREEN, PR_K_BLUE, PR_K_SABER1, PR_K_SABER2, PR_K_COLOR1, PR_K_COLOR2 };

typedef struct {
	char		values[PR_NUM_KEYS][PR_VALUE_LEN];
	char		date[32];
	qboolean	favorite;
	int			character;		// the C1B3R character it belongs to (cl_characters.cpp), 0 none
	char		id[9];			// its own: 8 hex, kept through renames (a holster item's presets name it)
	char		label[48];		// its player's own name for it, to tell it apart ("" none: the name it gives shows)
} prPreset_t;

enum { PR_MODE_PRESETS, PR_MODE_SKINS, PR_MODE_OUTFITS };

// a card's character, built once for its model and sabers
typedef struct {
	char			key[MAX_QPATH * 4];
	CGhoul2Info_v	*g2;
	vec3_t			mins, maxs;
	qboolean		measured;		// from its head and its feet, posed
	float			bottom, top;
	const char		*error;
	char			pose[MAX_QPATH * 2];	// the animations it plays, torso|legs ("" the stance)
} prView_t;

static prPreset_t	prPresets[PR_MAX];
static int			prNumPresets;
static prView_t		prViews[PR_MAX];
static prView_t		prSlotViews[8];		// a model's or a skin's card, by its place on the page
static prView_t		prPortrait;			// you, for the Esc menu's KOTOR Character tab
static prView_t		prOther;			// another player, for Inspect

static char			prSkins[PR_MAX_SKINS][MAX_QPATH];	// a model's: model_<this>.skin
static int			prNumSkins;
static char			prHeads[PR_MAX_PARTS][MAX_QPATH], prTorsos[PR_MAX_PARTS][MAX_QPATH], prLowers[PR_MAX_PARTS][MAX_QPATH];
static int			prNumHeads, prNumTorsos, prNumLowers;

static struct {
	qboolean	open;
	qhandle_t	font;
	float		cursorX, cursorY;
	qboolean	click;
	float		clickX, clickY;
	int			wheel;
	int			page;
	char		message[256];
	int			messageTime;
	int			confirm, confirmTime;	// the card whose Delete was clicked once
	int			mode;
	char		search[48];
	qboolean	typing;
	int			labelEdit;		// the card whose own name is being typed, -1 none
	qboolean	favOnly;
	qboolean	allChars;		// every character's presets, not only the one played's
	int			shown[PR_MAX_SKINS + PR_MAX + 1];	// what the pages show, filtered: presets, or skins (-1 the parts card)
	int			numShown;
	char		skinModel[MAX_QPATH];	// the model whose skins are shown
	int			head, torso, lower;		// the parts card's
	qboolean	picking;		// the preset clicked is an outfit's look, not worn
	int			pickOutfit, pickLook;
	char		placing[9];		// the preset a place is clicked for, its id, "" none
	char		looking[9];		// the linked look a card was turned to, its id, "" none: they show their base
	qboolean	linkBack;		// the outfits were come to from the presets: Esc goes back
} pr;

static vec4_t prWhite		= { 1.0f, 1.0f, 1.0f, 1.0f };
static vec4_t prPanel		= { 0.0f, 0.0f, 0.0f, 0.7f };
static vec4_t prPanelLight	= { 0.15f, 0.15f, 0.15f, 0.8f };
static vec4_t prCard		= { 0.06f, 0.06f, 0.09f, 0.92f };
static vec4_t prCardHover	= { 0.12f, 0.16f, 0.24f, 0.95f };
static vec4_t prHoverBox	= { 0.25f, 0.25f, 0.25f, 0.9f };
static vec4_t prDanger		= { 0.6f, 0.15f, 0.15f, 0.9f };
static vec4_t prBorder		= { 0.5f, 0.5f, 0.5f, 0.8f };
static vec4_t prDim			= { 0.7f, 0.7f, 0.7f, 1.0f };
static vec4_t prAccent		= { 1.0f, 0.8f, 0.3f, 1.0f };
static vec4_t prAccentFill	= { 0.45f, 0.35f, 0.1f, 0.9f };

static void PR_Message( const char *text ) {
	Q_strncpyz( pr.message, text, sizeof( pr.message ) );
	pr.messageTime = cls.realtime;
}

/*
===============================================================================

FILE

===============================================================================
*/

static void PR_FreeView( int i ) {
	if ( prViews[i].g2 )
		re->G2API_CleanGhoul2Models( &prViews[i].g2 );
	memset( &prViews[i], 0, sizeof( prViews[i] ) );
}

static void PR_FreeViews( void ) {
	for ( int i = 0; i < PR_MAX; i++ )
		PR_FreeView( i );
	for ( int i = 0; i < (int)ARRAY_LEN( prSlotViews ); i++ ) {
		if ( prSlotViews[i].g2 )
			re->G2API_CleanGhoul2Models( &prSlotViews[i].g2 );
		memset( &prSlotViews[i], 0, sizeof( prSlotViews[i] ) );
	}
	if ( prPortrait.g2 )
		re->G2API_CleanGhoul2Models( &prPortrait.g2 );
	memset( &prPortrait, 0, sizeof( prPortrait ) );
}

static void PR_Save( void ) {
	const fileHandle_t f = FS_FOpenFileWrite( PR_FILE );

	if ( !f ) {
		PR_Message( S_COLOR_YELLOW "Couldn't write " PR_FILE );
		return;
	}
	{
		const char *head = "// Presets: a character a block\n";

		FS_Write( head, strlen( head ), f );
	}
	for ( int i = 0; i < prNumPresets; i++ ) {
		const char *head = va( "preset \"%s\"\n{\n", prPresets[i].date );

		FS_Write( head, strlen( head ), f );
		for ( int k = 0; k < PR_NUM_KEYS; k++ ) {
			const char *line = va( "\t%s \"%s\"\n", prKeys[k], prPresets[i].values[k] );

			FS_Write( line, strlen( line ), f );
		}
		if ( prPresets[i].favorite )
			FS_Write( "\tfavorite \"1\"\n", (int)strlen( "\tfavorite \"1\"\n" ), f );
		if ( prPresets[i].character ) {
			const char *line = va( "\tcharacter \"%i\"\n", prPresets[i].character );

			FS_Write( line, strlen( line ), f );
		}
		if ( prPresets[i].id[0] ) {
			const char *line = va( "\tid \"%s\"\n", prPresets[i].id );

			FS_Write( line, strlen( line ), f );
		}
		if ( prPresets[i].label[0] ) {
			char label[sizeof( prPresets[i].label )];

			Q_strncpyz( label, prPresets[i].label, sizeof( label ) );
			for ( char *c = label; *c; c++ ) {
				if ( *c == '"' )
					*c = '\'';
			}
			const char *line = va( "\tlabel \"%s\"\n", label );

			FS_Write( line, strlen( line ), f );
		}
		FS_Write( "}\n", 2, f );
	}
	FS_FCloseFile( f );
}

static void PR_Save( void );

// 8 hex, a preset's id
static qboolean PR_IsId( const char *s ) {
	if ( !s || strlen( s ) != 8 )
		return qfalse;
	for ( int i = 0; i < 8; i++ ) {
		if ( !( ( s[i] >= '0' && s[i] <= '9' ) || ( s[i] >= 'a' && s[i] <= 'f' ) ) )
			return qfalse;
	}
	return qtrue;
}

// a new id, none of the others'
static void PR_NewId( char *out ) {
	static unsigned int seed;

	if ( !seed )
		seed = (unsigned int)Sys_Milliseconds() * 2654435761u ^ (unsigned int)rand();
	for ( ;; ) {
		qboolean taken = qfalse;

		seed = seed * 1664525u + 1013904223u;
		Com_sprintf( out, 9, "%08x", seed ^ ( (unsigned int)rand() << 16 ) );
		for ( int i = 0; i < prNumPresets && !taken; i++ )
			taken = (qboolean)( prPresets[i].id != out && !strcmp( prPresets[i].id, out ) );
		if ( !taken )
			return;
	}
}

static void PR_Load( void ) {
	char *buf;
	const char *p;

	prNumPresets = 0;
	if ( FS_ReadFile( PR_FILE, (void **)&buf ) <= 0 || !buf )
		return;
	p = buf;
	COM_BeginParseSession( PR_FILE );
	while ( prNumPresets < PR_MAX ) {
		const char *token = COM_ParseExt( &p, qtrue );
		prPreset_t *ps;

		if ( !token[0] )
			break;
		if ( Q_stricmp( token, "preset" ) )
			continue;
		ps = &prPresets[prNumPresets];
		memset( ps, 0, sizeof( *ps ) );
		Q_strncpyz( ps->date, COM_ParseExt( &p, qtrue ), sizeof( ps->date ) );
		token = COM_ParseExt( &p, qtrue );
		if ( strcmp( token, "{" ) )
			break;
		while ( 1 ) {
			char key[64];

			token = COM_ParseExt( &p, qtrue );
			if ( !token[0] || !strcmp( token, "}" ) )
				break;
			Q_strncpyz( key, token, sizeof( key ) );
			token = COM_ParseExt( &p, qfalse );
			if ( !Q_stricmp( key, "favorite" ) )
				ps->favorite = (qboolean)( atoi( token ) != 0 );
			if ( !Q_stricmp( key, "character" ) )
				ps->character = atoi( token );
			if ( !Q_stricmp( key, "id" ) && PR_IsId( token ) )
				Q_strncpyz( ps->id, token, sizeof( ps->id ) );
			if ( !Q_stricmp( key, "label" ) )
				Q_strncpyz( ps->label, token, sizeof( ps->label ) );
			for ( int k = 0; k < PR_NUM_KEYS; k++ ) {
				if ( !Q_stricmp( key, prKeys[k] ) )
					Q_strncpyz( ps->values[k], token, PR_VALUE_LEN );
			}
		}
		if ( ps->values[PR_K_MODEL][0] )
			prNumPresets++;
	}
	FS_FreeFile( buf );
	// one from before ids: given one, kept from now on
	{
		qboolean given = qfalse;

		for ( int i = 0; i < prNumPresets; i++ ) {
			if ( !prPresets[i].id[0] ) {
				PR_NewId( prPresets[i].id );
				given = qtrue;
			}
		}
		if ( given )
			PR_Save();
	}
}

/*
===============================================================================

SAVING AND SWAPPING

===============================================================================
*/

// who you are now
static void PR_FromCurrent( prPreset_t *ps ) {
	qtime_t t;

	memset( ps, 0, sizeof( *ps ) );
	for ( int k = 0; k < PR_NUM_KEYS; k++ )
		Q_strncpyz( ps->values[k], Cvar_VariableString( prKeys[k] ), PR_VALUE_LEN );
	Com_RealTime( &t );
	Com_sprintf( ps->date, sizeof( ps->date ), "%04i-%02i-%02i %02i:%02i", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min );
	ps->character = CL_Characters_ActiveId();
	PR_NewId( ps->id );
}

static void PR_SaveCurrent( void ) {
	if ( prNumPresets >= PR_MAX ) {
		PR_Message( S_COLOR_YELLOW "There are as many presets as there can be: delete one first" );
		return;
	}
	PR_FromCurrent( &prPresets[prNumPresets++] );
	PR_Save();
	pr.page = ( prNumPresets - 1 ) / ( PR_COLS * PR_ROWS );
	PR_Message( va( S_COLOR_GREEN "Saved %s" S_COLOR_GREEN " as a preset", prPresets[prNumPresets - 1].values[PR_K_NAME] ) );
}

// a preset becomes you: what differs is set, and goes to the server as one change
static void PR_Apply( int i ) {
	const prPreset_t *ps = &prPresets[i];

	for ( int k = 0; k < PR_NUM_KEYS; k++ ) {
		if ( strcmp( Cvar_VariableString( prKeys[k] ), ps->values[k] ) )
			Cvar_Set( prKeys[k], ps->values[k] );
	}
	Com_Printf( "Presets: you're %s" S_COLOR_WHITE " now (%s)\n", ps->values[PR_K_NAME], ps->values[PR_K_MODEL] );
}

static qboolean prViewsDue;		// the cards' models to be freed before the next frame draws (CL_Presets_Frame)

static void PR_Delete( int i ) {
	pr.labelEdit = -1;		// the cards move: no name half typed lands on another
	// not now: Delete is clicked while the page is drawn, and the cards before it this frame are
	// drawn by the renderer at the frame's end, from their models (freed now, a crash: #70)
	prViewsDue = qtrue;
	memmove( &prPresets[i], &prPresets[i + 1], ( prNumPresets - i - 1 ) * sizeof( prPresets[0] ) );
	prNumPresets--;
	PR_Save();
}

// for the outfits (cl_outfit.cpp), by a preset's id
int CL_Presets_Find( const char *id ) {
	for ( int i = 0; id[0] && i < prNumPresets; i++ ) {
		if ( !strcmp( prPresets[i].id, id ) )
			return i;
	}
	return -1;
}

const char *CL_Presets_Model( const char *id ) {
	const int i = CL_Presets_Find( id );

	return i >= 0 ? prPresets[i].values[PR_K_MODEL] : "";
}

// worn: all it sets as it is now, but for the name, which is changed by hand too
static qboolean PR_Wears( const prPreset_t *ps ) {
	for ( int k = 0; k < PR_NUM_KEYS; k++ ) {
		if ( k != PR_K_NAME && ps->values[k][0] && Q_stricmp( Cvar_VariableString( prKeys[k] ), ps->values[k] ) )
			return qfalse;
	}
	return qtrue;
}

qboolean CL_Presets_Wears( const char *id ) {
	const int i = CL_Presets_Find( id );

	return (qboolean)( i >= 0 && PR_Wears( &prPresets[i] ) );
}

// put on, in place of the one before: only what differs between them, so a name or a saber changed by hand stays
void CL_Presets_Wear( const char *id, const char *before ) {
	const int i = CL_Presets_Find( id ), was = CL_Presets_Find( before );

	for ( int k = 0; i >= 0 && k < PR_NUM_KEYS; k++ ) {
		const char *value = prPresets[i].values[k];

		if ( !value[0] || !strcmp( Cvar_VariableString( prKeys[k] ), value ) )
			continue;
		if ( k != PR_K_MODEL && was >= 0 && !strcmp( prPresets[was].values[k], value ) )
			continue;
		Cvar_Set( prKeys[k], value );
	}
}

// who you are now as a preset of the character's: the one it is already, or saved as a new one; its id
static const char *PR_SaveWorn( void ) {
	for ( int i = 0; i < prNumPresets; i++ ) {
		if ( prPresets[i].id[0] && ( !CL_Characters_ActiveId() || prPresets[i].character == CL_Characters_ActiveId() ) && PR_Wears( &prPresets[i] ) )
			return prPresets[i].id;
	}
	if ( prNumPresets >= PR_MAX ) {
		PR_Message( S_COLOR_YELLOW "There are as many presets as there can be: delete one first" );
		return "";
	}
	PR_FromCurrent( &prPresets[prNumPresets++] );
	PR_Save();
	return prPresets[prNumPresets - 1].id;
}

// for Characters (cl_characters.cpp): the keys a preset keeps, the presets, and one brought in
int CL_Presets_Keys( const char ***keys ) {
	*keys = prKeys;
	return PR_NUM_KEYS;
}

int CL_Presets_Count( void ) {
	if ( !pr.open )
		PR_Load();
	return prNumPresets;
}

// a preset's value for a key, its date, whether it's a favorite and whose it is
// a preset's own name, "" none
const char *CL_Presets_Label( int i ) {
	return i >= 0 && i < prNumPresets ? prPresets[i].label : "";
}

// what tells a preset apart: its own name, else the name it gives
const char *CL_Presets_Title( int i ) {
	if ( i < 0 || i >= prNumPresets )
		return "";
	return prPresets[i].label[0] ? prPresets[i].label : prPresets[i].values[PR_K_NAME];
}

const char *CL_Presets_Get( int i, int key, const char **date, qboolean *favorite, int *character ) {
	if ( i < 0 || i >= prNumPresets || key < 0 || key >= PR_NUM_KEYS )
		return "";
	*date = prPresets[i].date;
	*favorite = prPresets[i].favorite;
	*character = prPresets[i].character;
	return prPresets[i].values[key];
}

// a character's preset from C1B3R, kept here unless it is already (the same date and character)
void CL_Presets_Import( int character, const char *date, const char **values, qboolean favorite, const char *id, const char *label ) {
	prPreset_t *ps;

	CL_Presets_Count();
	for ( int i = 0; i < prNumPresets; i++ ) {
		if ( prPresets[i].character != character )
			continue;
		// known by its id; or the same date, which takes C1B3R's id when it has one. Its own name
		// as C1B3R has it (renamed on the web), unless it's being typed here
		if ( PR_IsId( id ) && !Q_stricmp( prPresets[i].id, id ) ) {
			if ( label && strcmp( prPresets[i].label, label ) && pr.labelEdit != i ) {
				Q_strncpyz( prPresets[i].label, label, sizeof( prPresets[i].label ) );
				PR_Save();
			}
			return;
		}
		if ( !Q_stricmp( prPresets[i].date, date ) ) {
			if ( PR_IsId( id ) && Q_stricmp( prPresets[i].id, id ) ) {
				Q_strncpyz( prPresets[i].id, id, sizeof( prPresets[i].id ) );
				PR_Save();
			}
			return;
		}
	}
	if ( prNumPresets >= PR_MAX || !values[PR_K_MODEL][0] )
		return;
	ps = &prPresets[prNumPresets++];
	memset( ps, 0, sizeof( *ps ) );
	for ( int k = 0; k < PR_NUM_KEYS; k++ )
		Q_strncpyz( ps->values[k], values[k], PR_VALUE_LEN );
	Q_strncpyz( ps->date, date, sizeof( ps->date ) );
	Q_strncpyz( ps->label, label ? label : "", sizeof( ps->label ) );
	ps->favorite = favorite;
	ps->character = character;
	if ( PR_IsId( id ) )
		Q_strncpyz( ps->id, id, sizeof( ps->id ) );
	else
		PR_NewId( ps->id );
	PR_FreeViews();
	PR_Save();
}

// what you wear now, kept as a preset of the character (a character's first, set up); not when
// one of its presets is that already
void CL_Presets_AddCurrent( int character ) {
	prPreset_t now;

	CL_Presets_Count();
	PR_FromCurrent( &now );
	for ( int i = 0; i < prNumPresets; i++ ) {
		if ( prPresets[i].character == character && !memcmp( prPresets[i].values, now.values, sizeof( now.values ) ) )
			return;
	}
	if ( prNumPresets >= PR_MAX ) {
		Com_Printf( S_COLOR_YELLOW "Presets: as many as there can be, what you wear isn't kept as one\n" );
		return;
	}
	now.character = character;
	prPresets[prNumPresets++] = now;
	PR_Save();
}

// a preset's id, "" none
const char *CL_Presets_Id( int i ) {
	return i >= 0 && i < prNumPresets ? prPresets[i].id : "";
}

// the id of the character's preset the look is now (every key as it is), "" none: a holster item
// is worn with it (cl_holster.cpp). Worked out once a frame
const char *CL_Presets_WornId( int character ) {
	static int frame = -1, forChar = -1;
	static char worn[9];

	if ( frame == cls.framecount && forChar == character )
		return worn;
	frame = cls.framecount;
	forChar = character;
	worn[0] = '\0';
	if ( !character )
		return worn;
	CL_Presets_Count();
	// every key the preset sets as it is now (one it leaves empty, as applying it does, is any);
	// then, when none is, the look without the name, if only one preset has it: a name changed
	// by hand, or by the server, is still that preset
	for ( int pass = 0; pass < 2 && !worn[0]; pass++ ) {
		int found = -1, count = 0;

		for ( int i = 0; i < prNumPresets; i++ ) {
			int k;

			if ( prPresets[i].character != character || !prPresets[i].id[0] )
				continue;
			for ( k = 0; k < PR_NUM_KEYS; k++ ) {
				if ( pass == 1 && !Q_stricmp( prKeys[k], "name" ) )
					continue;
				if ( prPresets[i].values[k][0] && strcmp( Cvar_VariableString( prKeys[k] ), prPresets[i].values[k] ) )
					break;
			}
			if ( k == PR_NUM_KEYS ) {
				if ( found < 0 )
					found = i;
				count++;
			}
		}
		if ( found >= 0 && ( pass == 0 || count == 1 ) )
			Q_strncpyz( worn, prPresets[found].id, sizeof( worn ) );
	}
	return worn;
}

// your appearance as a preset has it (the keys in CL_Presets_Keys' order)
void CL_Presets_SetAppearance( const char **values ) {
	for ( int k = 0; k < PR_NUM_KEYS; k++ ) {
		if ( values[k][0] && strcmp( Cvar_VariableString( prKeys[k] ), values[k] ) )
			Cvar_Set( prKeys[k], values[k] );
	}
}

/*
===============================================================================

THE CHARACTER ON A CARD

===============================================================================
*/

// a saber's hilt model, from the .sab file that has it (cl_sabers.cpp)
static qboolean PR_SaberModel( const char *saber, char *model, int size ) {
	clSaber_t info;

	model[0] = '\0';
	if ( CL_Saber_Find( saber, &info ) )
		Q_strncpyz( model, info.model, size );
	return (qboolean)( model[0] != '\0' );
}

// an animation from the animation.cfg beside the model's skeleton, held still on the whole body
static void PR_Pose( CGhoul2Info_v &g2, const char *anim ) {
	char path[MAX_QPATH], *buf, *slash;
	const char *gla = re->G2API_GetGLAName( g2, 0 ), *p;

	if ( !gla || !gla[0] )
		return;
	Q_strncpyz( path, gla, sizeof( path ) );
	if ( !( slash = strrchr( path, '/' ) ) )
		return;
	slash[1] = '\0';
	Q_strcat( path, sizeof( path ), "animation.cfg" );
	if ( FS_ReadFile( path, (void **)&buf ) <= 0 || !buf )
		return;
	p = buf;
	COM_BeginParseSession( path );
	while ( 1 ) {
		const char *token = COM_ParseExt( &p, qtrue );

		if ( !token[0] )
			break;
		if ( Q_stricmp( token, anim ) ) {
			SkipRestOfLine( &p );
			continue;
		}
		{
			const int first = atoi( COM_ParseExt( &p, qfalse ) );

			re->G2API_SetBoneAnim( g2, 0, "model_root", first, first + 1, BONE_ANIM_OVERRIDE_FREEZE, 0.001f,
				re->G2API_GetTime( cl.serverTime ), (float)first, 0 );
		}
		break;
	}
	FS_FreeFile( buf );
}

// an animation's first frame, its frames and their speed, from the animation.cfg beside the model's
// skeleton: qfalse if it hasn't it
static qboolean PR_AnimInfo( CGhoul2Info_v &g2, const char *anim, int *first, int *frames, float *fps ) {
	char path[MAX_QPATH], *buf, *slash;
	const char *gla = re->G2API_GetGLAName( g2, 0 ), *p;
	qboolean found = qfalse;

	if ( !gla || !gla[0] || !anim || !anim[0] )
		return qfalse;
	Q_strncpyz( path, gla, sizeof( path ) );
	if ( !( slash = strrchr( path, '/' ) ) )
		return qfalse;
	slash[1] = '\0';
	Q_strcat( path, sizeof( path ), "animation.cfg" );
	if ( FS_ReadFile( path, (void **)&buf ) <= 0 || !buf )
		return qfalse;
	p = buf;
	COM_BeginParseSession( path );
	while ( !found ) {
		const char *token = COM_ParseExt( &p, qtrue );

		if ( !token[0] )
			break;
		if ( Q_stricmp( token, anim ) ) {
			SkipRestOfLine( &p );
			continue;
		}
		*first = atoi( COM_ParseExt( &p, qfalse ) );
		*frames = atoi( COM_ParseExt( &p, qfalse ) );
		COM_ParseExt( &p, qfalse );		// its loop frames
		*fps = (float)fabs( atof( COM_ParseExt( &p, qfalse ) ) );
		found = qtrue;
	}
	FS_FreeFile( buf );
	return (qboolean)( found && *frames > 0 );
}

// one animation playing round and round on a bone and what's below it
static qboolean PR_Loop( CGhoul2Info_v &g2, const char *bone, const char *anim ) {
	int first, frames;
	float fps;

	if ( !PR_AnimInfo( g2, anim, &first, &frames, &fps ) )
		return qfalse;
	if ( fps <= 0.0f )
		fps = 20.0f;
	re->G2API_SetBoneAnim( g2, 0, bone, first, first + frames, BONE_ANIM_OVERRIDE_LOOP, fps / 20.0f,
		re->G2API_GetTime( cl.serverTime ), (float)first, 0 );
	return qtrue;
}

// a card's model, (re)built when its character changed: a model and skin as the model cvar has
// them ("name/skin", or "name/head|torso|lower"), with its sabers' hilts in its hands
static void PR_BuildView( prView_t *v, const char *model, const char *saber1, const char *saber2 ) {
	char key[sizeof( v->key )], name[MAX_QPATH], glm[MAX_QPATH], skinPath[MAX_QPATH], *slash;
	const char *skin = "default";
	qhandle_t hSkin;
	int bolts[2];

	Com_sprintf( key, sizeof( key ), "%s|%s|%s", model, saber1, saber2 );
	if ( !Q_stricmp( key, v->key ) )
		return;
	if ( v->g2 )
		re->G2API_CleanGhoul2Models( &v->g2 );
	memset( v, 0, sizeof( *v ) );
	Q_strncpyz( v->key, key, sizeof( v->key ) );

	Q_strncpyz( name, model, sizeof( name ) );
	slash = strchr( name, '/' );
	if ( slash ) {
		*slash = '\0';
		if ( slash[1] )
			skin = slash + 1;
	}
	Com_sprintf( glm, sizeof( glm ), "models/players/%s/model.glm", name );
	if ( CL_GlmBounds( glm, v->mins, v->maxs ) ) {
		v->error = "No such model here";
		return;
	}
	if ( strchr( skin, '|' ) ) {
		Com_sprintf( skinPath, sizeof( skinPath ), "models/players/%s/|%s", name, skin );
	} else {
		Com_sprintf( skinPath, sizeof( skinPath ), "models/players/%s/model_%s.skin", name, skin );
		if ( FS_ReadFile( skinPath, NULL ) <= 0 )
			Com_sprintf( skinPath, sizeof( skinPath ), "models/players/%s/model_default.skin", name );
	}
	hSkin = re->RegisterSkin( skinPath );
	if ( re->G2API_InitGhoul2Model( &v->g2, glm, 0, hSkin, 0, 0, 0 ) < 0 || !v->g2 ) {
		v->g2 = NULL;
		v->error = "Couldn't load the model";
		return;
	}
	re->G2API_SetSkin( *v->g2, 0, hSkin, hSkin );

	// the hilts in its hands, as the game puts them: model 1 on the right hand's bolt, 2 on the left's
	bolts[0] = re->G2API_AddBolt( *v->g2, 0, "*r_hand" );
	bolts[1] = re->G2API_AddBolt( *v->g2, 0, "*l_hand" );
	for ( int s = 0; s < 2; s++ ) {
		char hilt[MAX_QPATH];
		int index;

		if ( bolts[s] < 0 || !PR_SaberModel( s ? saber2 : saber1, hilt, sizeof( hilt ) ) )
			continue;
		index = re->G2API_InitGhoul2Model( &v->g2, hilt, s + 1, 0, 0, 0, 0 );
		if ( index > 0 )
			re->G2API_SetBoltInfo( *v->g2, index, bolts[s] );
	}
	PR_Pose( *v->g2, "BOTH_STAND1" );		// standing, the saber or not
}

// how tall it stands: its head's top to its feet, as posed; without a head top tag, its neck's and a head
// above it (a model made at another size than its bounds say, as Amani); the model's bounds without either
static void PR_Measure( prView_t *v ) {
	static const char *tags[] = { "*head_top", "*r_leg_foot", "*l_leg_foot", "*torso_cap_head", "*head_cap_torso" };
	vec3_t zero = { 0, 0, 0 };
	float z[5];
	int found = 0;

	v->measured = qtrue;
	v->bottom = v->mins[2];
	v->top = v->maxs[2];
	for ( int t = 0; t < 5; t++ ) {
		const int bolt = re->G2API_AddBolt( *v->g2, 0, tags[t] );
		mdxaBone_t m;

		if ( bolt < 0 || !re->G2API_GetBoltMatrix( *v->g2, 0, bolt, &m, zero, zero, cl.serverTime, NULL, zero ) )
			continue;
		z[t] = m.matrix[2][3];
		found |= 1 << t;
	}
	if ( ( found & 1 ) && ( found & 6 ) ) {
		const float feet = ( found & 2 ) && ( found & 4 ) ? Q_min( z[1], z[2] ) : ( found & 2 ) ? z[1] : z[2];

		v->bottom = feet - 3.0f;
		v->top = z[0] + 3.0f;
	} else if ( ( found & 24 ) && ( found & 6 ) ) {
		const float feet = ( found & 2 ) && ( found & 4 ) ? Q_min( z[1], z[2] ) : ( found & 2 ) ? z[1] : z[2];
		const float neck = ( found & 8 ) ? z[3] : z[4];

		if ( neck > feet ) {
			v->bottom = feet - 3.0f;
			v->top = neck + ( neck - feet ) * 0.2f + 3.0f;		// a head is about a fifth of the rest
		}
	}
}

static void PR_AddBlades( CGhoul2Info_v &g2, int index, const vec3_t angles, float length, const float *rgb );

// the character drawn in the card, tinted as given (a skin that takes a tint)
static void PR_RenderView( prView_t *v, const char *red, const char *green, const char *blue, float x, float y, float w, float h, float yaw,
	const float *blade = NULL, const char *saber1 = NULL, const char *saber2 = NULL, clBodyExtra_t extra = NULL, void *ctx = NULL ) {
	const float xScale = cls.glconfig.vidWidth / (float)SCREEN_WIDTH, yScale = cls.glconfig.vidHeight / (float)SCREEN_HEIGHT;
	refdef_t refdef;
	refEntity_t ent;
	vec3_t center, forward, angles;
	float halfH, fovX, fovY, dist;

	if ( !v->g2 )
		return;
	if ( !v->measured )
		PR_Measure( v );
	memset( &ent, 0, sizeof( ent ) );
	halfH = ( v->top - v->bottom ) * 0.5f;
	VectorSet( center, 0, 0, ( v->top + v->bottom ) * 0.5f );
	VectorSet( ent.angles, 0, yaw, 0 );

	memset( &refdef, 0, sizeof( refdef ) );
	refdef.x = (int)( x * xScale );
	refdef.y = (int)( y * yScale );
	refdef.width = (int)( w * xScale );
	refdef.height = (int)( h * yScale );
	fovY = 30.0f;
	fovX = RAD2DEG( 2.0f * atanf( tanf( DEG2RAD( fovY * 0.5f ) ) * refdef.width / (float)refdef.height ) );
	refdef.fov_x = fovX;
	refdef.fov_y = fovY;
	dist = Q_max( halfH / tanf( DEG2RAD( fovY * 0.5f ) ), halfH * 0.6f / tanf( DEG2RAD( fovX * 0.5f ) ) ) * 1.08f;
	VectorSet( angles, 0.0f, 180.0f, 0 );
	AngleVectors( angles, forward, NULL, NULL );
	VectorMA( center, -dist, forward, refdef.vieworg );
	AnglesToAxis( angles, refdef.viewaxis );
	// no dynamic glow in a preview (RDF_UIGLOW): drawn between the menus' 2D, its pass over the whole
	// screen broke the screen up in both renderers on some setups; the blade's own glow sprite stays
	refdef.rdflags = RDF_NOWORLDMODEL;
	refdef.time = cl.serverTime;

	ent.reType = RT_MODEL;
	ent.ghoul2 = v->g2;
	ent.renderfx = RF_NOSHADOW;
	AnglesToAxis( ent.angles, ent.axis );
	ent.shaderRGBA[0] = (byte)Com_Clampi( 0, 255, red[0] ? atoi( red ) : 255 );
	ent.shaderRGBA[1] = (byte)Com_Clampi( 0, 255, green[0] ? atoi( green ) : 255 );
	ent.shaderRGBA[2] = (byte)Com_Clampi( 0, 255, blue[0] ? atoi( blue ) : 255 );
	ent.shaderRGBA[3] = 255;
	ent.radius = halfH * 2.0f;

	re->ClearScene();
	re->AddRefEntityToScene( &ent );
	if ( extra )
		extra( ctx, v->g2, &ent );
	// the hilts' blades, lit: models 1 and 2 are the hilts (PR_BuildView)
	if ( blade ) {
		for ( int s = 0; s < 2; s++ ) {
			const char *saber = s ? saber2 : saber1;
			clSaber_t info;

			if ( !saber || !saber[0] || !Q_stricmp( saber, "none" ) || !re->G2API_HasGhoul2ModelOnIndex( &v->g2, s + 1 ) )
				continue;
			PR_AddBlades( *v->g2, s + 1, ent.angles, CL_Saber_Find( saber, &info ) ? info.length : 0.0f, blade );
		}
	}
	re->RenderScene( &refdef );
}

// you as you are now (your model, sabers and colours), turned yaw, in the box: the Esc menu's KOTOR
// Character tab
void CL_Presets_DrawPortrait( float x, float y, float w, float h, float yaw ) {
	if ( cls.state != CA_ACTIVE )
		return;
	PR_BuildView( &prPortrait, Cvar_VariableString( "model" ), Cvar_VariableString( "saber1" ), Cvar_VariableString( "saber2" ) );
	if ( prPortrait.g2 )
		PR_RenderView( &prPortrait, Cvar_VariableString( "char_color_red" ), Cvar_VariableString( "char_color_green" ),
			Cvar_VariableString( "char_color_blue" ), x, y, w, h, yaw );
}

// a hilt's blades, lit in rgb (0..1): every *bladeN tag of model index on it
static void PR_AddBlades( CGhoul2Info_v &g2, int index, const vec3_t angles, float length, const float *rgb ) {
	static qhandle_t rgbGlow, rgbCore, glows[6], cores[6];
	static qboolean registered;
	static const char *names[6] = { "red", "orange", "yellow", "green", "blue", "purple" };
	static const float hues[6][3] = { { 1, 0.2f, 0.2f }, { 1, 0.5f, 0.1f }, { 1, 1, 0.2f }, { 0.2f, 1, 0.2f }, { 0.2f, 0.4f, 1 }, { 0.8f, 0.2f, 1 } };
	qhandle_t glow, core;
	byte color[4];

	if ( !registered ) {
		registered = qtrue;
		rgbGlow = re->RegisterShader( "gfx/effects/sabers/rgb_glow" );
		rgbCore = re->RegisterShader( "gfx/effects/sabers/rgb_core" );
		for ( int i = 0; i < 6; i++ ) {
			glows[i] = re->RegisterShader( va( "gfx/effects/sabers/%s_glow", names[i] ) );
			cores[i] = re->RegisterShader( va( "gfx/effects/sabers/%s_line", names[i] ) );
		}
	}
	// RPMod's blades of any colour; without them, the base game's nearest
	if ( rgbGlow && rgbCore ) {
		glow = rgbGlow;
		core = rgbCore;
		for ( int k = 0; k < 3; k++ )
			color[k] = (byte)Com_Clampi( 0, 255, (int)( rgb[k] * 255.0f + 0.5f ) );
	} else {
		int best = 0;
		float bestD = 99.0f;

		for ( int i = 0; i < 6; i++ ) {
			const float d = Square( hues[i][0] - rgb[0] ) + Square( hues[i][1] - rgb[1] ) + Square( hues[i][2] - rgb[2] );

			if ( d < bestD ) {
				bestD = d;
				best = i;
			}
		}
		glow = glows[best];
		core = cores[best];
		color[0] = color[1] = color[2] = 255;
	}
	color[3] = 255;
	if ( length <= 0.0f )
		length = 40.0f;		// the game's

	for ( int n = 1; n <= 8; n++ ) {
		const int bolt = re->G2API_AddBolt( g2, index, va( "*blade%i", n ) );
		vec3_t zero = { 0, 0, 0 }, org, dir;
		mdxaBone_t m;
		refEntity_t blade;

		if ( bolt < 0 || !re->G2API_GetBoltMatrix( g2, index, bolt, &m, angles, zero, cl.serverTime, NULL, zero ) )
			break;
		VectorSet( org, m.matrix[0][3], m.matrix[1][3], m.matrix[2][3] );
		VectorSet( dir, -m.matrix[0][1], -m.matrix[1][1], -m.matrix[2][1] );	// the blade comes out along -Y
		VectorNormalize( dir );

		// its glow, then its hot core, as the game draws them
		memset( &blade, 0, sizeof( blade ) );
		blade.reType = RT_SABER_GLOW;
		blade.customShader = glow;
		VectorCopy( org, blade.origin );
		VectorCopy( dir, blade.axis[0] );
		blade.saberLength = length;
		blade.radius = 3.0f;
		memcpy( blade.shaderRGBA, color, 4 );
		blade.renderfx = RF_NOSHADOW;
		re->AddRefEntityToScene( &blade );

		blade.reType = RT_LINE;
		blade.customShader = core;
		VectorMA( org, length, dir, blade.origin );
		VectorMA( org, -1.0f, dir, blade.oldorigin );
		blade.radius = 1.0f;
		re->AddRefEntityToScene( &blade );
	}
}

// a player as their info string has them (model, sabers), turned yaw, in the box: Inspect. torso and
// legs, when given, play round and round; blade (0..1), when given, lights the hilts. Their colours
// aren't sent by the game, so the model is drawn as it is
void CL_Presets_DrawCharacter( const char *model, const char *saber1, const char *saber2, const char *torso, const char *legs,
	const float *blade, float x, float y, float w, float h, float yaw, clBodyExtra_t extra, void *ctx ) {
	char pose[sizeof( prOther.pose )];

	if ( cls.state != CA_ACTIVE )
		return;
	// another pose: the model made again, in its stance, and played from the pose's start
	Com_sprintf( pose, sizeof( pose ), "%s|%s", torso ? torso : "", legs ? legs : "" );
	if ( strcmp( pose, prOther.pose ) )
		prOther.key[0] = '\0';
	PR_BuildView( &prOther, model, saber1, saber2 );
	if ( !prOther.g2 )
		return;
	if ( strcmp( pose, prOther.pose ) ) {
		Q_strncpyz( prOther.pose, pose, sizeof( prOther.pose ) );
		if ( torso && torso[0] ) {
			const char *lower = legs && legs[0] ? legs : torso;

			PR_Loop( *prOther.g2, "model_root", lower );
			if ( Q_stricmp( lower, torso ) )
				PR_Loop( *prOther.g2, "lower_lumbar", torso );
		}
		prOther.measured = qfalse;
	}
	PR_RenderView( &prOther, "", "", "", x, y, w, h, yaw, blade, saber1, saber2, extra, ctx );
}

// why it couldn't be drawn, NULL if it was
const char *CL_Presets_CharacterError( void ) {
	return prOther.g2 ? NULL : prOther.error ? prOther.error : "No model";
}

// a model let go of while the frame is drawn: the renderer still draws it at the frame's end (its
// bones read then), so it's freed on the next frame, not now (a window closed by its own button)
static CGhoul2Info_v *prDoomed[4];
static int prNumDoomed;

void CL_Presets_FreeCharacter( void ) {
	if ( prOther.g2 ) {
		if ( prNumDoomed < (int)ARRAY_LEN( prDoomed ) )
			prDoomed[prNumDoomed++] = prOther.g2;
		else
			re->G2API_CleanGhoul2Models( &prOther.g2 );
	}
	memset( &prOther, 0, sizeof( prOther ) );
}

// the same for every tool: a Ghoul2 instance let go of while the frame is made (a preview closed by its
// own button, a ship's hull read again) may still be drawn at the frame's end, its surfaces reading its
// bones then: freed on the next frame, not now (Launch in the Inventory crashed on a .glm ship)
static CGhoul2Info_v *g2Later[128];
static int g2NumLater;

void CL_G2_FreeLater( CGhoul2Info_v **g2 ) {
	if ( !g2 || !*g2 )
		return;
	if ( g2NumLater < (int)ARRAY_LEN( g2Later ) ) {
		g2Later[g2NumLater++] = *g2;
		*g2 = NULL;
	} else {
		re->G2API_CleanGhoul2Models( g2 );
	}
}

// those let go of before now freed: the frame they were drawn in is done (or the renderer goes)
void CL_G2_FreeLaterNow( void ) {
	while ( g2NumLater > 0 ) {
		if ( re )
			re->G2API_CleanGhoul2Models( &g2Later[--g2NumLater] );
		else
			g2Later[--g2NumLater] = NULL;
	}
}

// before anything's drawn: the models let go of last frame freed
void CL_Presets_Frame( void ) {
	while ( prNumDoomed > 0 )
		re->G2API_CleanGhoul2Models( &prDoomed[--prNumDoomed] );
	CL_G2_FreeLaterNow();
	if ( prViewsDue ) {
		prViewsDue = qfalse;
		PR_FreeViews();
	}
}

// the renderer's models are gone with it: dropped, not freed
void CL_Presets_RendererRestarted( void ) {
	prViewsDue = qfalse;
	memset( &prPortrait, 0, sizeof( prPortrait ) );
	memset( &prOther, 0, sizeof( prOther ) );
	prNumDoomed = 0;
}

/*
===============================================================================

SKINS AND MODELS

===============================================================================
*/

static int QDECL PR_CompareNames( const void *a, const void *b ) {
	return Q_stricmp( (const char *)a, (const char *)b );
}

// a model's skins: model_<skin>.skin each a skin, head_, torso_ and lower_ the parts a character
// is put together from
static void PR_ListSkins( const char *model ) {
	char **list;
	int n;

	Q_strncpyz( pr.skinModel, model, sizeof( pr.skinModel ) );
	prNumSkins = prNumHeads = prNumTorsos = prNumLowers = 0;
	list = FS_ListFiles( va( "models/players/%s", model ), ".skin", &n );
	for ( int i = 0; i < n; i++ ) {
		char name[MAX_QPATH];

		COM_StripExtension( list[i], name, sizeof( name ) );
		if ( !Q_stricmpn( name, "model_", 6 ) && name[6] && prNumSkins < PR_MAX_SKINS )
			Q_strncpyz( prSkins[prNumSkins++], name + 6, sizeof( prSkins[0] ) );
		else if ( !Q_stricmpn( name, "head_", 5 ) && prNumHeads < PR_MAX_PARTS )
			Q_strncpyz( prHeads[prNumHeads++], name, sizeof( prHeads[0] ) );
		else if ( !Q_stricmpn( name, "torso_", 6 ) && prNumTorsos < PR_MAX_PARTS )
			Q_strncpyz( prTorsos[prNumTorsos++], name, sizeof( prTorsos[0] ) );
		else if ( !Q_stricmpn( name, "lower_", 6 ) && prNumLowers < PR_MAX_PARTS )
			Q_strncpyz( prLowers[prNumLowers++], name, sizeof( prLowers[0] ) );
	}
	FS_FreeFileList( list );
	qsort( prSkins, prNumSkins, sizeof( prSkins[0] ), PR_CompareNames );
	qsort( prHeads, prNumHeads, sizeof( prHeads[0] ), PR_CompareNames );
	qsort( prTorsos, prNumTorsos, sizeof( prTorsos[0] ), PR_CompareNames );
	qsort( prLowers, prNumLowers, sizeof( prLowers[0] ), PR_CompareNames );
	// default first
	for ( int i = 1; i < prNumSkins; i++ ) {
		if ( !Q_stricmp( prSkins[i], "default" ) ) {
			char keep[MAX_QPATH];

			Q_strncpyz( keep, prSkins[i], sizeof( keep ) );
			memmove( prSkins[1], prSkins[0], i * sizeof( prSkins[0] ) );
			Q_strncpyz( prSkins[0], keep, sizeof( prSkins[0] ) );
			break;
		}
	}
	// the parts as worn now, when it's this model in parts; else the first of each
	pr.head = pr.torso = pr.lower = 0;
	{
		char now[MAX_QPATH], *slash;

		Q_strncpyz( now, Cvar_VariableString( "model" ), sizeof( now ) );
		slash = strchr( now, '/' );
		if ( slash && strchr( slash, '|' ) ) {
			char *parts[3] = { slash + 1, NULL, NULL };

			*slash = '\0';
			if ( !Q_stricmp( now, model ) ) {
				parts[1] = strchr( parts[0], '|' );
				if ( parts[1] ) {
					*parts[1]++ = '\0';
					parts[2] = strchr( parts[1], '|' );
					if ( parts[2] )
						*parts[2]++ = '\0';
				}
				for ( int i = 0; i < prNumHeads; i++ )
					if ( !Q_stricmp( prHeads[i], parts[0] ) ) pr.head = i;
				for ( int i = 0; parts[1] && i < prNumTorsos; i++ )
					if ( !Q_stricmp( prTorsos[i], parts[1] ) ) pr.torso = i;
				for ( int i = 0; parts[2] && i < prNumLowers; i++ )
					if ( !Q_stricmp( prLowers[i], parts[2] ) ) pr.lower = i;
			}
		}
	}
}

// the model's parts to put together: a head, a torso and legs
static qboolean PR_HasParts( void ) {
	return (qboolean)( prNumHeads && prNumTorsos && prNumLowers );
}

static const char *PR_PartsValue( void ) {
	return va( "%s/%s|%s|%s", pr.skinModel, prHeads[pr.head], prTorsos[pr.torso], prLowers[pr.lower] );
}

// the model you are, without its skin
static const char *PR_CurrentModel( void ) {
	static char name[MAX_QPATH];
	char *slash;

	Q_strncpyz( name, Cvar_VariableString( "model" ), sizeof( name ) );
	slash = strchr( name, '/' );
	if ( slash )
		*slash = '\0';
	return name[0] ? name : "kyle";
}

static void PR_ShowSkins( const char *model ) {
	PR_ListSkins( model );
	pr.mode = PR_MODE_SKINS;
	pr.page = 0;
	pr.search[0] = '\0';
	pr.typing = qfalse;
}

// the outfits, on that one's page
static void PR_ShowOutfits( int outfit ) {
	pr.mode = PR_MODE_OUTFITS;
	pr.picking = qfalse;
	pr.placing[0] = '\0';
	pr.page = 0;
	for ( int i = 0; i < outfit; i++ )
		pr.page += CL_Outfit_Mine( i ) ? 1 : 0;
	pr.search[0] = '\0';
	pr.typing = qfalse;
	pr.confirm = -1;
	WG_PopupClose();
}

// a preset's Link: where it's linked, or its place asked for
static void PR_Link( const char *id ) {
	int outfit, look;

	if ( CL_Outfit_Linked( id, &outfit, &look ) ) {
		PR_ShowOutfits( outfit );
	} else {
		outfit = CL_Outfit_Worn();
		for ( int i = 0; outfit < 0 && i < CL_Outfit_Count(); i++ )
			outfit = CL_Outfit_Mine( i ) ? i : -1;
		if ( outfit < 0 )
			outfit = CL_Outfit_New();
		if ( outfit < 0 ) {
			PR_Message( S_COLOR_YELLOW "That's as many outfits as there can be" );
			return;
		}
		PR_ShowOutfits( outfit );
		Q_strncpyz( pr.placing, id, sizeof( pr.placing ) );
	}
	pr.linkBack = qtrue;
}

// the model becomes yours
static void PR_SetModel( const char *value ) {
	Cvar_Set( "model", value );
	PR_Message( va( S_COLOR_GREEN "You're %s now", value ) );
	Com_Printf( "Skin select: you're %s now\n", value );
}

/*
===============================================================================

OPENING AND INPUT

===============================================================================
*/

static void PR_LabelDone( void );

static void PR_Close( void ) {
	if ( !pr.open )
		return;
	PR_LabelDone();
	CL_Outfit_Tidy();
	pr.open = qfalse;
	pr.typing = qfalse;
	WG_PopupClose();
	Key_SetCatcher( Key_GetCatcher() & ~KEYCATCH_PRESETS );
}

void CL_Presets_Close( void ) {
	PR_Close();
}

static qboolean PR_Open( int mode ) {
	if ( cls.state != CA_ACTIVE || !cls.cgameStarted ) {
		Com_Printf( "%s: join a server first\n", mode == PR_MODE_PRESETS ? "Presets" : mode == PR_MODE_OUTFITS ? "Outfits" : "Skin select" );
		return qfalse;
	}
	if ( !pr.open ) {
		CL_ModelManager_Close();
		CL_NpcManager_Close();
		CL_ShaderManager_Close();
		CL_EffectManager_Close();
		CL_Storyteller_Close();
		CL_RpCinematic_EditorClose();
		CL_MapEditor_Close();
		CL_SoundManager_Close();
		CL_AnimManager_Close();
		CL_SpecialMoves_Close();
		CL_ChatLog_Close();
		CL_Inventory_Close();
		CL_Inspect_Close();
		CL_Holster_Close();
		CL_Characters_Close();

		pr.font = re->RegisterFont( "arialnb" );
		if ( !pr.font )
			pr.font = cls.menuFont;
		pr.cursorX = SCREEN_WIDTH * 0.5f;
		pr.cursorY = SCREEN_HEIGHT * 0.5f;
		pr.click = qfalse;
		pr.wheel = 0;
		pr.confirm = -1;
		pr.looking[0] = '\0';
		pr.open = qtrue;
		Key_SetCatcher( Key_GetCatcher() | KEYCATCH_PRESETS );
	}
	PR_Load();
	pr.typing = qfalse;
	pr.picking = qfalse;
	pr.placing[0] = '\0';
	pr.linkBack = qfalse;
	if ( mode == PR_MODE_PRESETS ) {
		pr.mode = PR_MODE_PRESETS;
		pr.search[0] = '\0';
		pr.page = Com_Clampi( 0, Q_max( 0, ( prNumPresets - 1 ) / ( PR_COLS * PR_ROWS ) ), pr.page );
	} else {
		pr.mode = mode;
	}
	return qtrue;
}

static void PR_Cmd_f( void ) {
	const char *arg = Cmd_Argv( 1 );

	if ( !arg[0] ) {
		if ( pr.open && pr.mode == PR_MODE_PRESETS )
			PR_Close();
		else
			PR_Open( PR_MODE_PRESETS );
	} else if ( !Q_stricmp( arg, "close" ) ) {
		PR_Close();
	} else if ( !Q_stricmp( arg, "save" ) ) {
		PR_Load();
		PR_SaveCurrent();
		Com_Printf( "%s\n", pr.message );
	} else if ( !Q_stricmp( arg, "list" ) ) {
		PR_Load();
		for ( int i = 0; i < prNumPresets; i++ )
			Com_Printf( "  %i  %s%s" S_COLOR_WHITE "  %s  %s\n", i + 1, prPresets[i].favorite ? S_COLOR_YELLOW "* " S_COLOR_WHITE : "", prPresets[i].values[PR_K_NAME],
				prPresets[i].values[PR_K_MODEL], prPresets[i].date );
	} else if ( atoi( arg ) > 0 ) {
		PR_Load();
		if ( atoi( arg ) <= prNumPresets )
			PR_Apply( atoi( arg ) - 1 );
		else
			Com_Printf( "Presets: there's no preset %s\n", arg );
	} else {
		Com_Printf( "usage: " PR_CMD "          open or close them (the in-game menu's PRESETS)\n" );
		Com_Printf( "       " PR_CMD " save     save who you are now as a preset\n" );
		Com_Printf( "       " PR_CMD " list     the presets, numbered (* a favorite)\n" );
		Com_Printf( "       " PR_CMD " <number> become that one\n" );
	}
}

// /skinselect [model]: the model's skins, yours when none is named
static void PR_SkinSelect_f( void ) {
	const char *arg = Cmd_Argv( 1 );

	if ( !arg[0] && pr.open && pr.mode == PR_MODE_SKINS ) {
		PR_Close();
		return;
	}
	if ( !Q_stricmp( arg, "models" ) ) {
		Com_Printf( "Skin select: All models is off, as showing every model installed is too much for the 32-bit game. "
			"/" PR_SKIN_CMD " <model> shows one model's skins\n" );
		return;
	}
	if ( !PR_Open( PR_MODE_SKINS ) )
		return;
	PR_ShowSkins( arg[0] ? arg : PR_CurrentModel() );
	if ( arg[0] && FS_ReadFile( va( "models/players/%s/model.glm", arg ), NULL ) <= 0 )
		PR_Message( va( S_COLOR_YELLOW "There's no model %s here", arg ) );
}

// /outfits: opened or closed; make: open, as what you wear isn't linked
void CL_Presets_OpenOutfits( qboolean make ) {
	if ( !make && pr.open && pr.mode == PR_MODE_OUTFITS ) {
		PR_Close();
		return;
	}
	if ( !PR_Open( PR_MODE_OUTFITS ) )
		return;
	{
		int worn = CL_Outfit_Worn(), any = -1;

		for ( int i = 0; i < CL_Outfit_Count() && any < 0; i++ )
			any = CL_Outfit_Mine( i ) ? i : -1;
		if ( any < 0 )
			CL_Outfit_New();
		PR_ShowOutfits( worn );
		if ( make && worn < 0 )
			PR_Message( S_COLOR_YELLOW "What you wear isn't linked yet: press As worn on the card that says how you look now" );
	}
}

void CL_Presets_Init( void ) {
	memset( &pr, 0, sizeof( pr ) );
	pr.confirm = -1;
	pr.labelEdit = -1;
	Cmd_AddCommand( PR_CMD, PR_Cmd_f, "Characters saved, and swapped to in one click" );
	Cmd_AddCommand( PR_SKIN_CMD, PR_SkinSelect_f, "Every skin of your model (or the one named), to wear in one click" );
}

// cgame is going away: the card models with it; the next server may have other models
void CL_Presets_Shutdown( void ) {
	PR_Close();
	PR_FreeViews();
}

static qboolean PR_IsToggleKey( int key ) {
	const char *binding = Key_GetBinding( key );

	return (qboolean)( VALIDSTRING( binding ) && ( !Q_stricmp( binding, PR_CMD ) || !Q_stricmp( binding, PR_SKIN_CMD ) || !Q_stricmp( binding, "outfits" ) ) );
}

static int PR_Pages( void ) {
	return Q_max( 1, ( pr.numShown + PR_COLS * PR_ROWS - 1 ) / ( PR_COLS * PR_ROWS ) );
}

void CL_Presets_KeyEvent( int key, qboolean down ) {
	if ( !pr.open || !down )
		return;
	if ( key == A_MOUSE1 ) {
		pr.click = qtrue;
		pr.clickX = pr.cursorX;
		pr.clickY = pr.cursorY;
		return;
	}
	// an open list of parts: the wheel scrolls it, the keys are its
	if ( WG_PopupOpen() && ( key == A_MWHEELUP || key == A_MWHEELDOWN ) ) {
		pr.wheel += key == A_MWHEELUP ? -1 : 1;
		return;
	}
	if ( WG_PopupKey( key ) )
		return;
	// a preset's own name typed
	if ( pr.labelEdit >= 0 && pr.labelEdit < prNumPresets ) {
		if ( key == A_ENTER || key == A_KP_ENTER || key == A_TAB ) {
			PR_LabelDone();
			return;
		}
		WG_EditKey( prPresets[pr.labelEdit].label, sizeof( prPresets[0].label ), key, NULL );
		if ( key != A_MWHEELUP && key != A_MWHEELDOWN && key != A_PAGE_UP && key != A_PAGE_DOWN )
			return;
	}
	// typed in the search
	if ( pr.typing ) {
		if ( key == A_ENTER || key == A_KP_ENTER ) {
			pr.typing = qfalse;
			return;
		}
		if ( WG_EditKey( pr.search, sizeof( pr.search ), key, NULL ) & WG_EDIT_CHANGED )
			pr.page = 0;
		if ( key != A_MWHEELUP && key != A_MWHEELDOWN && key != A_PAGE_UP && key != A_PAGE_DOWN )
			return;
	}
	if ( PR_IsToggleKey( key ) ) {
		PR_Close();
		return;
	}
	switch ( key ) {
	case A_MWHEELUP:
	case A_CURSOR_LEFT:
	case A_PAGE_UP:
		pr.page = Q_max( 0, pr.page - 1 );
		break;
	case A_MWHEELDOWN:
	case A_CURSOR_RIGHT:
	case A_PAGE_DOWN:
		pr.page = Q_min( PR_Pages() - 1, pr.page + 1 );
		break;
	case A_HOME:
		pr.page = 0;
		break;
	case A_END:
		pr.page = PR_Pages() - 1;
		break;
	default:
		break;
	}
}

void CL_Presets_CharEvent( int ch ) {
	if ( WG_PopupChar( ch ) )
		return;
	if ( pr.open && pr.labelEdit >= 0 && pr.labelEdit < prNumPresets ) {
		if ( ch != '"' )
			WG_EditChar( prPresets[pr.labelEdit].label, sizeof( prPresets[0].label ), ch, NULL );
		return;
	}
	if ( pr.open && pr.typing && WG_EditChar( pr.search, sizeof( pr.search ), ch, NULL ) )
		pr.page = 0;
}

void CL_Presets_MouseEvent( int dx, int dy ) {
	pr.cursorX = Com_Clamp( 0, SCREEN_WIDTH, pr.cursorX + dx );
	pr.cursorY = Com_Clamp( 0, SCREEN_HEIGHT, pr.cursorY + dy );
}

// out of the search first, then a model's skins back to the models, then closed
void CL_Presets_Escape( void ) {
	if ( WG_PopupOpen() ) {
		WG_PopupClose();
		return;
	}
	if ( pr.labelEdit >= 0 ) {
		PR_LabelDone();
		return;
	}
	if ( pr.typing ) {
		pr.typing = qfalse;
		return;
	}
	if ( pr.picking ) {
		const qboolean back = pr.linkBack;

		PR_ShowOutfits( pr.pickOutfit );
		pr.linkBack = back;
		return;
	}
	if ( pr.mode == PR_MODE_OUTFITS && ( pr.linkBack || pr.placing[0] ) ) {
		CL_Outfit_Tidy();
		PR_Open( PR_MODE_PRESETS );
		return;
	}
	PR_Close();
}

/*
===============================================================================

DRAWING

===============================================================================
*/

static void PR_Fill( float x, float y, float w, float h, const float *color ) {
	re->SetColor( color );
	re->DrawStretchPic( x, y, w, h, 0, 0, 0, 0, cls.whiteShader );
	re->SetColor( NULL );
}

static void PR_Box( float x, float y, float w, float h, const float *fill ) {
	PR_Fill( x, y, w, h, fill );
	PR_Fill( x, y, w, 1, prBorder );
	PR_Fill( x, y + h - 1, w, 1, prBorder );
	PR_Fill( x, y, 1, h, prBorder );
	PR_Fill( x + w - 1, y, 1, h, prBorder );
}

static float PR_TextWidth( const char *text, float scale ) {
	return (float)re->Font_StrLenPixels( text, pr.font, scale );
}

// cut to fit, centred in w when centred
static void PR_Text( float x, float y, float w, const char *text, const float *color, float scale, qboolean centred ) {
	char buf[MAX_STRING_CHARS];
	int len;

	Q_strncpyz( buf, text, sizeof( buf ) );
	len = strlen( buf );
	while ( len > 3 && PR_TextWidth( buf, scale ) > w ) {
		len--;
		buf[len - 3] = buf[len - 2] = buf[len - 1] = '.';
		buf[len] = '\0';
	}
	if ( centred )
		x += ( w - PR_TextWidth( buf, scale ) ) * 0.5f;
	re->Font_DrawString( (int)x, (int)y, buf, color, pr.font | STYLE_DROPSHADOW, -1, scale );
}

// text in its colours, RPMod's ^a-^z and ^A-^Z too, as the console shows them: a run a colour,
// as the renderer only knows ^0-^9. Cut to fit, centred in w when centred
static void PR_ColorText( float x, float y, float w, const char *text, float scale, qboolean centred ) {
	char plain[MAX_STRING_CHARS], run[MAX_STRING_CHARS];
	vec4_t color = { 1.0f, 1.0f, 1.0f, 1.0f };
	int len = 0, cut, n = 0;

	// the letters alone, to measure
	for ( const char *p = text; *p && len < (int)sizeof( plain ) - 1; p++ ) {
		if ( Con_TypedColor( p ) ) {
			p++;
			continue;
		}
		plain[len++] = *p;
	}
	plain[len] = '\0';
	cut = len;
	while ( cut > 0 && PR_TextWidth( plain, scale ) > w ) {
		plain[--cut] = '\0';
	}
	if ( centred )
		x += ( w - PR_TextWidth( plain, scale ) ) * 0.5f;

	for ( const char *p = text; *p && n < cut; p++ ) {
		const float *c = Con_TypedColor( p );
		int r = 0;

		if ( c ) {
			VectorCopy( c, color );
			p++;
			continue;
		}
		// this colour's letters
		while ( p[r] && !Con_TypedColor( p + r ) && n + r < cut ) {
			run[r] = p[r];
			r++;
		}
		run[r] = '\0';
		re->Font_DrawString( (int)x, (int)y, run, color, pr.font | STYLE_DROPSHADOW, -1, scale );
		x += PR_TextWidth( run, scale );
		n += r;
		p += r - 1;
	}
}

static qboolean PR_InRect( float x, float y, float w, float h ) {
	if ( WG_PopupHover( pr.cursorX, pr.cursorY ) )
		return qfalse;
	return (qboolean)( pr.cursorX >= x && pr.cursorX < x + w && pr.cursorY >= y && pr.cursorY < y + h );
}

static qboolean PR_Clicked( float x, float y, float w, float h ) {
	if ( !pr.click || pr.clickX < x || pr.clickX >= x + w || pr.clickY < y || pr.clickY >= y + h )
		return qfalse;
	pr.click = qfalse;
	return qtrue;
}

static qboolean PR_Button( float x, float y, float w, const char *label, const float *fill ) {
	PR_Box( x, y, w, PR_CTRL_H, PR_InRect( x, y, w, PR_CTRL_H ) ? prHoverBox : fill );
	PR_Text( x, y + 2, w, label, prWhite, PR_TEXT_SCALE, qtrue );
	return PR_Clicked( x, y, w, PR_CTRL_H );
}

// a saber's name as it reads: its file name, the colour after it
static const char *PR_SaberText( const prPreset_t *ps ) {
	static const char *colors[] = { "red", "orange", "yellow", "green", "blue", "purple" };
	const char *s1 = ps->values[PR_K_SABER1], *s2 = ps->values[PR_K_SABER2];
	const int c1 = atoi( ps->values[PR_K_COLOR1] ), c2 = atoi( ps->values[PR_K_COLOR2] );
	const char *col1 = c1 >= 0 && c1 < (int)ARRAY_LEN( colors ) ? colors[c1] : ps->values[PR_K_COLOR1];
	const char *col2 = c2 >= 0 && c2 < (int)ARRAY_LEN( colors ) ? colors[c2] : ps->values[PR_K_COLOR2];

	if ( !s1[0] || !Q_stricmp( s1, "none" ) )
		return "no saber";
	if ( !s2[0] || !Q_stricmp( s2, "none" ) )
		return va( "%s (%s)", s1, col1 );
	return va( "%s (%s), %s (%s)", s1, col1, s2, col2 );
}

// a preset matches what's searched: its name (colours left out), its model and skin, its sabers
static qboolean PR_Matches( const prPreset_t *ps ) {
	char name[PR_VALUE_LEN];

	if ( pr.favOnly && !ps->favorite )
		return qfalse;
	if ( ( !pr.allChars || pr.picking ) && CL_Characters_ActiveId() && ps->character != CL_Characters_ActiveId() )
		return qfalse;
	if ( !pr.search[0] )
		return qtrue;
	Q_strncpyz( name, ps->values[PR_K_NAME], sizeof( name ) );
	Q_StripColor( name );
	return (qboolean)( Q_stristr( name, pr.search ) || Q_stristr( ps->label, pr.search ) || Q_stristr( ps->values[PR_K_MODEL], pr.search )
		|| Q_stristr( ps->values[PR_K_SABER1], pr.search ) || Q_stristr( ps->values[PR_K_SABER2], pr.search ) );
}

static void PR_FieldStyle( wgStyle_t *style ) {
	style->font = pr.font;
	style->scale = 0.65f;
	style->lineH = 12.0f;
	style->padX = 3.0f;
	style->padY = 1.0f;
	style->fill = prCardHover;
	style->border = prBorder;
	style->text = prWhite;
	style->dim = prDim;
}

// the name being typed kept
static void PR_LabelDone( void ) {
	if ( pr.labelEdit < 0 )
		return;
	if ( pr.labelEdit < prNumPresets ) {
		PR_Save();
		if ( prPresets[pr.labelEdit].label[0] )
			PR_Message( va( "Named it %s", prPresets[pr.labelEdit].label ) );
	}
	pr.labelEdit = -1;
}

static void PR_DrawCard( int i, float x, float y ) {
	const prPreset_t *ps = &prPresets[i];
	const char *slash = strchr( ps->values[PR_K_MODEL], '/' );
	const qboolean hover = PR_InRect( x, y, PR_CARD_W, PR_CARD_H );
	const float bottom = y + PR_CARD_H;
	const char *looks[PR_CARD_LOOKS], *lookNames[PR_CARD_LOOKS];
	const int numLooks = pr.picking || !ps->id[0] ? 0 : CL_Outfit_CardLooks( CL_Outfit_Card( ps->id ), looks, lookNames, PR_CARD_LOOKS );
	qboolean favorite = ps->favorite;
	char model[MAX_QPATH];

	PR_Box( x, y, PR_CARD_W, PR_CARD_H, hover ? prCardHover : prCard );
	// a favorite's star, clicked on and off, for every look on the card
	for ( int k = 0; k < numLooks; k++ )
		favorite = (qboolean)( favorite || prPresets[CL_Presets_Find( looks[k] )].favorite );
	if ( PR_Clicked( x + PR_CARD_W - 18, y + 2, 16, 16 ) ) {
		favorite = (qboolean)!favorite;
		prPresets[i].favorite = favorite;
		for ( int k = 0; k < numLooks; k++ )
			prPresets[CL_Presets_Find( looks[k] )].favorite = favorite;
		PR_Save();
		PR_Message( favorite ? va( "%s" S_COLOR_WHITE " is a favorite", ps->values[PR_K_NAME] ) : va( "%s" S_COLOR_WHITE " isn't a favorite now", ps->values[PR_K_NAME] ) );
	}
	PR_Text( x + PR_CARD_W - 16, y + 2, 14, "*", favorite ? prAccent : PR_InRect( x + PR_CARD_W - 18, y + 2, 16, 16 ) ? prWhite : prBorder, 1.1f, qtrue );
	// its own name over the character, else the name it gives, in its colours
	if ( ps->label[0] )
		PR_Text( x + 16, y + 4, PR_CARD_W - 32, ps->label, prAccent, 0.9f, qtrue );
	else
		PR_ColorText( x + 16, y + 4, PR_CARD_W - 32, ps->values[PR_K_NAME], 0.9f, qtrue );

	PR_BuildView( &prViews[i], ps->values[PR_K_MODEL], ps->values[PR_K_SABER1], ps->values[PR_K_SABER2] );
	// the character played's: what its holster wears with this preset, on it
	{
		const qboolean played = (qboolean)( ps->character && ps->character == CL_Characters_ActiveId() && ps->id[0] );

		if ( prViews[i].g2 )
			PR_RenderView( &prViews[i], ps->values[PR_K_RED], ps->values[PR_K_GREEN], ps->values[PR_K_BLUE], x + 2, y + 20, PR_CARD_W - 4, PR_CARD_VIEW_H,
				hover ? sinf( cls.realtime * 0.002f ) * 35.0f : 20.0f, NULL, NULL, NULL, played ? CL_Holster_DrawForPreset : NULL, (void *)ps->id );
		if ( played && CL_Holster_CountForPreset( ps->id ) )
			PR_Text( x + 4, y + 20, PR_CARD_W - 8, va( "holster: %i", CL_Holster_CountForPreset( ps->id ) ), prDim, 0.6f, qfalse );
	}
	if ( !prViews[i].g2 )
		PR_Text( x + 4, y + 20 + PR_CARD_VIEW_H * 0.5f - 6, PR_CARD_W - 8, prViews[i].error ? prViews[i].error : "", prDim, PR_TEXT_SCALE, qtrue );

	// the skin and the sabers under it, its own name typed under them
	Q_strncpyz( model, ps->values[PR_K_MODEL], sizeof( model ) );
	if ( slash )
		model[slash - ps->values[PR_K_MODEL]] = '\0';
	if ( ps->label[0] )
		PR_ColorText( x + 4, y + 21 + PR_CARD_VIEW_H, PR_CARD_W - 8, ps->values[PR_K_NAME], 0.65f, qtrue );
	PR_Text( x + 4, y + ( ps->label[0] ? 31 : 23 ) + PR_CARD_VIEW_H, PR_CARD_W - 8, va( "%s, skin %s", model, slash && slash[1] ? slash + 1 : "default" ),
		prWhite, 0.65f, qtrue );
	PR_Text( x + 4, y + ( ps->label[0] ? 41 : 34 ) + PR_CARD_VIEW_H, PR_CARD_W - 8, PR_SaberText( ps ), prDim, 0.65f, qtrue );
	// its own name, typed in place: a click on it, Enter or a click elsewhere keeps it
	{
		const float fh = 13.0f, fy = bottom - PR_CTRL_H - 3 - 4 - fh;	// over the buttons, a gap between
		const qboolean editing = (qboolean)( pr.labelEdit == i );
		wgStyle_t style;

		PR_FieldStyle( &style );
		PR_Box( x + 4, fy, PR_CARD_W - 8, fh, editing ? prCardHover : prPanelLight );
		WG_Field( &style, x + 4, fy, PR_CARD_W - 8, fh, prPresets[i].label, editing, "name it, to tell it apart", pr.cursorX, pr.cursorY );
		if ( PR_Clicked( x + 4, fy, PR_CARD_W - 8, fh ) ) {
			if ( !editing ) {
				PR_LabelDone();
				WG_EditReset();
				pr.labelEdit = i;
				pr.typing = qfalse;
			}
			WG_FieldClick( prPresets[i].label, pr.clickX, pr.clickY );
		}
	}

	// picked for an outfit's look
	if ( pr.picking ) {
		PR_Text( x + 4, bottom - PR_CTRL_H - 1, PR_CARD_W - 8, "click to pick it", prAccent, 0.7f, qtrue );
		if ( PR_Clicked( x, y, PR_CARD_W, PR_CARD_H ) ) {
			const qboolean back = pr.linkBack;

			CL_Outfit_SetLook( pr.pickOutfit, pr.pickLook, ps->id );
			PR_ShowOutfits( pr.pickOutfit );
			pr.linkBack = back;
		}
		return;
	}
	// linked to its others: with the hood up, without the cloak... A click on one's name turns the card to it
	for ( int k = 0; k < numLooks; k++ ) {
		const int column = k / 8, rows = Q_min( 8, numLooks - column * 8 );
		const float lw = numLooks > 8 ? PR_CARD_W * 0.5f - 4 : 60.0f, lx = x + 4 + column * lw, ly = y + 20 + PR_CARD_VIEW_H - 9 - ( rows - 1 - k % 8 ) * 10;
		const qboolean shown = (qboolean)!strcmp( looks[k], ps->id );

		PR_Text( lx, ly, lw, lookNames[k], shown ? prAccent : PR_InRect( lx, ly, lw, 10 ) ? prWhite : prDim, 0.65f, qfalse );
		if ( numLooks > 1 && PR_Clicked( lx, ly, lw, 10 ) ) {
			PR_LabelDone();
			Q_strncpyz( pr.looking, looks[k], sizeof( pr.looking ) );
			return;
		}
	}
	if ( !CL_Characters_ActiveId() || ps->character == CL_Characters_ActiveId() ) {
		int outfit, look;
		const qboolean linked = CL_Outfit_Linked( ps->id, &outfit, &look );

		if ( PR_Button( x + 51, bottom - PR_CTRL_H - 3, 44, linked ? "Linked" : "Link", linked ? prAccentFill : prPanelLight ) ) {
			char id[sizeof( ps->id )];

			Q_strncpyz( id, ps->id, sizeof( id ) );
			PR_LabelDone();
			PR_Link( id );
			return;
		}
	}
	// keeping it up to date, or out
	if ( PR_Button( x + 4, bottom - PR_CTRL_H - 3, 44, "Update", prPanelLight ) ) {
		const qboolean favorite = prPresets[i].favorite;
		const int character = prPresets[i].character;
		char id[sizeof( prPresets[i].id )];

		Q_strncpyz( id, prPresets[i].id, sizeof( id ) );
		PR_FromCurrent( &prPresets[i] );
		prPresets[i].favorite = favorite;
		prPresets[i].character = character;
		if ( id[0] )
			Q_strncpyz( prPresets[i].id, id, sizeof( prPresets[i].id ) );	// the same preset, its holster stays
		PR_Save();
		PR_Message( va( "Updated %s" S_COLOR_WHITE " to who you are now", prPresets[i].values[PR_K_NAME] ) );
		return;
	}
	{
		const qboolean armed = (qboolean)( pr.confirm == i && cls.realtime - pr.confirmTime < PR_CONFIRM_MS );

		if ( PR_Button( x + PR_CARD_W - 48, bottom - PR_CTRL_H - 3, 44, armed ? "Sure?" : "Delete", armed ? prDanger : prPanelLight ) ) {
			if ( armed ) {
				char name[PR_VALUE_LEN];

				Q_strncpyz( name, ps->values[PR_K_NAME], sizeof( name ) );
				pr.confirm = -1;
				PR_Delete( i );
				PR_Message( va( "Deleted %s", name ) );
			} else {
				pr.confirm = i;
				pr.confirmTime = cls.realtime;
			}
			return;
		}
	}
	// anywhere else on it: become it
	if ( PR_Clicked( x, y, PR_CARD_W, PR_CARD_H ) ) {
		PR_Apply( i );
		PR_Close();
	}
}

// a card of a model or a skin: its character, its name, and below it what it is
static void PR_DrawViewCard( int slot, float x, float y, const char *value, const char *title, const char *under, qboolean current ) {
	const qboolean hover = PR_InRect( x, y, PR_CARD_W, PR_CARD_H );
	prView_t *v = &prSlotViews[slot];

	PR_Box( x, y, PR_CARD_W, PR_CARD_H, hover ? prCardHover : prCard );
	if ( current ) {
		PR_Fill( x, y, PR_CARD_W, 2, prAccent );
		PR_Fill( x, y + PR_CARD_H - 2, PR_CARD_W, 2, prAccent );
	}
	PR_Text( x + 4, y + 4, PR_CARD_W - 8, title, current ? prAccent : prWhite, 0.9f, qtrue );
	PR_BuildView( v, value, "", "" );
	if ( v->g2 )
		PR_RenderView( v, Cvar_VariableString( "char_color_red" ), Cvar_VariableString( "char_color_green" ), Cvar_VariableString( "char_color_blue" ),
			x + 2, y + 20, PR_CARD_W - 4, PR_VIEW_H, hover ? sinf( cls.realtime * 0.002f ) * 35.0f : 20.0f );
	else
		PR_Text( x + 4, y + 20 + PR_VIEW_H * 0.5f - 6, PR_CARD_W - 8, v->error ? v->error : "", prDim, PR_TEXT_SCALE, qtrue );
	PR_Text( x + 4, y + 22 + PR_VIEW_H, PR_CARD_W - 8, under, prDim, 0.7f, qtrue );
}

// a part's name in its list (ctx: the list)
static const char *PR_PartName( int i, void *ctx ) {
	return ( (const char (*)[MAX_QPATH])ctx )[i];
}

// the parts card: a head, a torso and legs, each stepped through or picked from a list, worn
// together when clicked
static void PR_DrawPartsCard( int slot, float x, float y ) {
	void *lists[3] = { prHeads, prTorsos, prLowers };
	const int counts[3] = { prNumHeads, prNumTorsos, prNumLowers };
	int *picks[3] = { &pr.head, &pr.torso, &pr.lower };
	const qboolean underList = WG_PopupHover( pr.cursorX, pr.cursorY );
	char value[MAX_QPATH];
	wgStyle_t style;
	wgMouse_t m;

	Q_strncpyz( value, PR_PartsValue(), sizeof( value ) );
	PR_DrawViewCard( slot, x, y, value, "Put together", "", (qboolean)!Q_stricmp( Cvar_VariableString( "model" ), value ) );
	style.font = pr.font;
	style.scale = 0.7f;
	style.lineH = 12.0f;
	style.padX = 3.0f;
	style.padY = 2.0f;
	style.fill = prPanelLight;
	style.border = prBorder;
	style.text = prWhite;
	style.dim = prDim;
	m.cursorX = underList ? -1.0f : pr.cursorX;
	m.cursorY = underList ? -1.0f : pr.cursorY;
	m.click = &pr.click;
	m.clickX = pr.clickX;
	m.clickY = pr.clickY;
	m.wheel = underList ? NULL : &pr.wheel;
	for ( int k = 0; k < 3; k++ ) {
		const float ry = y + 22 + PR_VIEW_H + k * ( PR_CTRL_H + 1 );

		if ( counts[k] > 0 )
			WG_Choice( &style, &m, x + 4, ry, PR_CARD_W - 8, PR_CTRL_H, picks[k], counts[k], PR_PartName, lists[k], qtrue );
	}
	if ( PR_Clicked( x, y, PR_CARD_W, PR_CARD_H ) )
		PR_SetModel( PR_PartsValue() );
}

// what the page shows: the presets, or a model's skins (the parts card first), as filtered; how many
static int PR_BuildShown( void ) {
	pr.numShown = 0;
	if ( pr.mode == PR_MODE_PRESETS ) {
		static byte cards[PR_MAX];		// whether each has one
		const int looking = CL_Presets_Find( pr.looking );

		memset( cards, 0, sizeof( cards ) );
		// the linked ones on their base's card, which shows when one of them does; each its own to pick from
		for ( int i = 0; i < prNumPresets; i++ ) {
			const int card = pr.picking ? i : CL_Presets_Find( CL_Outfit_Card( prPresets[i].id ) );

			if ( PR_Matches( &prPresets[i] ) )
				cards[card >= 0 ? card : i] = 1;
		}
		for ( int i = 0; i < prNumPresets; i++ ) {
			if ( cards[i] )
				pr.shown[pr.numShown++] = !pr.picking && looking >= 0 && !strcmp( CL_Outfit_Card( pr.looking ), prPresets[i].id ) ? looking : i;
		}
	} else if ( pr.mode == PR_MODE_SKINS ) {
		if ( PR_HasParts() && ( !pr.search[0] || Q_stristr( "put together parts head torso lower", pr.search ) ) )
			pr.shown[pr.numShown++] = -1;
		for ( int i = 0; i < prNumSkins; i++ ) {
			if ( !pr.search[0] || Q_stristr( prSkins[i], pr.search ) )
				pr.shown[pr.numShown++] = i;
		}
	} else if ( pr.mode == PR_MODE_OUTFITS ) {
		// a page an outfit, a column a look, its mask under it; -1 one that can't be
		static const int own[PR_COLS] = { 0, OF_CLOAK, OF_HOOD, OF_CLOAK | OF_HOOD }, part[PR_COLS] = { 0, OF_CLOAK, OF_CLOAK | OF_HOOD, OF_HOOD };

		for ( int i = 0; i < CL_Outfit_Count() && pr.numShown + OF_LOOKS <= (int)ARRAY_LEN( pr.shown ); i++ ) {
			for ( int k = 0; k < OF_LOOKS && CL_Outfit_Mine( i ); k++ ) {
				const int look = ( CL_Outfit_Possible( i, OF_HOOD ) ? own : part )[k % PR_COLS] | ( k >= PR_COLS ? OF_MASK : 0 );

				pr.shown[pr.numShown++] = CL_Outfit_Possible( i, look ) ? i * OF_LOOKS + look : -1;
			}
		}
	}
	return pr.numShown;
}

// a look of an outfit: its preset, picked, made from what's worn, or taken out
static void PR_DrawLook( int index, float x, float y ) {
	const int outfit = index / OF_LOOKS, look = index % OF_LOOKS;
	const int i = CL_Presets_Find( CL_Outfit_Look( outfit, look ) );
	const qboolean hover = PR_InRect( x, y, PR_CARD_W, PR_CARD_H ), current = (qboolean)( CL_Outfit_WornLook( outfit ) == look );
	const float by = y + PR_CARD_H - PR_CTRL_H - 4, bw = ( PR_CARD_W - 16 ) / 3;

	PR_Box( x, y, PR_CARD_W, PR_CARD_H, ( i >= 0 || pr.placing[0] ) && hover ? prCardHover : prCard );
	if ( current ) {
		PR_Fill( x, y, PR_CARD_W, 2, prAccent );
		PR_Fill( x, y + PR_CARD_H - 2, PR_CARD_W, 2, prAccent );
	}
	PR_Text( x + 4, y + 3, PR_CARD_W - 8, CL_Outfit_LookName( outfit, look ), current ? prAccent : i >= 0 ? prWhite : prDim, 0.9f, qtrue );
	PR_Text( x + 4, y + 16, PR_CARD_W - 8, CL_Outfit_LookHow( outfit, look ), prDim, 0.65f, qtrue );
	if ( i >= 0 ) {
		const prPreset_t *ps = &prPresets[i];
		const qboolean played = (qboolean)( ps->character && ps->character == CL_Characters_ActiveId() );

		PR_BuildView( &prViews[i], ps->values[PR_K_MODEL], ps->values[PR_K_SABER1], ps->values[PR_K_SABER2] );
		if ( prViews[i].g2 )
			PR_RenderView( &prViews[i], ps->values[PR_K_RED], ps->values[PR_K_GREEN], ps->values[PR_K_BLUE], x + 2, y + 27, PR_CARD_W - 4, PR_VIEW_H - 7,
				hover ? sinf( cls.realtime * 0.002f ) * 35.0f : 20.0f, NULL, NULL, NULL, played ? CL_Holster_DrawForPreset : NULL, (void *)ps->id );
		else
			PR_Text( x + 4, y + 20 + PR_VIEW_H * 0.5f - 6, PR_CARD_W - 8, prViews[i].error ? prViews[i].error : "", prDim, PR_TEXT_SCALE, qtrue );
		PR_ColorText( x + 4, y + 22 + PR_VIEW_H, PR_CARD_W - 8, CL_Presets_Title( i ), 0.7f, qtrue );
		PR_Text( x + 4, y + 33 + PR_VIEW_H, PR_CARD_W - 8, ps->values[PR_K_MODEL], prDim, 0.65f, qtrue );
	} else {
		PR_Text( x + 4, y + 20 + PR_VIEW_H * 0.5f - 6, PR_CARD_W - 8, "not set", prDim, PR_TEXT_SCALE, qtrue );
	}
	// a preset waiting for its place
	if ( pr.placing[0] ) {
		PR_Text( x + 4, by + 2, PR_CARD_W - 8, i >= 0 ? "click to put it here instead" : "click if it looks like this", prAccent, 0.7f, qtrue );
		if ( PR_Clicked( x, y, PR_CARD_W, PR_CARD_H ) ) {
			CL_Outfit_SetLook( outfit, look, pr.placing );
			PR_Message( va( S_COLOR_GREEN "Linked as: %s", CL_Outfit_LookName( outfit, look ) ) );
			pr.placing[0] = '\0';
		}
		return;
	}
	if ( PR_Button( x + 4, by, bw, "Pick", prPanelLight ) ) {
		const qboolean back = pr.linkBack;

		PR_Open( PR_MODE_PRESETS );
		pr.linkBack = back;
		pr.page = 0;
		pr.favOnly = qfalse;
		pr.picking = qtrue;
		pr.pickOutfit = outfit;
		pr.pickLook = look;
		return;
	}
	if ( PR_Button( x + 8 + bw, by, bw, "As worn", prPanelLight ) )
		CL_Outfit_SetLook( outfit, look, PR_SaveWorn() );
	else if ( i >= 0 && PR_Button( x + 12 + bw * 2, by, bw, "Clear", prPanelLight ) )
		CL_Outfit_SetLook( outfit, look, "" );
	else if ( i >= 0 && PR_Clicked( x, y, PR_CARD_W, PR_CARD_H ) )
		PR_Apply( i );
}

static void PR_DrawSlot( int slot, int index, float x, float y ) {
	if ( pr.mode == PR_MODE_OUTFITS ) {
		if ( index >= 0 )
			PR_DrawLook( index, x, y );
		return;
	}
	if ( pr.mode == PR_MODE_PRESETS ) {
		PR_DrawCard( index, x, y );
		return;
	}
	if ( pr.mode == PR_MODE_SKINS ) {
		char value[MAX_QPATH];
		qboolean current;

		if ( index < 0 ) {
			PR_DrawPartsCard( slot, x, y );
			return;
		}
		Com_sprintf( value, sizeof( value ), "%s/%s", pr.skinModel, prSkins[index] );
		current = (qboolean)( !Q_stricmp( Cvar_VariableString( "model" ), value )
			|| ( !Q_stricmp( prSkins[index], "default" ) && !Q_stricmp( Cvar_VariableString( "model" ), pr.skinModel ) ) );
		PR_DrawViewCard( slot, x, y, value, prSkins[index], current ? "worn now" : "click to wear it", current );
		if ( PR_Clicked( x, y, PR_CARD_W, PR_CARD_H ) )
			PR_SetModel( !Q_stricmp( prSkins[index], "default" ) ? pr.skinModel : value );
	}
}

void CL_Presets_Draw( void ) {
	const int perPage = PR_COLS * PR_ROWS;
	wgStyle_t style;
	int pages;

	if ( !pr.open )
		return;
	// the parts' open list: a click on it is its own, one elsewhere closes it
	{
		wgMouse_t m;

		m.cursorX = pr.cursorX;
		m.cursorY = pr.cursorY;
		m.click = &pr.click;
		m.clickX = pr.clickX;
		m.clickY = pr.clickY;
		m.wheel = &pr.wheel;
		WG_PopupBegin( &m );
		if ( WG_PopupTyping() )
			pr.typing = qfalse;
	}
	PR_Fill( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, prPanel );

	// the tabs: presets, and in them the outfits; the skins of a model
	if ( PR_Button( 16, 12, 70, pr.mode == PR_MODE_OUTFITS ? "< Presets" : "Presets", pr.mode != PR_MODE_SKINS ? prAccentFill : prPanelLight )
		&& ( pr.mode != PR_MODE_PRESETS || pr.picking ) ) {
		CL_Outfit_Tidy();
		PR_Open( PR_MODE_PRESETS );
	}
	if ( PR_Button( 90, 12, 120, pr.mode == PR_MODE_SKINS ? va( "Skins: %s", pr.skinModel ) : "Skins", pr.mode == PR_MODE_SKINS ? prAccentFill : prPanelLight )
		&& pr.mode != PR_MODE_SKINS ) {
		pr.picking = qfalse;
		PR_ShowSkins( pr.skinModel[0] ? pr.skinModel : PR_CurrentModel() );
	}
	if ( PR_Button( SCREEN_WIDTH - 16 - 60, 12, 60, "Close", prPanelLight ) ) {
		PR_Close();
		return;
	}
	if ( pr.mode == PR_MODE_PRESETS && PR_Button( SCREEN_WIDTH - 16 - 60 - 6 - 130, 12, 130, "Save who I am now", prPanelLight ) )
		PR_SaveCurrent();

	// the search, and the favorites only
	style.font = pr.font;
	style.scale = PR_TEXT_SCALE;
	style.lineH = 13.0f;
	style.padX = 4.0f;
	style.padY = 2.0f;
	style.fill = prCardHover;
	style.border = prBorder;
	style.text = prWhite;
	style.dim = prDim;
	if ( pr.mode != PR_MODE_OUTFITS ) {
		PR_Box( 16, 34, 200, PR_CTRL_H, pr.typing ? prCardHover : prPanelLight );
		WG_Field( &style, 16, 34, 200, PR_CTRL_H, pr.search, pr.typing, pr.mode == PR_MODE_PRESETS ? "search names, models, sabers" : "search", pr.cursorX, pr.cursorY );
		if ( PR_Clicked( 16, 34, 200, WG_FieldHeight( &style, 200, PR_CTRL_H, pr.search, pr.typing ) ) ) {
			if ( !pr.typing )
				WG_EditReset();
			PR_LabelDone();
			pr.typing = qtrue;
			WG_FieldClick( pr.search, pr.clickX, pr.clickY );
		}
		if ( pr.search[0] && PR_Button( 220, 34, 18, "x", prPanelLight ) ) {
			pr.search[0] = '\0';
			pr.page = 0;
		}
	}
	if ( pr.picking ) {
		PR_Text( 244, 36, SCREEN_WIDTH - 260, va( "Click the preset for: %s (Esc goes back)", CL_Outfit_LookName( pr.pickOutfit, pr.pickLook ) ), prAccent, PR_TEXT_SCALE, qfalse );
	} else if ( pr.mode == PR_MODE_PRESETS ) {
		int favorites = 0;

		// the linked ones once
		for ( int i = 0; i < prNumPresets; i++ ) {
			qboolean first = prPresets[i].favorite;

			for ( int k = 0; k < i && first; k++ )
				first = (qboolean)( !prPresets[k].favorite || !prPresets[i].id[0] || strcmp( CL_Outfit_Card( prPresets[k].id ), CL_Outfit_Card( prPresets[i].id ) ) );
			favorites += first ? 1 : 0;
		}
		if ( PR_Button( 244, 34, 100, va( "Favorites (%i)", favorites ), pr.favOnly ? prAccentFill : prPanelLight ) ) {
			pr.favOnly = (qboolean)!pr.favOnly;
			pr.page = 0;
		}
		// a character played (/characters): its own presets, or everyone's
		if ( CL_Characters_ActiveId() ) {
			if ( PR_Button( 348, 34, 110, pr.allChars ? "All characters" : "This character", pr.allChars ? prPanelLight : prAccentFill ) ) {
				pr.allChars = (qboolean)!pr.allChars;
				pr.page = 0;
			}
		}
		PR_Text( CL_Characters_ActiveId() ? 466 : 352, 36, SCREEN_WIDTH - ( CL_Characters_ActiveId() ? 482 : 368 ), "Click a character to become it; * makes it a favorite", prDim, PR_TEXT_SCALE, qfalse );
	} else if ( pr.mode == PR_MODE_OUTFITS ) {
		const int count = PR_BuildShown() / OF_LOOKS;
		const int o = count ? pr.shown[Com_Clampi( 0, count - 1, pr.page ) * OF_LOOKS] / OF_LOOKS : -1;
		const qboolean armed = (qboolean)( pr.confirm == o && cls.realtime - pr.confirmTime < PR_CONFIRM_MS );

		if ( pr.placing[0] ) {
			PR_Text( 222, 15, SCREEN_WIDTH - 222 - 82, va( "How does %s" S_COLOR_WHITE " look? Click its place", CL_Presets_Title( CL_Presets_Find( pr.placing ) ) ), prAccent, PR_TEXT_SCALE, qfalse );
		} else if ( count ) {
			PR_Text( 222, 15, SCREEN_WIDTH - 222 - 82, "Presets linked together. Click one to wear it", prDim, PR_TEXT_SCALE, qfalse );
		}
		if ( PR_Button( 16, 34, 66, "New outfit", prPanelLight ) ) {
			char placing[sizeof( pr.placing )];
			int made;

			CL_Outfit_Tidy();
			made = CL_Outfit_New();
			Q_strncpyz( placing, pr.placing, sizeof( placing ) );
			if ( made >= 0 ) {
				PR_ShowOutfits( made );
				Q_strncpyz( pr.placing, placing, sizeof( pr.placing ) );
			} else {
				PR_Message( S_COLOR_YELLOW "That's as many outfits as there can be" );
			}
		} else if ( count ) {
			if ( PR_Button( 86, 34, 48, armed ? "Sure?" : "Delete", armed ? prDanger : prPanelLight ) ) {
				if ( armed ) {
					CL_Outfit_Delete( o );
					pr.confirm = -1;
				} else {
					pr.confirm = o;
					pr.confirmTime = cls.realtime;
				}
			}
			if ( PR_Button( 142, 34, 104, CL_Outfit_Kind( o, qfalse ), prPanelLight ) )
				CL_Outfit_NextKind( o, qfalse );
			if ( PR_Button( 250, 34, 134, va( "Hood: %s", CL_Outfit_With( o, qfalse ) ), prPanelLight ) )
				CL_Outfit_NextWith( o, qfalse );
			if ( PR_Button( 392, 34, 80, CL_Outfit_Kind( o, qtrue ), prPanelLight ) )
				CL_Outfit_NextKind( o, qtrue );
			if ( PR_Button( 476, 34, 148, va( "%s: %s", CL_Outfit_Kind( o, qtrue ), CL_Outfit_With( o, qtrue ) ), prPanelLight ) )
				CL_Outfit_NextWith( o, qtrue );
			PR_Text( 16, 50, SCREEN_WIDTH - 32, CL_Outfit_Help( o ), prDim, 0.65f, qfalse );
		}
	} else if ( pr.mode == PR_MODE_SKINS ) {
		PR_Text( 244, 36, SCREEN_WIDTH - 260, PR_HasParts() ? va( "%i skins and parts to put together: click one to wear it", prNumSkins )
			: va( "%i skins: click one to wear it", prNumSkins ), prDim, PR_TEXT_SCALE, qfalse );
	}

	const int mode = pr.mode;
	PR_BuildShown();
	pages = PR_Pages();
	pr.page = Com_Clampi( 0, pages - 1, pr.page );
	if ( !pr.numShown ) {
		const char *none = pr.search[0] || pr.favOnly ? "None match"
			: pr.mode == PR_MODE_OUTFITS ? "Nothing linked yet: New outfit starts one"
			: pr.mode == PR_MODE_PRESETS && !pr.allChars && CL_Characters_ActiveId() && prNumPresets
			? "None for this character yet: Save who I am now, or All characters" : pr.mode == PR_MODE_PRESETS
			? "No presets yet: Save who I am now keeps your name, model, skin and sabers as one" : "This model has no skins here";

		PR_Text( 16, 200, SCREEN_WIDTH - 32, none, prDim, 1.0f, qtrue );
	}
	for ( int slot = 0; slot < perPage; slot++ ) {
		const int n = pr.page * perPage + slot;

		if ( n >= pr.numShown )
			break;
		PR_DrawSlot( slot, pr.shown[n], PR_GRID_X + ( slot % PR_COLS ) * ( PR_CARD_W + PR_CARD_GAP ), PR_GRID_Y + ( slot / PR_COLS ) * ( PR_CARD_H + PR_CARD_GAP ) );
		if ( !pr.open )
			return;
		// the list changed under it
		if ( prViewsDue || ( pr.mode == PR_MODE_PRESETS && pr.numShown != PR_BuildShown() ) || pr.mode != mode )
			break;
	}
	// the pages: first, back, where, on, last
	if ( pages > 1 ) {
		const float y = PR_GRID_Y + PR_ROWS * ( PR_CARD_H + PR_CARD_GAP ) + 2, cx = SCREEN_WIDTH * 0.5f;

		if ( PR_Button( cx - 150, y, 36, "<<", pr.page > 0 ? prPanelLight : prCard ) )
			pr.page = 0;
		if ( PR_Button( cx - 110, y, 50, "<", pr.page > 0 ? prPanelLight : prCard ) )
			pr.page = Q_max( 0, pr.page - 1 );
		PR_Text( cx - 55, y + 2, 110, pr.mode == PR_MODE_OUTFITS ? va( "outfit %i of %i", pr.page + 1, pages ) : va( "page %i of %i  (%i)", pr.page + 1, pages, pr.numShown ), prDim, PR_TEXT_SCALE, qtrue );
		if ( PR_Button( cx + 60, y, 50, ">", pr.page < pages - 1 ? prPanelLight : prCard ) )
			pr.page = Q_min( pages - 1, pr.page + 1 );
		if ( PR_Button( cx + 114, y, 36, ">>", pr.page < pages - 1 ? prPanelLight : prCard ) )
			pr.page = pages - 1;
	}
	if ( pr.message[0] && cls.realtime - pr.messageTime < PR_MESSAGE_MS )
		PR_ColorText( 16, 458, SCREEN_WIDTH - 32, pr.message, PR_TEXT_SCALE, qfalse );
	// a click anywhere else leaves the search, and the name typed
	if ( pr.click ) {
		pr.typing = qfalse;
		PR_LabelDone();
	}
	pr.click = qfalse;
	pr.wheel = 0;
	WG_DrawOverlay();
	re->SetColor( NULL );
	re->DrawStretchPic( pr.cursorX, pr.cursorY, 32, 32, 0, 0, 1, 1, cls.cursorShader );
}
