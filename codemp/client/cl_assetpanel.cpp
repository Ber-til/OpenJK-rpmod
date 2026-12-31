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

// cl_assetpanel.cpp -- /updates: RPMod's assets checked and downloaded in a window
//
// The same as /update_check, /update_list and /update_download (cl_assets.cpp), ticked and clicked: over the
// game and the main menu, as the feedback window is, and in its place (KEYCATCH_FEEDBACK, which one has it is
// asked of CL_AssetPanel_Owns). What an automatic check found is only a line on the main menu.
//
// One thing opens it by itself: a server left because its map isn't here. The server said which pk3s it has
// its map from (sv_referencedPakNames), so the right one of RPMod's list is offered, to download and rejoin.
// What the server says only picks from that list, and it's for the player to click.

#include "client.h"
#include "cl_assets.h"
#include "cl_assetpanel.h"
#include "cl_widgets.h"

#define AP_CMD			"updates"
#define AP_X			40.0f
#define AP_Y			36.0f
#define AP_W			560.0f
#define AP_H			408.0f
#define AP_ROW_H		13.0f
#define AP_CTRL_H		15.0f
#define AP_GAP			5.0f
#define AP_SCALE		0.8f
#define AP_ROWS			20
#define AP_SETTLE_MS	400		// no click counts this soon after it opens: it was meant for what was there before

static const vec4_t apPanel		= { 0.06f, 0.07f, 0.09f, 0.96f };
static const vec4_t apLight		= { 0.16f, 0.17f, 0.21f, 1.0f };
static const vec4_t apHover		= { 0.24f, 0.26f, 0.32f, 1.0f };
static const vec4_t apLit		= { 0.18f, 0.42f, 0.62f, 1.0f };
static const vec4_t apBorder	= { 0.35f, 0.38f, 0.45f, 1.0f };
static const vec4_t apWhite		= { 1.0f, 1.0f, 1.0f, 1.0f };
static const vec4_t apDim		= { 0.65f, 0.67f, 0.72f, 1.0f };
static const vec4_t apFaint		= { 0.45f, 0.47f, 0.52f, 1.0f };
static const vec4_t apGreen		= { 0.45f, 0.9f, 0.5f, 1.0f };
static const vec4_t apYellow	= { 1.0f, 0.85f, 0.2f, 1.0f };
static const vec4_t apRed		= { 1.0f, 0.5f, 0.45f, 1.0f };

static struct {
	qboolean	open;
	int			openTime;
	float		cursorX, cursorY;
	qboolean	click;
	float		clickX, clickY;
	int			wheel;
	int			scroll;
	qboolean	quitAsked;		// "Quit the game" clicked once
	qhandle_t	font;
	int			list;			// the list the ticks are of (CL_Assets_ListCount)
} ap;

// the map of a server left for not having it
static struct {
	qboolean	wanted;			// about to be loaded and not here: the main menu is waited for
	qboolean	shown;			// its window is open
	qboolean	rejoin;			// once it's here
	qboolean	here;			// it is now
	int			nextLook;
	int			gotTime;		// the download ended
	char		map[MAX_QPATH];		// maps/x.bsp
	char		server[MAX_OSPATH];
	char		paks[BIG_INFO_STRING];
} apMap;

static std::vector<bool> *apTicked;		// one each of CL_Assets_List

qboolean CL_AssetPanel_Owns( void ) {
	return ap.open;
}

void CL_AssetPanel_Close( void ) {
	if ( !ap.open )
		return;
	ap.open = qfalse;
	apMap.shown = apMap.rejoin = qfalse;
	Key_SetCatcher( Key_GetCatcher() & ~KEYCATCH_FEEDBACK );
}

static void AP_Open( void ) {
	CL_Feedback_Close();
	if ( Key_GetCatcher() & KEYCATCH_CONSOLE )
		Con_Close();
	ap.open = qtrue;
	ap.openTime = cls.realtime;
	ap.cursorX = SCREEN_WIDTH * 0.5f;
	ap.cursorY = AP_Y + 60;
	ap.click = ap.quitAsked = qfalse;
	ap.wheel = 0;
	Key_SetCatcher( Key_GetCatcher() | KEYCATCH_FEEDBACK );
}

static void AP_Cmd_f( void ) {
	if ( ap.open )
		CL_AssetPanel_Close();
	else
		AP_Open();
}

