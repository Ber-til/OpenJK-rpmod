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

// cl_loadpk3.cpp -- pk3s put in the game's folders, or changed there, while it runs, used without starting it again
//
//   loadpk3 [name]   loads the new pk3s in the game's folders (base and the mod's), or only that one, in front of
//                    every other; those changed since are read again, where they were in the order
//
// The file system knows every file the game asked for and what it found (FS_AddedPaksChanged), so whatever kind
// of file is in them, each is one of:
//   - never asked for: nothing to do, it's there when it is. But the .shader files are read, and files the game
//     reads by the folder (sabers, vehicles, texts) are as good as missing
//   - a sound: let go of, loaded again the next time it plays. Music starts again
//   - looked for in vain, and the cgame can be asked to look again: a player's model (their info given it with
//     another model, then their own, with cg_deferPlayers off for it so it doesn't wait), the map's models and
//     sounds (CS_MODELS, CS_SOUNDS: their configstring again)
//   - anything else the game has already, or did without: the renderer, the cgame and the ui start again
//     (vid_restart), a few seconds. The one thing that takes a pause, so it's only done when loadpk3 is typed or
//     off a server; else it waits
//   - the map being played: it stays as it is until it's loaded again, and so does the rest until then: a map's
//     new surfaces wouldn't fit what the server plays
//
// The renderer also forgets the models, skins and shaders it couldn't find, and the sound system its missing
// sounds: asked for again, they're looked for in the new pk3s. A cgame that doesn't put the animation on a
// player's new model leaves it in its bind pose until it changes: CL_LoadPk3_Attached gives it.
//
// Not on a pure server: it only lets the client use the pk3s it lists.

#include "client.h"
#include "cl_assets.h"
#include <string>
#include <vector>

#define LP_MAX_PAKS			64
#define LP_MAX_SHADER_FILES	256
#define LP_PLACEHOLDER		"kyle/default"
#define LP_PLACEHOLDER_ALT	"jan/default"	// for a player whose own is kyle
#define LP_DEFER_MS			3000		// cg_deferPlayers is put back this long after

// what the renderer, the cgame and the ui have to start again for
static struct {
	int		count;
	char	first[MAX_QPATH];
	char	map[MAX_QPATH];		// not while this one's played
	int		mapStart;			// cl.serverId then: another once it's loaded again
} lpAnew;

// what the pk3s just loaded change (LP_Changed)
static struct {
	std::vector<std::string>	*shaders;	// new .shader files
	std::string					*first;
	int							anew;
	qboolean					music, strings, map;
	char						current[MAX_QPATH];		// maps/x, "" without one
} lpNow;

static struct {
	qboolean	deferSaved;
	char		defer[MAX_CVAR_VALUE_STRING];
	int			deferUntil;

	// the players loaded again, whose new model is given their animation
	qboolean	reanim[MAX_CLIENTS];
	qboolean	reanimPending;
	int			reanimCmd;		// the cgame's number for the reload's last command
} lp;

