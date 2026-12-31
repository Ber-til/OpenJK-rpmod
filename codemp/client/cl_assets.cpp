/*
===========================================================================
Copyright (C) 2026, OpenJK-rpmod contributors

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

// cl_assets.cpp -- RPMod's assets checked for updates from inside the game: the commands and cvars
//
// update_check asks what's new, on a thread of its own (cl_assetcore.cpp); each frame here only looks at
// whether it's done. update_download gets those the game hasn't got yet, checks them and puts them in
// their folders; one that takes the place of another, which the game keeps open, or that's unpacked (RPMod's
// client), is kept for the next start (cl_assetpending.cpp). Not to be confused with cl_update.cpp, which asks GitHub for a newer OpenJK-rpmod.
//
// /updates is the window for all of it (cl_assetpanel.cpp).
//
// update_download only does what was typed in the console, and the window what was clicked: a command can also come from RPMod's cgame and
// ui, which act on what servers send, from binds, stories and cfgs, and none of them may put files here.

#include "client.h"
#include "cl_assets.h"
#include "cl_assetcore.h"
#include "cl_assetpanel.h"
#include "qcommon/game_version.h"
#include <algorithm>

#define ASSETS_AGAIN_MS		30000	// a check this soon after the last one isn't made

static cvar_t *cl_assetUpdate;
static cvar_t *cl_assetUpdateAutoCheck;
static cvar_t *cl_assetUpdateUnofficial;
static cvar_t *cl_assetUpdateCommunity;

// the job on the heap, and never freed under its thread: an exit without CL_Shutdown leaves it be
static assetJob_t					*asJob;
static assetStatus_t				asStatus;		// the last one's, once it's done
static std::vector<assetUpdate_t>	*asUpdates;
static int							asLast;			// when it was started, cls.realtime
static qboolean						asAutoDone;
static int							asLists;		// how many lists there were
static std::string					*asAsked;		// the settings the last check was made with
static qboolean						asGetting;		// the job is a download
static char							asTyped[MAX_STRING_CHARS];	// the update_download typed in the console
static qboolean						asToLoad;		// new pk3s came, not loaded yet
static qboolean						asToApply;		// so did updates that can take the old ones' place while the game runs
static std::vector<std::string>		*asSaid;		// what was done as the game started, for when there's a console

const char *CL_Assets_Size( int64_t bytes ) {
	if ( bytes < 0 )
		return "size not known";
	if ( bytes < 1024 * 1024 )
		return va( "%.0f KB", bytes / 1024.0 );
	if ( bytes < (int64_t)1024 * 1024 * 1024 )
		return va( "%.1f MB", bytes / ( 1024.0 * 1024.0 ) );
	return va( "%.2f GB", bytes / ( 1024.0 * 1024.0 * 1024.0 ) );
}

static qboolean AS_Settings( assetSettings_t &set ) {
	if ( !AssetHttp_Init() ) {
		Com_Printf( "Assets: libcurl isn't on this computer, so RPMod's updater service can't be asked\n" );
		return qfalse;
	}
	set.gameData = Cvar_VariableString( "fs_basepath" );
	set.cacheFile = std::string( Cvar_VariableString( "fs_homepath" ) ) + PATH_SEP + "assethashes.txt";
	set.userAgent = "openjk-rpmod/" GIT_TAG;
	return qtrue;
}

static std::string AS_Asking( void ) {
	return std::string( cl_assetUpdateUnofficial->integer ? "1 " : "0 " ) + cl_assetUpdateCommunity->string;
}

static qboolean AS_Start( void ) {
	assetSettings_t set;
	const char *text;

	if ( !AS_Settings( set ) )
		return qfalse;
	set.unofficial = cl_assetUpdateUnofficial->integer != 0;
	text = cl_assetUpdateCommunity->string;
	for ( const char *tok = COM_Parse( &text ); tok[0] && set.communities.size() < 16; tok = COM_Parse( &text ) )
		set.communities.push_back( tok );
	asJob = AssetJob_Start( set );
	if ( !asJob ) {
		Com_Printf( "Assets: the check couldn't be started\n" );
		return qfalse;
	}
	asGetting = qfalse;
	*asAsked = AS_Asking();
	asLast = cls.realtime;
	return qtrue;
}

// one update_download can get
qboolean CL_Assets_CanGet( const assetUpdate_t &u ) {
	std::string dir, name, why;

	return (qboolean)( !u.installed && !u.staged && !AssetGet_LauncherOnly( u ) && AssetGet_Place( u, dir, name, why ) );
}

const std::vector<assetUpdate_t> &CL_Assets_List( void ) {
	return *asUpdates;
}

int CL_Assets_ListCount( void ) {
	return asLists;
}

qboolean CL_Assets_Now( assetStatus_t &status, qboolean *getting ) {
	status = asJob ? AssetJob_Status( asJob ) : asStatus;
	*getting = (qboolean)( asJob && asGetting );
	return (qboolean)( asJob != NULL );
}

// RPMod's own files, its client among them: when one of them has to wait for the next start they all do, and
// they're changed together, so none gets ahead of the others
static qboolean AS_IsRPMod( const assetUpdate_t &u ) {
	return (qboolean)( !Q_stricmp( u.dir.c_str(), "rpmod" ) && !AssetGet_LauncherOnly( u ) );
}

qboolean CL_Assets_IsRPMod( const assetUpdate_t &u ) {
	return AS_IsRPMod( u );
}

static qboolean AS_Together( void ) {
	for ( size_t i = 0; i < asUpdates->size(); i++ ) {
		const assetUpdate_t &u = ( *asUpdates )[i];

		if ( AS_IsRPMod( u ) && !u.installed && ( u.have || u.extract ) )
			return qtrue;
	}
	return qfalse;
}

qboolean CL_Assets_Together( const assetUpdate_t &u ) {
	return (qboolean)( AS_IsRPMod( u ) && AS_Together() );
}

static void AS_Say( void ) {
	int64_t total = 0;
	int older = 0, newer = 0, waiting = 0;

	switch ( asStatus.state ) {
	case ASSETS_READY:
		for ( size_t i = 0; i < asUpdates->size(); i++ ) {
			if ( ( *asUpdates )[i].installed )
				continue;
			if ( ( *asUpdates )[i].staged ) {
				waiting++;
				continue;
			}
			total += Q_max( (int64_t)0, ( *asUpdates )[i].size );
			older += ( *asUpdates )[i].have ? 1 : 0;
			newer += ( *asUpdates )[i].have ? 0 : 1;
		}
		if ( waiting )
			Com_Printf( "Assets: %i downloaded, waiting to be put in place: /updates shows how\n", waiting );
		if ( !older && !newer && waiting )
			;
		else if ( !older && !newer )
			Com_Printf( "Assets: everything is up to date (%i files)\n", asStatus.files );
		else
			Com_Printf( "Assets: %i update%s and %i new, %s in all: /updates shows them\n", older, older == 1 ? "" : "s", newer, CL_Assets_Size( total ) );
		break;
	case ASSETS_CANCELLED:
		Com_Printf( "Assets: check cancelled\n" );
		break;
	case ASSETS_ERROR:
		Com_Printf( S_COLOR_YELLOW "Assets: the check failed: %s\n", asStatus.error.c_str() );
		break;
	default:
		Com_Printf( "Assets: not checked yet: /update_check does\n" );
		return;
	}
	if ( asStatus.unreadable )
		Com_Printf( S_COLOR_YELLOW "Assets: %i files couldn't be read and were left out\n", asStatus.unreadable );
}

void CL_Assets_Check( void ) {
	if ( !cl_assetUpdate->integer ) {
		Com_Printf( "Assets: turned off (cl_assetUpdate 0)\n" );
		return;
	}
	if ( asJob ) {
		Com_Printf( "Assets: already %s: /update_status shows how far it is\n", asGetting ? "downloading" : "checking" );
		return;
	}
	if ( asLast && cls.realtime - asLast < ASSETS_AGAIN_MS && asStatus.state == ASSETS_READY && *asAsked == AS_Asking() ) {
		Com_Printf( "Assets: checked a moment ago\n" );
		AS_Say();
		return;
	}
	if ( AS_Start() )
		Com_Printf( "Assets: checking for updates. The first time every pk3 is read, which can take a few minutes; you can go on playing\n" );
}

static void AS_Status_f( void ) {
	assetStatus_t now;

	if ( !asJob ) {
		AS_Say();
		return;
	}
	now = AssetJob_Status( asJob );
	if ( asGetting ) {
		Com_Printf( "Assets: %s %i of %i, %s (%s", now.state == ASSETS_VERIFYING ? "checking" : "downloading", Q_min( now.filesDone + 1, now.files ), now.files,
			now.current.c_str(), CL_Assets_Size( now.bytesDone ) );
		Com_Printf( " of %s in all)\n", CL_Assets_Size( now.bytes ) );
		return;
	}
	if ( now.state != ASSETS_SCANNING )
		Com_Printf( "Assets: asking RPMod's updater service\n" );
	else if ( !now.files )
		Com_Printf( "Assets: looking for the game's pk3s\n" );
	else
		Com_Printf( "Assets: %i of %i files, %i%% read\n", now.filesDone, now.files,
			now.bytes > 0 ? (int)Q_min( (int64_t)100, now.bytesDone * 100 / now.bytes ) : 100 );
}

void CL_Assets_Cancel( void ) {
	if ( !asJob ) {
		Com_Printf( "Assets: nothing to cancel\n" );
		return;
	}
	AssetJob_Cancel( asJob );
}

static void AS_List_f( void ) {
	int can = 0;

	if ( asJob || asStatus.state != ASSETS_READY ) {
		AS_Status_f();
		return;
	}
	for ( size_t i = 0; i < asUpdates->size(); i++ ) {
		const assetUpdate_t &u = ( *asUpdates )[i];

		Com_Printf( "%3i  %-11s  %-6s  %9s  %s%s\n", (int)i + 1, u.showPriority.c_str(), u.have ? "update" : "new", CL_Assets_Size( u.size ),
			u.showPath.c_str(), u.installed ? "  (downloaded)" : u.staged ? ( AS_IsRPMod( u ) ? "  (restart the game to finish)" : "  (/loadpk3 to use it)" ) : CL_Assets_CanGet( u ) ? "" : "  (needs the RPMod Launcher)" );
		can += CL_Assets_CanGet( u ) ? 1 : 0;
	}
	AS_Say();
	if ( can )
		Com_Printf( "/update_download <numbers> gets those, /update_download all the %i the game can get\n", can );
}

// the console's line, as it's entered (cl_keys.cpp): the only place a download is taken from
void CL_Assets_Typed( const char *line ) {
	while ( *line == ' ' )
		line++;
	asTyped[0] = '\0';
	if ( !Q_stricmpn( line, "update_download", 15 ) && !strchr( line, ';' ) )
		Q_strncpyz( asTyped, line, sizeof( asTyped ) );
}

void CL_Assets_Get( std::vector<int> picked ) {
	std::vector<assetUpdate_t> want;
	assetSettings_t set;
	int64_t total = 0;

	if ( !cl_assetUpdate->integer || asJob || asStatus.state != ASSETS_READY )
		return;
	std::sort( picked.begin(), picked.end() );
	picked.erase( std::unique( picked.begin(), picked.end() ), picked.end() );
	// one of RPMod's own: all of them
	if ( AS_Together() ) {
		qboolean one = qfalse;

		for ( size_t i = 0; i < picked.size(); i++ ) {
			if ( AS_IsRPMod( ( *asUpdates )[picked[i]] ) && CL_Assets_CanGet( ( *asUpdates )[picked[i]] ) )
				one = qtrue;
		}
		for ( size_t i = 0; i < asUpdates->size(); i++ ) {
			assetUpdate_t &u = ( *asUpdates )[i];

			u.together = one && AS_IsRPMod( u ) && !u.installed;
			if ( !u.together )
				continue;
			// also one kept already: this makes a new set of them all
			u.staged = false;
			if ( std::find( picked.begin(), picked.end(), (int)i ) == picked.end() ) {
				picked.push_back( (int)i );
				Com_Printf( "Assets: %s too: RPMod's own files go together\n", u.showPath.c_str() );
			}
		}
	}
	for ( size_t i = 0; i < picked.size(); i++ ) {
		const assetUpdate_t &u = ( *asUpdates )[picked[i]];

		if ( u.installed || u.staged )
			continue;
		want.push_back( u );
		if ( CL_Assets_CanGet( u ) )
			total += Q_max( (int64_t)0, u.size );
	}
	if ( want.empty() ) {
		Com_Printf( "Assets: nothing to download\n" );
		return;
	}
	if ( !AS_Settings( set ) )
		return;
	asJob = AssetJob_StartDownload( set, want );
	if ( !asJob ) {
		Com_Printf( "Assets: the download couldn't be started\n" );
		return;
	}
	asGetting = qtrue;
	Com_Printf( "Assets: downloading %i, %s. You can go on playing; /update_status shows how far it is, /update_cancel stops it\n", (int)want.size(), CL_Assets_Size( total ) );
}

static void AS_Download_f( void ) {
	std::vector<int> picked;
	char typed[MAX_STRING_CHARS];

	// the very line typed, once: compared as read again, whatever its spaces
	Q_strncpyz( typed, asTyped, sizeof( typed ) );
	asTyped[0] = '\0';
	{
		std::string now, then;

		for ( int i = 0; i < Cmd_Argc(); i++ )
			now += std::string( Cmd_Argv( i ) ) + "\n";
		const char *p = typed;
		for ( const char *tok = COM_Parse( &p ); tok[0]; tok = COM_Parse( &p ) )
			then += std::string( tok ) + "\n";
		if ( Q_stricmp( now.c_str(), then.c_str() ) ) {
			Com_Printf( S_COLOR_YELLOW "Assets: something other than you asked to download assets (a server, a bind or a cfg): refused. Type update_download in the console\n" );
			return;
		}
	}
	if ( !cl_assetUpdate->integer ) {
		Com_Printf( "Assets: turned off (cl_assetUpdate 0)\n" );
		return;
	}
	if ( asJob || asStatus.state != ASSETS_READY ) {
		AS_Status_f();
		return;
	}
	if ( Cmd_Argc() < 2 ) {
		Com_Printf( "update_download <numbers> : get those of /update_list, e.g. update_download 1 4 5\nupdate_download all : every one the game can get\n" );
		return;
	}
	for ( int i = 1; i < Cmd_Argc(); i++ ) {
		const char *arg = Cmd_Argv( i );

		if ( !Q_stricmp( arg, "all" ) ) {
			for ( size_t j = 0; j < asUpdates->size(); j++ ) {
				if ( CL_Assets_CanGet( ( *asUpdates )[j] ) )
					picked.push_back( (int)j );
			}
			continue;
		}
		const int n = atoi( arg );
		if ( n < 1 || n > (int)asUpdates->size() || strspn( arg, "0123456789" ) != strlen( arg ) ) {
			Com_Printf( "Assets: there's no %s in /update_list\n", arg );
			return;
		}
		picked.push_back( n - 1 );
	}
	CL_Assets_Get( picked );
}

// a download over: what came noted in the list, and used
static void AS_Got( void ) {
	assetStatus_t status;
	std::vector<assetUpdate_t> got;
	int count = 0, waiting = 0, now = 0;

	AssetJob_End( asJob, status, got );
	asJob = NULL;
	asGetting = qfalse;
	for ( size_t i = 0; i < got.size(); i++ ) {
		const assetUpdate_t &u = got[i];

		if ( u.staged ) {
			waiting++;
			now += AS_IsRPMod( u ) ? 0 : 1;
			for ( size_t j = 0; j < asUpdates->size(); j++ ) {
				if ( ( *asUpdates )[j].dir == u.dir && ( *asUpdates )[j].name == u.name )
					( *asUpdates )[j].staged = true;
			}
			continue;
		}
		if ( !u.installed ) {
			if ( !u.why.empty() && status.state != ASSETS_CANCELLED )
				Com_Printf( S_COLOR_YELLOW "Assets: %s wasn't downloaded: %s\n", u.showPath.c_str(), u.why.c_str() );
			for ( size_t j = 0; j < asUpdates->size(); j++ ) {
				if ( ( *asUpdates )[j].dir == u.dir && ( *asUpdates )[j].name == u.name )
					( *asUpdates )[j].why = status.state != ASSETS_CANCELLED ? u.why : "";
			}
			continue;
		}
		count++;
		for ( size_t j = 0; j < asUpdates->size(); j++ ) {
			if ( ( *asUpdates )[j].dir == u.dir && ( *asUpdates )[j].name == u.name )
				( *asUpdates )[j].installed = true;
		}
	}
	if ( status.state == ASSETS_ERROR )
		Com_Printf( S_COLOR_YELLOW "Assets: the download stopped: %s\n", status.error.c_str() );
	Com_Printf( "Assets: %s%i of %i downloaded\n", status.state == ASSETS_CANCELLED ? "cancelled, " : "", count + waiting, (int)got.size() );
	if ( waiting > now )
		Com_Printf( "%i of them, RPMod's own, %s put in place when you restart the game\n", waiting - now, waiting - now == 1 ? "is" : "are" );
	if ( count )
		asToLoad = qtrue;
	if ( now )
		asToApply = qtrue;
	if ( cls.state == CA_DISCONNECTED )
		return;
	if ( count && FS_ServerIsPure() )
		Com_Printf( "This server only lets you use the pk3s it lists: new ones are used once you leave it\n" );
	if ( now )
		Com_Printf( "%i update%s: /loadpk3 uses %s now (the graphics are loaded again, a few seconds), or %s used once you leave this server\n",
			now, now == 1 ? "" : "s", now == 1 ? "it" : "them", now == 1 ? "it's" : "they're" );
}

// loadpk3: the updates kept that needn't wait for the next start, in the old ones' place
void CL_Assets_Apply( void ) {
	const std::string gameData = Cvar_VariableString( "fs_basepath" );
	std::vector<std::string> said, left;

	asToApply = qfalse;
	if ( asJob && asGetting ) {
		Com_Printf( "Assets: still downloading: its updates wait for the next /loadpk3\n" );
		asToApply = qtrue;
		return;
	}
	AssetPending_Apply( gameData, said, true );
	for ( size_t i = 0; i < said.size(); i++ )
		Com_Printf( "%s\n", said[i].c_str() );
	left = AssetPending_Hashes( gameData );
	for ( size_t i = 0; asUpdates && i < asUpdates->size(); i++ ) {
		assetUpdate_t &u = ( *asUpdates )[i];

		if ( u.staged && std::find( left.begin(), left.end(), u.hash ) == left.end() ) {
			u.staged = false;
			u.installed = true;
		}
	}
}

// as the game starts, before its file system does and any pk3 is open (Com_Init). The settings aren't read yet:
// what's here was downloaded when it was on
void CL_Assets_Startup( void ) {
	const char *base = Cvar_VariableString( "fs_basepath" );

	if ( !asSaid )
		asSaid = new std::vector<std::string>;
	AssetPending_Apply( base[0] ? base : Sys_DefaultInstallPath(), *asSaid );
}

void CL_Assets_Frame( void ) {
	CL_AssetPanel_Frame();
	if ( asJob ) {
		if ( !AssetJob_Finished( asJob ) )
			return;
		if ( asGetting ) {
			AS_Got();
			return;
		}
		AssetJob_End( asJob, asStatus, *asUpdates );
		asJob = NULL;
		asLists++;
		AS_Say();
		return;
	}
	// what came is used: new pk3s at once if the server allows, updates of others once off it
	if ( cls.state == CA_DISCONNECTED && cls.uiStarted && ( asToLoad || asToApply ) ) {
		asToLoad = asToApply = qfalse;
		Cbuf_AddText( "loadpk3\n" );
	} else if ( asToLoad && cls.state == CA_ACTIVE && !FS_ServerIsPure() ) {
		asToLoad = qfalse;
		CL_LoadPk3_New();
	}
	// once a start, at the main menu
	if ( !asAutoDone && cls.state == CA_DISCONNECTED && cls.uiStarted ) {
		asAutoDone = qtrue;
		if ( cl_assetUpdate->integer && cl_assetUpdateAutoCheck->integer )
			AS_Start();
	}
}

void CL_Assets_Init( void ) {
	if ( !asUpdates )
		asUpdates = new std::vector<assetUpdate_t>;
	if ( !asAsked )
		asAsked = new std::string;
	for ( size_t i = 0; asSaid && i < asSaid->size(); i++ )
		Com_Printf( "%s\n", ( *asSaid )[i].c_str() );
	if ( asSaid )
		asSaid->clear();
	// protected: neither a server nor RPMod's own code may change them, only the player
	cl_assetUpdate = Cvar_Get( "cl_assetUpdate", "1", CVAR_ARCHIVE_ND | CVAR_PROTECTED, "0 turns off checking RPMod's assets for updates in the game" );
	cl_assetUpdateAutoCheck = Cvar_Get( "cl_assetUpdateAutoCheck", "0", CVAR_ARCHIVE_ND | CVAR_PROTECTED,
		"1 checks RPMod's assets for updates as the game starts. It never downloads anything by itself" );
	cl_assetUpdateUnofficial = Cvar_Get( "cl_assetUpdateUnofficial", "0", CVAR_ARCHIVE_ND | CVAR_PROTECTED, "1 lists Unofficial updates too" );
	cl_assetUpdateCommunity = Cvar_Get( "cl_assetUpdateCommunity", "jedi", CVAR_ARCHIVE_ND | CVAR_PROTECTED,
		"Communities whose assets are listed too, with spaces between; empty for none" );
	CL_AssetPanel_Init();
	Cmd_AddCommand( "update_check", CL_Assets_Check, "Check RPMod's assets for updates" );
	Cmd_AddCommand( "update_list", AS_List_f, "The updates the last check found" );
	Cmd_AddCommand( "update_download", AS_Download_f, "Download updates of update_list: their numbers, or all" );
	Cmd_AddCommand( "update_status", AS_Status_f, "How far the check or the download is" );
	Cmd_AddCommand( "update_cancel", CL_Assets_Cancel, "Stop the check or the download" );
}

void CL_Assets_Shutdown( void ) {
	CL_AssetPanel_Shutdown();
	Cmd_RemoveCommand( "update_check" );
	Cmd_RemoveCommand( "update_list" );
	Cmd_RemoveCommand( "update_download" );
	Cmd_RemoveCommand( "update_status" );
	Cmd_RemoveCommand( "update_cancel" );
	if ( asJob ) {
		AssetJob_Cancel( asJob );
		AssetJob_End( asJob, asStatus, *asUpdates );
		asJob = NULL;
	}
}