void CL_AssetPanel_Init( void ) {
	if ( !apTicked )
		apTicked = new std::vector<bool>;
	ap.open = qfalse;
	Cmd_AddCommand( AP_CMD, AP_Cmd_f, "RPMod's new and updated assets, downloaded in the game" );
}

void CL_AssetPanel_Shutdown( void ) {
	CL_AssetPanel_Close();
	Cmd_RemoveCommand( AP_CMD );
}

/*
===============================================================================

Drawing

===============================================================================
*/

static void AP_Fill( float x, float y, float w, float h, const float *color ) {
	re->SetColor( color );
	re->DrawStretchPic( x, y, w, h, 0, 0, 0, 0, cls.whiteShader );
	re->SetColor( NULL );
}

static void AP_Box( float x, float y, float w, float h, const float *fill ) {
	AP_Fill( x, y, w, h, fill );
	AP_Fill( x, y, w, 1, apBorder );
	AP_Fill( x, y + h - 1, w, 1, apBorder );
	AP_Fill( x, y, 1, h, apBorder );
	AP_Fill( x + w - 1, y, 1, h, apBorder );
}

static float AP_TextWidth( const char *text ) {
	return (float)re->Font_StrLenPixels( text, ap.font, AP_SCALE );
}

static void AP_Text( float x, float y, float w, const char *text, const float *color ) {
	char buf[MAX_STRING_CHARS];
	int len;

	Q_strncpyz( buf, text, sizeof( buf ) );
	len = (int)strlen( buf );
	if ( AP_TextWidth( buf ) > w ) {
		while ( len > 0 ) {
			len--;
			Q_strncpyz( buf + len, "...", (int)sizeof( buf ) - len );
			if ( AP_TextWidth( buf ) <= w )
				break;
		}
	}
	re->Font_DrawString( (int)x, (int)y, buf, color, ap.font | STYLE_DROPSHADOW, -1, AP_SCALE );
}

static qboolean AP_In( float x, float y, float w, float h ) {
	return (qboolean)( ap.cursorX >= x && ap.cursorX < x + w && ap.cursorY >= y && ap.cursorY < y + h );
}

static qboolean AP_Clicked( float x, float y, float w, float h ) {
	if ( !ap.click || ap.clickX < x || ap.clickX >= x + w || ap.clickY < y || ap.clickY >= y + h )
		return qfalse;
	ap.click = qfalse;
	return qtrue;
}

static qboolean AP_Button( float x, float y, float w, const char *label, qboolean lit, qboolean enabled ) {
	AP_Box( x, y, w, AP_CTRL_H, !enabled ? apPanel : AP_In( x, y, w, AP_CTRL_H ) ? apHover : lit ? apLit : apLight );
	AP_Text( x + Q_max( 2.0f, ( w - AP_TextWidth( label ) ) * 0.5f ), y + 2, w, label, enabled ? apWhite : apFaint );
	return (qboolean)( AP_Clicked( x, y, w, AP_CTRL_H ) && enabled );
}

static void AP_Tick( float x, float y, qboolean on ) {
	AP_Box( x, y + 2, 9, 9, apLight );
	if ( on )
		AP_Fill( x + 2, y + 4, 5, 5, apGreen );
}

// a cvar that's 0 or 1, its text beside it
static void AP_Setting( float x, float y, const char *label, const char *cvar ) {
	const float w = 14 + AP_TextWidth( label );
	const qboolean on = (qboolean)( Cvar_VariableIntegerValue( cvar ) != 0 );

	AP_Tick( x, y, on );
	AP_Text( x + 14, y, w, label, AP_In( x, y, w, AP_ROW_H ) ? apWhite : apDim );
	if ( AP_Clicked( x, y, w, AP_ROW_H ) )
		Cvar_Set( cvar, on ? "0" : "1" );
}

// a new list: ticked are RPMod's Required ones and what you have an older one of. The rest is for you to pick
static void AP_NewList( const std::vector<assetUpdate_t> &list ) {
	if ( ap.list == CL_Assets_ListCount() && apTicked->size() == list.size() )
		return;
	ap.list = CL_Assets_ListCount();
	ap.scroll = 0;
	apTicked->assign( list.size(), false );
	for ( size_t i = 0; i < list.size(); i++ )
		( *apTicked )[i] = CL_Assets_CanGet( list[i] ) && ( list[i].have || !Q_stricmp( list[i].showPriority.c_str(), "Required" ) );
	// RPMod's own go together
	for ( size_t i = 0; i < list.size(); i++ ) {
		if ( !( *apTicked )[i] || !CL_Assets_Together( list[i] ) )
			continue;
		for ( size_t j = 0; j < list.size(); j++ ) {
			if ( CL_Assets_Together( list[j] ) && CL_Assets_CanGet( list[j] ) )
				( *apTicked )[j] = true;
		}
		break;
	}
}