// the players whose model is in the new pk3s: the cgame loads them again
static int LP_ReloadPlayers( void ) {
	static char info[MAX_CLIENTS][MAX_INFO_STRING];
	qboolean reload[MAX_CLIENTS];
	int count = 0;

	for ( int c = 0; c < MAX_CLIENTS; c++ ) {
		const int ofs = cl.gameState.stringOffsets[CS_PLAYERS + c];
		char model[MAX_QPATH], *slash;

		reload[c] = qfalse;
		if ( !ofs || !cl.gameState.stringData[ofs] )
			continue;
		Q_strncpyz( info[c], cl.gameState.stringData + ofs, sizeof( info[c] ) );
		Q_strncpyz( model, Info_ValueForKey( info[c], "model" ), sizeof( model ) );
		if ( ( slash = strchr( model, '/' ) ) != NULL )
			*slash = '\0';
		if ( !model[0] || !FS_AddedPaksHave( va( "models/players/%s/", model ) ) )
			continue;
		reload[c] = qtrue;
		count++;
	}
	if ( !count )
		return 0;

	// loaded at once, not when the scoreboard next shows
	if ( !lp.deferSaved && Cvar_Flags( "cg_deferPlayers" ) != CVAR_NONEXISTENT ) {
		Q_strncpyz( lp.defer, Cvar_VariableString( "cg_deferPlayers" ), sizeof( lp.defer ) );
		lp.deferSaved = qtrue;
	}
	if ( lp.deferSaved ) {
		Cvar_Set( "cg_deferPlayers", "0" );
		lp.deferUntil = cls.realtime + LP_DEFER_MS;
	}

	// all of them on another model first: one still on the old would be copied, not loaded
	for ( int c = 0; c < MAX_CLIENTS; c++ ) {
		char other[MAX_INFO_STRING];

		if ( !reload[c] )
			continue;
		// a \ at its start, or the key put in front runs into the first one
		Com_sprintf( other, sizeof( other ), "%s%s", info[c][0] == '\\' ? "" : "\\", info[c] );
		Info_SetValueForKey( other, "model", Q_stricmpn( Info_ValueForKey( info[c], "model" ), "kyle", 4 ) ? LP_PLACEHOLDER : LP_PLACEHOLDER_ALT );
		CL_QueueCgameCommand( va( "cs %i \"%s\"", CS_PLAYERS + c, other ) );
	}
	for ( int c = 0; c < MAX_CLIENTS; c++ ) {
		if ( !reload[c] )
			continue;
		lp.reanimCmd = CL_QueueCgameCommand( va( "cs %i \"%s\"", CS_PLAYERS + c, info[c] ) );
		lp.reanim[c] = qtrue;
	}
	lp.reanimPending = qtrue;
	return count;
}

// the map's models and sounds that are in the new pk3s: registered again by the cgame
static int LP_ReloadConfigstrings( int first, int count ) {
	int reloaded = 0;

	for ( int i = 1; i < count; i++ ) {
		const int ofs = cl.gameState.stringOffsets[first + i];
		const char *s = cl.gameState.stringData + ofs;
		char name[MAX_QPATH];

		if ( !ofs || !s[0] || s[0] == '*' || s[0] == '$' )
			continue;
		// a sound may be a .wav asked for and an .mp3 found, a model any of its kinds
		COM_StripExtension( s, name, sizeof( name ) );
		if ( !FS_AddedPaksHave( va( "%s.", name ) ) )
			continue;
		if ( strchr( s, '"' ) )
			continue;
		CL_QueueCgameCommand( va( "cs %i \"%s\"", first + i, s ) );
		reloaded++;
	}
	return reloaded;
}

static qboolean LP_Ext( const char *name, const char *ext ) {
	const int len = (int)strlen( name ), extLen = (int)strlen( ext );

	return (qboolean)( len > extLen && !Q_stricmp( name + len - extLen, ext ) );
}

// a player here has the model a file is of
static qboolean LP_IsPlayers( const char *name ) {
	char model[MAX_QPATH], *slash;

	if ( cls.state != CA_ACTIVE || clc.demoplaying || Q_stricmpn( name, "models/players/", 15 ) )
		return qfalse;
	for ( int c = 0; c < MAX_CLIENTS; c++ ) {
		const int ofs = cl.gameState.stringOffsets[CS_PLAYERS + c];

		if ( !ofs || !cl.gameState.stringData[ofs] )
			continue;
		Q_strncpyz( model, Info_ValueForKey( cl.gameState.stringData + ofs, "model" ), sizeof( model ) );
		if ( ( slash = strchr( model, '/' ) ) != NULL )
			*slash = '\0';
		if ( model[0] && !Q_stricmpn( name + 15, model, strlen( model ) ) && name[15 + strlen( model )] == '/' )
			return qtrue;
	}
	return qfalse;
}

// one of the server's: the cgame can be asked to look again. Without its extension: a .wav may be asked for and
// an .mp3 found
static qboolean LP_IsConfigstring( const char *name, int first, int count ) {
	char want[MAX_QPATH], have[MAX_QPATH];

	if ( cls.state != CA_ACTIVE || clc.demoplaying )
		return qfalse;
	COM_StripExtension( name, want, sizeof( want ) );
	for ( int i = 1; i < count; i++ ) {
		const int ofs = cl.gameState.stringOffsets[first + i];

		if ( !ofs )
			continue;
		COM_StripExtension( cl.gameState.stringData + ofs, have, sizeof( have ) );
		if ( !Q_stricmp( want, have ) )
			return qtrue;
	}
	return qfalse;
}

static void LP_Anew( const char *name ) {
	if ( !lpNow.anew++ )
		*lpNow.first = name;
}