// what's going on, in words, and how much of it is done (-1 not known)
static const char *AP_State( const assetStatus_t &now, qboolean busy, qboolean getting, const std::vector<assetUpdate_t> &list, float *done, const float **color ) {
	*done = -1.0f;
	*color = apWhite;
	if ( busy ) {
		if ( now.bytes > 0 )
			*done = Com_Clamp( 0.0f, 1.0f, (float)( (double)now.bytesDone / (double)now.bytes ) );
		if ( getting )
			return va( "%s %i of %i, %s of %s", now.state == ASSETS_VERIFYING ? "Checking" : "Downloading", Q_min( now.filesDone + 1, now.files ), now.files,
				CL_Assets_Size( now.bytesDone ), CL_Assets_Size( now.bytes ) );
		if ( now.state != ASSETS_SCANNING ) {
			*done = -1.0f;
			return "Asking RPMod's updater service...";
		}
		return now.files ? va( "Reading your pk3s: %i of %i", now.filesDone, now.files ) : "Looking for your pk3s...";
	}
	switch ( now.state ) {
	case ASSETS_READY: {
		int can = 0, launcher = 0;

		for ( size_t i = 0; i < list.size(); i++ ) {
			if ( CL_Assets_CanGet( list[i] ) )
				can++;
			else if ( !list[i].installed && !list[i].staged )
				launcher++;
		}
		if ( can || launcher )
			return va( "%i to download%s", can, launcher ? va( ", %i more only with the RPMod Launcher", launcher ) : "" );
		*color = apGreen;
		return "Everything is up to date";
	}
	case ASSETS_CANCELLED:
		return "The check was cancelled";
	case ASSETS_ERROR:
		*color = apRed;
		return va( "The check failed: %s", now.error.c_str() );
	default:
		return "Not checked yet. The first check reads every pk3 you have: up to a few minutes";
	}
}

static void AP_DrawList( float x, float y, float w, const std::vector<assetUpdate_t> &list, const assetStatus_t &now, qboolean getting, qboolean busy, int *hover ) {
	const float h = AP_ROWS * AP_ROW_H + 2;
	float rowW = w;

	AP_Box( x, y, w, h, apLight );
	if ( ap.wheel && AP_In( x, y, w, h ) )
		ap.scroll += ap.wheel * 3;
	ap.scroll = Com_Clampi( 0, Q_max( 0, (int)list.size() - AP_ROWS ), ap.scroll );
	if ( WG_Scrollbar( x + w - WG_SCROLL_W - 1, y + 1, h - 2, (int)list.size(), AP_ROWS, &ap.scroll, ap.cursorX, ap.cursorY, &ap.click, ap.clickX, ap.clickY ) )
		rowW -= WG_SCROLL_W + 1;
	for ( int r = 0; r < AP_ROWS && ap.scroll + r < (int)list.size(); r++ ) {
		const int i = ap.scroll + r;
		const assetUpdate_t &u = list[i];
		const float ry = y + 1 + r * AP_ROW_H;
		const qboolean can = CL_Assets_CanGet( u );
		const char *state;
		const float *color;

		if ( AP_In( x, ry, rowW, AP_ROW_H ) ) {
			AP_Fill( x + 1, ry, rowW - 2, AP_ROW_H, apHover );
			*hover = i;
		}
		if ( u.installed )
			state = "downloaded", color = apGreen;
		else if ( getting && now.current == u.showPath )
			state = "downloading", color = apYellow;
		else if ( u.staged )
			state = CL_Assets_IsRPMod( u ) ? "at next start" : "ready", color = apGreen;
		else if ( !can )
			state = "with the Launcher", color = apFaint;
		else if ( !u.why.empty() )
			state = "failed", color = apRed;
		else
			state = u.have ? "update" : "new", color = u.have ? apYellow : apDim;
		if ( can )
			AP_Tick( x + 5, ry, ( *apTicked )[i] ? qtrue : qfalse );
		AP_Text( x + 20, ry, 70, u.showPriority.c_str(), can ? apWhite : apFaint );
		AP_Text( x + 92, ry, 84, state, color );
		AP_Text( x + 180, ry, 56, CL_Assets_Size( u.size ), can ? apWhite : apFaint );
		AP_Text( x + 240, ry, rowW - 244, u.showPath.c_str(), can ? apWhite : apFaint );
		if ( can && !busy && AP_Clicked( x, ry, rowW, AP_ROW_H ) ) {
			const bool on = !( *apTicked )[i];

			( *apTicked )[i] = on;
			for ( size_t j = 0; CL_Assets_Together( u ) && j < list.size(); j++ ) {
				if ( CL_Assets_Together( list[j] ) && CL_Assets_CanGet( list[j] ) )
					( *apTicked )[j] = on;
			}
		}
	}
}