// one file of the new pk3s
static void LP_Changed( const char *name, fsChange_t change, void *ctx ) {
	const qboolean sound = (qboolean)( LP_Ext( name, ".wav" ) || LP_Ext( name, ".mp3" ) || LP_Ext( name, ".ogg" ) );

	if ( change == FS_CHANGE_NEW ) {
		if ( !Q_stricmpn( name, "shaders/", 8 ) && !strchr( name + 8, '/' ) && LP_Ext( name, ".shader" ) )
			lpNow.shaders->push_back( name );
		else if ( !Q_stricmpn( name, "strings/", 8 ) )
			lpNow.strings = qtrue;
		else if ( cls.state == CA_ACTIVE && !Q_stricmpn( name, "ext_data/", 9 )
			&& ( LP_Ext( name, ".sab" ) || LP_Ext( name, ".veh" ) || LP_Ext( name, ".vwp" ) || LP_Ext( name, ".npc" ) ) )
			LP_Anew( name );
		return;
	}
	// what's read once, or by the server alone: the next time
	if ( !strchr( name, '/' ) && LP_Ext( name, ".cfg" ) )
		return;
	if ( !Q_stricmpn( name, "botfiles/", 9 ) || !Q_stricmpn( name, "levelshots/", 11 ) || !Q_stricmpn( name, "scripts/", 8 ) )
		return;
	if ( !Q_stricmpn( name, "maps/", 5 ) ) {
		const size_t len = strlen( lpNow.current );

		if ( len && LP_Ext( name, ".bsp" ) && !Q_stricmpn( name, lpNow.current, len ) && name[len] == '.' )
			lpNow.map = qtrue;
		return;
	}
	if ( !Q_stricmpn( name, "strings/", 8 ) ) {
		lpNow.strings = qtrue;
		return;
	}
	if ( sound ) {
		if ( !Q_stricmpn( name, "music/", 6 ) )
			lpNow.music = qtrue;
		S_ForgetSound( name );
		// one the cgame was told isn't there keeps silent, unless the server or a player's model has it
		if ( change == FS_CHANGE_FOUND && Q_stricmpn( name, "music/", 6 ) && !LP_IsConfigstring( name, CS_SOUNDS, MAX_SOUNDS )
			&& cls.state == CA_ACTIVE )
			LP_Anew( name );
		return;
	}
	if ( change == FS_CHANGE_FOUND && ( LP_IsPlayers( name ) || ( LP_Ext( name, ".md3" ) && LP_IsConfigstring( name, CS_MODELS, MAX_MODELS ) ) ) )
		return;
	LP_Anew( name );
}

// the shaders in a new .shader file the renderer has by those names already, made otherwise or of nothing
static void LP_ShaderFile( const char *file ) {
	char *buf = NULL;
	const char *p;

	if ( !re || !re->ext.ShaderLoaded || FS_ReadFile( file, (void **)&buf ) <= 0 || !buf )
		return;
	p = buf;
	COM_BeginParseSession( file );
	while ( 1 ) {
		const char *token = COM_ParseExt( &p, qtrue );
		char name[MAX_QPATH];
		int loaded;

		if ( !token[0] )
			break;
		Q_strncpyz( name, token, sizeof( name ) );
		token = COM_ParseExt( &p, qtrue );
		if ( strcmp( token, "{" ) || !SkipBracedSection( &p, 1 ) )
			break;
		loaded = re->ext.ShaderLoaded( name );
		if ( loaded == 2 || ( loaded == 1 && !LP_IsPlayers( name ) ) )
			LP_Anew( name );
	}
	FS_FreeFile( buf );
}

// why the renderer, the cgame and the ui can't start again now, NULL when they can
static const char *LP_AnewHeld( void ) {
	if ( lpAnew.map[0] && cls.state >= CA_CONNECTED && lpAnew.mapStart == cl.serverId )
		return va( "%s is the map you're on, and it stays as it is until it's loaded again: the rest waits until then", lpAnew.map );
	if ( clc.demorecording )
		return "a demo is being recorded, and it would end it: /loadpk3 again afterwards";
	if ( CL_VideoRecording() )
		return "a video is being recorded, and it would end it: /loadpk3 again afterwards";
	return NULL;
}

static void LP_StartAnew( void ) {
	memset( &lpAnew, 0, sizeof( lpAnew ) );
	Cbuf_AddText( "vid_restart\n" );
}