static void AP_EndDraw( void ) {
	ap.click = qfalse;
	ap.wheel = 0;
	re->SetColor( NULL );
	re->DrawStretchPic( ap.cursorX, ap.cursorY, 24, 24, 0, 0, 1, 1, cls.cursorShader );
}

/*
===============================================================================

A server's map that isn't here

===============================================================================
*/

void CL_AssetPanel_MapWanted( const char *mapname ) {
	const char *info = cl.gameState.stringData + cl.gameState.stringOffsets[CS_SYSTEMINFO];

	apMap.wanted = qfalse;
	if ( com_sv_running->integer || clc.demoplaying || !Cvar_VariableIntegerValue( "cl_assetUpdate" ) || FS_ReadFile( mapname, NULL ) > 0 )
		return;
	Q_strncpyz( apMap.map, mapname, sizeof( apMap.map ) );
	Q_strncpyz( apMap.paks, Info_ValueForKey( info, "sv_referencedPakNames" ), sizeof( apMap.paks ) );
	Q_strncpyz( apMap.server, cls.servername, sizeof( apMap.server ) );
	apMap.wanted = qtrue;
}

// a name's letters and numbers alone, to compare a map's with a pk3's
static std::string AP_Bare( const char *name ) {
	std::string out;

	for ( const char *p = COM_SkipPath( (char *)name ); *p && *p != '.'; p++ ) {
		if ( isalnum( (unsigned char)*p ) )
			out += (char)tolower( (unsigned char)*p );
	}
	return out;
}

static qboolean AP_Alike( const char *a, const char *b ) {
	const std::string x = AP_Bare( a ), y = AP_Bare( b );

	return (qboolean)( x.size() >= 4 && y.size() >= 4 && ( x.find( y ) != std::string::npos || y.find( x ) != std::string::npos ) );
}

// whether the server has this pk3 in use. Its folder there may be another than here
static qboolean AP_ServerHas( const assetUpdate_t &u ) {
	char token[MAX_QPATH];
	const char *p = apMap.paks;

	while ( *p ) {
		int len = 0;

		while ( *p == ' ' )
			p++;
		for ( ; *p && *p != ' '; p++ ) {
			if ( *p == '/' )
				len = 0;
			else if ( len < (int)sizeof( token ) - 5 )
				token[len++] = *p;
		}
		token[len] = '\0';
		Q_strcat( token, sizeof( token ), ".pk3" );
		if ( len && !Q_stricmp( token, u.name.c_str() ) )
			return qtrue;
	}
	return qfalse;
}

// those of the list the map is in: the server's own of the map's name, or else all the server has in use, or
// else (*sure false) any of that name
static std::vector<int> AP_MapFrom( const std::vector<assetUpdate_t> &list, qboolean *sure ) {
	std::vector<int> both, server, name;

	for ( size_t i = 0; i < list.size(); i++ ) {
		const qboolean has = AP_ServerHas( list[i] ), alike = AP_Alike( apMap.map, list[i].name.c_str() );

		if ( CL_Assets_Together( list[i] ) )
			continue;
		if ( has && alike )
			both.push_back( (int)i );
		if ( has )
			server.push_back( (int)i );
		if ( alike )
			name.push_back( (int)i );
	}
	*sure = (qboolean)( !both.empty() || !server.empty() );
	return !both.empty() ? both : !server.empty() ? server : name;
}