// the new and changed pk3s loaded. typed: by the player, who can wait a few seconds for the rest
static void LP_Load( const char *only, qboolean typed ) {
	static char names[LP_MAX_PAKS][MAX_QPATH];
	static qboolean updated[LP_MAX_PAKS];
	std::vector<std::string> shaders;
	std::string first;
	std::vector<const char *> shaderFiles;
	int numPaks, forgotten = 0, players = 0, models = 0, soundsAgain = 0;
	const char *why;
	char held[MAX_STRING_CHARS];

	numPaks = FS_AddNewPaks( only, names, updated, LP_MAX_PAKS );
	for ( int i = 0; i < numPaks; i++ )
		Com_Printf( "loadpk3: %s %s\n", updated[i] ? "updated" : "loaded", names[i] );

	if ( numPaks ) {
		memset( &lpNow, 0, sizeof( lpNow ) );
		lpNow.shaders = &shaders;
		lpNow.first = &first;
		if ( cls.state >= CA_CONNECTED && cl.mapname[0] )
			COM_StripExtension( cl.mapname, lpNow.current, sizeof( lpNow.current ) );
		FS_AddedPaksChanged( LP_Changed, NULL );

		for ( size_t i = 0; i < shaders.size() && i < LP_MAX_SHADER_FILES; i++ ) {
			LP_ShaderFile( shaders[i].c_str() );
			shaderFiles.push_back( shaders[i].c_str() );
		}

		// what couldn't be found is looked for again
		if ( cls.rendererStarted && re && re->ext.ForgetMissing )
			forgotten += re->ext.ForgetMissing( shaderFiles.empty() ? NULL : &shaderFiles[0], (int)shaderFiles.size() );
		else if ( cls.rendererStarted )
			LP_Anew( "this renderer's" );
		forgotten += S_ForgetMissing();
		if ( lpNow.strings )
			Cvar_Get( "se_language", "english", 0 )->modified = qtrue;	// SE_CheckForLanguageUpdates reads them again

		if ( lpNow.map ) {
			Q_strncpyz( lpAnew.map, lpNow.current + 5, sizeof( lpAnew.map ) );
			lpAnew.mapStart = cl.serverId;
			LP_Anew( cl.mapname );
		}
		if ( lpNow.anew ) {
			if ( !lpAnew.count )
				Q_strncpyz( lpAnew.first, first.c_str(), sizeof( lpAnew.first ) );
			lpAnew.count += lpNow.anew;
		}
	} else if ( !lpAnew.count ) {
		if ( only[0] )
			Com_Printf( "loadpk3: no new or changed %s in the game's folders (it isn't there, or it's loaded already)\n", only );
		else if ( typed )
			Com_Printf( "loadpk3: no new or changed pk3s in the game's folders\n" );
		return;
	}

	why = lpAnew.count ? LP_AnewHeld() : NULL;
	Q_strncpyz( held, why ? why : "", sizeof( held ) );	// va's
	if ( lpAnew.count && !held[0] && ( typed || cls.state != CA_ACTIVE ) ) {
		Com_Printf( "loadpk3: %i thing%s the game had already or did without (%s%s): the graphics are loaded again, a few seconds\n",
			lpAnew.count, lpAnew.count == 1 ? "" : "s", lpAnew.first, lpAnew.count == 1 ? "" : "..." );
		LP_StartAnew();
		return;
	}

	// what the cgame can be asked for again without that
	if ( numPaks && cls.state == CA_ACTIVE && !clc.demoplaying ) {
		players = LP_ReloadPlayers();
		models = LP_ReloadConfigstrings( CS_MODELS, MAX_MODELS );
		soundsAgain = LP_ReloadConfigstrings( CS_SOUNDS, MAX_SOUNDS );
	}
	if ( numPaks && lpNow.music ) {
		S_StopBackgroundTrack();
		S_UnCacheDynamicMusic();
		S_RestartMusic();
	}
	if ( numPaks )
		Com_Printf( "loadpk3: %i shader file%s read; %i missing things to look for again; %i player%s, %i model%s and %i sound%s loaded again\n",
			(int)shaderFiles.size(), shaderFiles.size() == 1 ? "" : "s", forgotten, players, players == 1 ? "" : "s",
			models, models == 1 ? "" : "s", soundsAgain, soundsAgain == 1 ? "" : "s" );
	if ( held[0] )
		Com_Printf( S_COLOR_YELLOW "loadpk3: %s\n", held );
	else if ( lpAnew.count )
		Com_Printf( "loadpk3: %i thing%s the game has already or did without (%s%s) will show once you leave the server, or now with /loadpk3 (a few seconds)\n",
			lpAnew.count, lpAnew.count == 1 ? "" : "s", lpAnew.first, lpAnew.count == 1 ? "" : "..." );
}