// whether the game reads its folder: JEDI only when it was started with it
static qboolean AP_FolderRead( const assetUpdate_t &u ) {
	const char *dir = u.dir.c_str();

	return (qboolean)( !Q_stricmp( dir, BASEGAME ) || !Q_stricmp( dir, Cvar_VariableString( "fs_game" ) )
		|| !Q_stricmp( dir, Cvar_VariableString( "fs_basegame" ) ) || !Q_stricmp( dir, Cvar_VariableString( "fs_forcegame" ) ) );
}

static const char *AP_FolderHint( const assetUpdate_t &u ) {
	const std::string dir = Asset_ShowText( u.dir, 40 );

	return va( "Your game doesn't read the %s folder: start it with +set fs_basegame %s", dir.c_str(), dir.c_str() );
}

static void AP_Rejoin( void ) {
	const char *safe = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.:-_[]";
	const qboolean ok = (qboolean)( apMap.server[0] && strspn( apMap.server, safe ) == strlen( apMap.server ) );

	CL_AssetPanel_Close();
	if ( ok )
		Cbuf_AddText( va( "connect \"%s\"\n", apMap.server ) );
}

void CL_AssetPanel_Frame( void ) {
	assetStatus_t now;
	qboolean getting, sure;

	if ( !apMap.wanted && !apMap.shown )
		return;
	// another server, or a map that loaded after all
	if ( cls.state > CA_DISCONNECTED ) {
		if ( cls.state == CA_ACTIVE )
			apMap.wanted = qfalse;
		if ( apMap.shown )
			CL_AssetPanel_Close();
		return;
	}
	if ( cls.state != CA_DISCONNECTED || !cls.uiStarted || !cls.rendererStarted )
		return;
	if ( apMap.wanted ) {
		apMap.wanted = qfalse;
		if ( ap.open )
			CL_AssetPanel_Close();
		AP_Open();
		apMap.shown = qtrue;
		apMap.rejoin = apMap.here = qfalse;
		apMap.nextLook = 0;
		if ( !CL_Assets_Now( now, &getting ) && ( now.state != ASSETS_READY || AP_MapFrom( CL_Assets_List(), &sure ).empty() ) )
			CL_Assets_Check();
	}
	if ( cls.realtime >= apMap.nextLook ) {
		apMap.here = (qboolean)( FS_ReadFile( apMap.map, NULL ) > 0 );
		apMap.nextLook = cls.realtime + 250;
	}
	if ( !apMap.rejoin )
		return;
	if ( apMap.here ) {
		AP_Rejoin();
	} else if ( CL_Assets_Now( now, &getting ) ) {
		apMap.gotTime = cls.realtime;
	} else if ( cls.realtime - apMap.gotTime > 3000 ) {
		apMap.rejoin = qfalse;		// it failed, was stopped, or the map isn't in it
	}
}

static void AP_DrawMap( const std::vector<assetUpdate_t> &list, const assetStatus_t &now, qboolean busy, qboolean getting ) {
	const float bx = 90, by = 130, bw = 460, bh = 170, x = bx + 12, w = bw - 24;
	static const vec4_t behind = { 0.0f, 0.0f, 0.02f, 0.9f };
	char map[MAX_QPATH];
	std::vector<int> from, get;
	qboolean sure = qfalse, waiting = qfalse, read = qtrue;
	const float *color;
	const char *text;
	int64_t bytes = 0;
	float y = by + 8, done;

	from = AP_MapFrom( list, &sure );
	for ( size_t i = 0; i < from.size(); i++ ) {
		waiting = (qboolean)( waiting || list[from[i]].staged );
		if ( !AP_FolderRead( list[from[i]] ) )
			read = qfalse;
		if ( !CL_Assets_CanGet( list[from[i]] ) )
			continue;
		get.push_back( from[i] );
		bytes += Q_max( (int64_t)0, list[from[i]].size );
	}

	COM_StripExtension( apMap.map + ( !Q_stricmpn( apMap.map, "maps/", 5 ) ? 5 : 0 ), map, sizeof( map ) );

	// over the game's own box that says the map couldn't be loaded
	AP_Fill( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, behind );
	AP_Box( bx, by, bw, bh, apPanel );
	AP_Text( x, y, w - 90, "You don't have this server's map", apWhite );
	if ( AP_Button( bx + bw - 90, y - 2, 80, "Close (Esc)", qfalse, qtrue ) ) {
		CL_AssetPanel_Close();
		return;
	}
	y += AP_CTRL_H + AP_GAP;
	AP_Text( x, y, w, va( "%s, on %s", Asset_ShowText( map, 60 ).c_str(), Asset_ShowText( apMap.server, 60 ).c_str() ), apYellow );
	y += AP_ROW_H + 8;

	// which it's in
	if ( apMap.here ) {
		AP_Text( x, y, w, "It's installed now", apGreen );
	} else if ( from.empty() ) {
		if ( !busy && now.state == ASSETS_READY ) {
			AP_Text( x, y, w, "It isn't in RPMod's list of assets under its name. Ask on the server where to get it,", apDim );
			AP_Text( x, y + AP_ROW_H, w, "or look through the list: it can be in a pk3 of another name, or an Unofficial one", apDim );
		}
	} else {
		AP_Text( x, y, w, sure ? "RPMod has it:" : "RPMod has one of that name, most likely it:", apDim );
		for ( size_t i = 0; i < from.size() && i < 3; i++ ) {
			const assetUpdate_t &u = list[from[i]];

			y += AP_ROW_H;
			if ( i == 2 && from.size() > 3 )
				AP_Text( x + 10, y, w - 10, va( "and %i more", (int)from.size() - 2 ), apWhite );
			else
				AP_Text( x + 10, y, w - 10, !u.why.empty() ? va( "%s: %s", u.showPath.c_str(), u.why.c_str() )
					: va( "%s, %s%s", u.showPath.c_str(), CL_Assets_Size( u.size ), u.staged ? CL_Assets_IsRPMod( u ) ? ": start the game again to finish" : ": Use them now in /" AP_CMD
					: u.installed ? ": downloaded" : CL_Assets_CanGet( u ) ? "" : ": only the RPMod Launcher can get it" ), !u.why.empty() ? apRed : apWhite );
		}
	}

	if ( !apMap.here && !read )
		for ( size_t i = 0; i < from.size(); i++ ) {
			if ( AP_FolderRead( list[from[i]] ) )
				continue;
			AP_Text( x, y + AP_ROW_H, w, AP_FolderHint( list[from[i]] ), apYellow );
			break;
		}

	// how far it is
	y = by + bh - 2 * AP_CTRL_H - AP_GAP - 14;
	text = AP_State( now, busy, getting, list, &done, &color );
	if ( done >= 0.0f ) {
		AP_Box( x, y, w, AP_CTRL_H, apLight );
		AP_Fill( x + 1, y + 1, ( w - 2 ) * done, AP_CTRL_H - 2, apLit );
	}
	if ( busy || now.state != ASSETS_READY )
		AP_Text( x + 6, y + 2, w - 12, text, color );

	y = by + bh - AP_CTRL_H - 8;
	if ( AP_Button( x, y, 120, "All the updates", qfalse, qtrue ) )
		apMap.shown = apMap.rejoin = qfalse;
	if ( busy ) {
		if ( AP_Button( bx + bw - 212, y, 200, apMap.rejoin ? "Cancel (rejoins when it's done)" : "Cancel", qfalse, qtrue ) ) {
			apMap.rejoin = qfalse;
			CL_Assets_Cancel();
		}
	} else if ( apMap.here ) {
		if ( AP_Button( bx + bw - 212, y, 200, "Rejoin", qtrue, qtrue ) )
			AP_Rejoin();
	} else if ( now.state != ASSETS_READY ) {
		if ( AP_Button( bx + bw - 212, y, 200, "Check for it", qtrue, qtrue ) )
			CL_Assets_Check();
	} else if ( !get.empty() && !waiting && AP_Button( bx + bw - 212, y, 200, va( read ? "Download and rejoin, %s" : "Download, %s", CL_Assets_Size( bytes ) ), qtrue,
		(qboolean)!apMap.rejoin ) ) {
		apMap.rejoin = read;
		apMap.gotTime = cls.realtime;
		CL_Assets_Get( get );
	}
}