static void CL_LoadPk3_f( void ) {
	const char *only = Cmd_Argv( 1 );

	if ( !Q_stricmp( only, "help" ) || !Q_stricmp( only, "?" ) ) {
		Com_Printf( "loadpk3 : uses the pk3s put in the game's folders, or changed there, since they were loaded, and the updates /updates downloaded\n"
			"loadpk3 <name> : only that pk3\n" );
		return;
	}
	if ( FS_ServerIsPure() ) {
		Com_Printf( S_COLOR_YELLOW "loadpk3: this server is pure: it only lets you use the pk3s it lists. Nothing was loaded.\n" );
		return;
	}
	if ( cls.state != CA_ACTIVE && cls.state != CA_DISCONNECTED ) {
		Com_Printf( "loadpk3: once the map is loaded\n" );
		return;
	}
	if ( !only[0] )
		CL_Assets_Apply();
	LP_Load( only, qtrue );
}

void CL_LoadPk3_New( void ) {
	if ( !FS_ServerIsPure() )
		LP_Load( "", qfalse );
}

qboolean CL_LoadPk3_Newer( int *seen ) {
	const int now = FS_PaksChanges();

	if ( *seen == now )
		return qfalse;
	*seen = now;
	return qtrue;
}

// the cgame attaching a model to an entity: a player loaded again gets their animation on it, as
// the latest snapshot has it
void CL_LoadPk3_Attached( void *ghoul2, int entityNum ) {
	if ( !lp.reanimPending || entityNum < 0 || entityNum >= MAX_CLIENTS || !lp.reanim[entityNum] || !cl.snap.valid )
		return;
	if ( entityNum == cl.snap.ps.clientNum ) {
		CL_EmotePreview_PlayerAnims( ghoul2, cl.snap.ps.legsAnim, cl.snap.ps.torsoAnim );
		Com_DPrintf( "loadpk3: player %i's new model given animations %i %i\n", entityNum, cl.snap.ps.legsAnim, cl.snap.ps.torsoAnim );
		return;
	}
	for ( int i = 0; i < cl.snap.numEntities; i++ ) {
		const entityState_t *es = &cl.parseEntities[( cl.snap.parseEntitiesNum + i ) & ( MAX_PARSE_ENTITIES - 1 )];

		if ( es->number == entityNum ) {
			CL_EmotePreview_PlayerAnims( ghoul2, es->legsAnim, es->torsoAnim );
			Com_DPrintf( "loadpk3: player %i's new model given animations %i %i\n", entityNum, es->legsAnim, es->torsoAnim );
			return;
		}
	}
}

// cg_deferPlayers back as it was, once the players are loaded
void CL_LoadPk3_Frame( void ) {
	// what waited for the server, or its map, to be left
	if ( lpAnew.count && cls.uiStarted && ( cls.state == CA_DISCONNECTED || ( cls.state == CA_ACTIVE && lpAnew.map[0] ) ) && !LP_AnewHeld() )
		LP_StartAnew();
	// the reload ran (its models attached as it did), or a new connection numbers its commands anew
	if ( lp.reanimPending && ( cls.state != CA_ACTIVE || CL_LastCgameCommand() >= lp.reanimCmd ) ) {
		lp.reanimPending = qfalse;
		memset( lp.reanim, 0, sizeof( lp.reanim ) );
	}
	if ( !lp.deferSaved || cls.realtime < lp.deferUntil )
		return;
	Cvar_Set( "cg_deferPlayers", lp.defer );
	lp.deferSaved = qfalse;
}

void CL_LoadPk3_Init( void ) {
	memset( &lp, 0, sizeof( lp ) );
	Cmd_AddCommand( "loadpk3", CL_LoadPk3_f, "Uses the pk3s put in the game's folders, or changed there, while it runs" );
}