void CL_AssetPanel_Draw( void ) {
	const float x = AP_X + 10, w = AP_W - 20;
	const std::vector<assetUpdate_t> &list = CL_Assets_List();
	const qboolean on = (qboolean)( Cvar_VariableIntegerValue( "cl_assetUpdate" ) != 0 );
	assetStatus_t now;
	qboolean busy, getting;
	const float *color;
	const char *text;
	float y = AP_Y + 6, done;
	int hover = -1, picked = 0, can = 0, waiting = 0, ready = 0;
	int64_t bytes = 0;

	if ( !ap.open )
		return;
	if ( !( Key_GetCatcher() & KEYCATCH_FEEDBACK ) ) {
		ap.open = apMap.shown = apMap.rejoin = qfalse;
		return;
	}
	ap.font = re->RegisterFont( "arialnb" );
	if ( !ap.font )
		ap.font = cls.menuFont;
	busy = CL_Assets_Now( now, &getting );
	AP_NewList( list );
	if ( apMap.shown ) {
		AP_DrawMap( list, now, busy, getting );
		if ( ap.open )
			AP_EndDraw();
		return;
	}

	AP_Box( AP_X, AP_Y, AP_W, AP_H, apPanel );
	AP_Text( x, y, 200, "Asset updates", apWhite );
	if ( AP_Button( AP_X + AP_W - 90, y - 2, 80, "Close (Esc)", qfalse, qtrue ) ) {
		CL_AssetPanel_Close();
		return;
	}
	y += AP_CTRL_H + AP_GAP + 2;

	// the check, or stopping what's going on; and how far it is
	if ( !on ) {
		if ( AP_Button( x, y, 110, "Turn it on", qfalse, qtrue ) )
			Cvar_Set( "cl_assetUpdate", "1" );
		text = "Turned off (cl_assetUpdate 0)", color = apDim, done = -1.0f;
	} else {
		if ( busy && AP_Button( x, y, 110, "Cancel", qfalse, qtrue ) )
			CL_Assets_Cancel();
		else if ( !busy && AP_Button( x, y, 110, "Check for updates", (qboolean)( now.state != ASSETS_READY ), qtrue ) )
			CL_Assets_Check();
		text = AP_State( now, busy, getting, list, &done, &color );
	}
	if ( done >= 0.0f ) {
		AP_Box( x + 120, y, w - 120, AP_CTRL_H, apLight );
		AP_Fill( x + 121, y + 1, ( w - 122 ) * done, AP_CTRL_H - 2, apLit );
	}
	AP_Text( x + 126, y + 2, w - 132, text, color );
	y += AP_CTRL_H + AP_GAP + 3;

	AP_DrawList( x, y, w, list, now, getting, busy, &hover );
	y += AP_ROWS * AP_ROW_H + 2 + 4;

	for ( size_t i = 0; i < list.size(); i++ ) {
		waiting += list[i].staged ? 1 : 0;
		ready += list[i].staged && !CL_Assets_IsRPMod( list[i] ) ? 1 : 0;
		if ( !CL_Assets_CanGet( list[i] ) )
			continue;
		can++;
		if ( ( *apTicked )[i] ) {
			picked++;
			bytes += Q_max( (int64_t)0, list[i].size );
		}
	}
	// the one under the mouse: what it is, and what went wrong with it
	if ( hover >= 0 ) {
		const assetUpdate_t &u = list[hover];

		AP_Text( x, y, w, u.showTitle.empty() ? u.showPath.c_str() : u.showTitle.c_str(), apWhite );
		if ( !u.why.empty() )
			AP_Text( x, y + AP_ROW_H, w, va( "Not downloaded: %s", u.why.c_str() ), apRed );
		else if ( CL_Assets_Together( u ) && CL_Assets_CanGet( u ) )
			AP_Text( x, y + AP_ROW_H, w, "RPMod's own files go together", apDim );
		else if ( !AP_FolderRead( u ) )
			AP_Text( x, y + AP_ROW_H, w, AP_FolderHint( u ), apYellow );
	}
	y += 2 * AP_ROW_H + 4;

	// what to get
	if ( AP_Button( x, y, 60, "Tick all", qfalse, (qboolean)( can && !busy ) ) || AP_Button( x + 64, y, 60, "Untick all", qfalse, (qboolean)( picked && !busy ) ) ) {
		const bool all = ap.clickX < x + 62;

		for ( size_t i = 0; i < list.size(); i++ )
			( *apTicked )[i] = all && CL_Assets_CanGet( list[i] );
	}
	if ( AP_Button( x + w - 200, y, 200, picked ? va( "Download %i, %s", picked, CL_Assets_Size( bytes ) ) : "Download", qtrue, (qboolean)( picked && !busy && on ) ) ) {
		std::vector<int> get;

		for ( size_t i = 0; i < list.size(); i++ ) {
			if ( ( *apTicked )[i] && CL_Assets_CanGet( list[i] ) )
				get.push_back( (int)i );
		}
		CL_Assets_Get( get );
	}
	y += AP_CTRL_H + AP_GAP + 2;

	// those that can be used while the game runs, then those kept for the next start
	if ( ready && !busy ) {
		AP_Text( x, y + 2, w - 210, FS_ServerIsPure() ? "This server only takes its own pk3s: used once you leave it" : va( "%i ready. The graphics are loaded again, a few seconds", ready ), apGreen );
		if ( AP_Button( x + w - 200, y, 200, "Use them now", qtrue, (qboolean)!FS_ServerIsPure() ) ) {
			Cbuf_AddText( "loadpk3\n" );
			CL_AssetPanel_Close();
		}
	} else if ( waiting && !busy ) {
		AP_Text( x, y + 2, w - 210, va( "%i downloaded: start the game again to finish", waiting ), apGreen );
		if ( AP_Button( x + w - 200, y, 200, !ap.quitAsked ? "Quit the game" : cls.state > CA_DISCONNECTED ? "Leave the server and quit?" : "Quit now?", ap.quitAsked, qtrue ) ) {
			if ( ap.quitAsked )
				Cbuf_AddText( "quit\n" );
			ap.quitAsked = (qboolean)!ap.quitAsked;
		}
	}
	y += AP_CTRL_H + AP_GAP;

	AP_Setting( x, y, "Check as the game starts", "cl_assetUpdateAutoCheck" );
	AP_Setting( x + 170, y, "List Unofficial ones too (at the next check)", "cl_assetUpdateUnofficial" );

	if ( ap.click )
		ap.quitAsked = qfalse;
	AP_EndDraw();
}

// a line on the main menu, at the bottom or, that one taken by cl_update.cpp, over the menu's Exit: what the last check found, or what's waiting
void CL_AssetPanel_DrawNotice( qboolean lineTaken ) {
	const std::vector<assetUpdate_t> &list = CL_Assets_List();
	int can = 0, waiting = 0;
	const char *text;
	qhandle_t font;
	assetStatus_t now;
	qboolean getting;

	if ( ap.open || cls.state != CA_DISCONNECTED || !Cvar_VariableIntegerValue( "cl_assetUpdate" ) )
		return;
	if ( CL_Assets_Now( now, &getting ) ) {
		if ( !getting )
			return;
		text = va( "RPMod's assets: downloading, %i%%", now.bytes > 0 ? (int)Com_Clamp( 0, 100, (float)( (double)now.bytesDone * 100.0 / (double)now.bytes ) ) : 0 );
	} else {
		for ( size_t i = 0; i < list.size(); i++ ) {
			can += CL_Assets_CanGet( list[i] ) ? 1 : 0;
			waiting += list[i].staged && CL_Assets_IsRPMod( list[i] ) ? 1 : 0;
		}
		if ( waiting )
			text = va( "RPMod's assets: %i downloaded, start the game again to finish", waiting );
		else if ( can )
			text = va( "RPMod has %i new or updated asset%s: /" AP_CMD " in the console shows them", can, can == 1 ? "" : "s" );
		else
			return;
	}
	font = re->RegisterFont( "arialnb" );
	if ( !font )
		return;
	re->Font_DrawString( (int)( ( SCREEN_WIDTH - re->Font_StrLenPixels( text, font, 0.6f ) ) * 0.5f ), SCREEN_HEIGHT - ( lineTaken ? 46 : 12 ), text, apYellow, font | STYLE_DROPSHADOW, -1, 0.6f );
}

/*
===============================================================================

Input

===============================================================================
*/

void CL_AssetPanel_KeyEvent( int key ) {
	switch ( key ) {
	case A_MOUSE1:
		if ( cls.realtime - ap.openTime < AP_SETTLE_MS )
			return;
		ap.click = qtrue;
		ap.clickX = ap.cursorX;
		ap.clickY = ap.cursorY;
		return;
	case A_MWHEELUP:
		ap.wheel--;
		return;
	case A_MWHEELDOWN:
		ap.wheel++;
		return;
	default:
		return;
	}
}

void CL_AssetPanel_MouseEvent( int dx, int dy ) {
	ap.cursorX = Com_Clamp( 0, SCREEN_WIDTH, ap.cursorX + dx );
	ap.cursorY = Com_Clamp( 0, SCREEN_HEIGHT, ap.cursorY + dy );
}
