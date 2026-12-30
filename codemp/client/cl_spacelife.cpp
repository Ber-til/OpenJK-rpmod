/*
===========================================================================
Copyright (C) 2026 OpenJK-rpmod contributors

This file is part of the OpenJK-rpmod source code.

OpenJK-rpmod is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as published
by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

// cl_spacelife.cpp -- OpenJK-rpmod: life in space, through C1B3R (spacecomms.py, spaceevents.py)
//
// Talking: Y opens a line to the sector (everyone flying there, on any server) or, after a hail is
// answered, to the ship linked with ours (Tab switches). Hails: /space hail calls the ship in the target
// box; its pilot gets a card (F1 answer, F2 turn down). Landing: near a planet an admin linked to a game
// server, F lands, and the game connects there. Markers (MARKS): distress signals, convoys, the ship's
// waypoint, drawn on the radar, the sector map and in space with the sector's beacons. Traffic and
// admins' NPCs come and go by hyperspace: a flash where they do.

#include "cl_space.h"
#include "cl_space_local.h"
#include "cl_presence.h"
#include "cl_widgets.h"
#include <string>
#include <vector>

#define SL_LINES		8			// messages shown
#define SL_LINE_MS		15000		// each shown this long, then fading
#define SL_HAIL_MS		30000		// a hail can be answered this long
#define SL_FLASH_MS		900
#define SL_LAND_FADE_MS	2000
#define SL_TEXT			200
#define SL_SCAN_MS		3000		// G held this long on a target: scanned
#define SL_CARD_MS		20000		// and its card shown this long

typedef enum { SL_SECTOR, SL_LINK, SL_NEWS, SL_INFO, SL_WING } slKind_t;
typedef enum { SL_TO_SECTOR, SL_TO_LINK, SL_TO_WING } slTo_t;

typedef struct {
	std::string	text;
	slKind_t	kind;
	int			time;
} slLine_t;

typedef struct {
	int			kind;				// 1 distress, 2 convoy, 3 waypoint
	int			id;
	vec3_t		pos;
	vec3_t		color;
	std::string	name;
} slMark_t;

typedef struct {
	vec3_t		pos;
	int			born;
	qboolean	in;					// out of hyperspace (else into it)
} slFlash_t;

typedef struct {
	httpRequest_t	req;
	std::string		what;			// said when it's done
} slAsk_t;

static struct {
	std::vector<slLine_t>	lines;
	qboolean	typing;
	qboolean	skipChar;			// the Y that opened it isn't typed
	char		text[SL_TEXT];
	slTo_t		to;					// where the line goes

	int			linkId;				// the ship linked with ours, 0 none
	std::string	linkName;
	int			hailFrom;			// a hail for us: from this ship, 0 none
	std::string	hailName;
	int			hailAt;

	std::vector<slMark_t>	marks;
	std::vector<slFlash_t>	flashes;

	int			landNum;			// the planet we're near that's landed on, 0 none
	std::string	landName, landServer, landPlace;
	int			landingAt;			// landed: the fade's start, then connect
	std::string	landingTo;

	// our wing: its leader's ship id (0: none), and who's in it (leader first)
	int			wingLeader;
	std::vector<std::pair<int, std::string>>	wing;
	int			inviteFrom;			// an invite into that ship's wing, 0 none
	std::string	inviteName;
	int			inviteAt;

	// scanning: G held on scanId since scanStart; begin asked, finish asked; the last scan's lines
	int			scanId, scanStart;
	qboolean	scanFinishing;
	std::vector<std::string>	scanCard;
	std::string	scanTitle;
	int			scanCardId, scanCardAt;		// whose card, shown since
	qboolean	piloting;					// last frame: at a ship's helm

	slAsk_t		say, hail, answer, land, waypoint, event, wingAsk, scanBegin, scanFinish;
	sfxHandle_t	sHyperIn, sHyperOut, sHail;
	qboolean	registered;
} sl;

static const vec4_t slWhite = { 1.0f, 1.0f, 1.0f, 0.95f }, slDim = { 0.7f, 0.8f, 0.9f, 0.85f };
static const vec4_t slSector = { 0.75f, 0.9f, 1.0f, 0.95f }, slLink = { 0.55f, 1.0f, 0.65f, 0.95f };
static const vec4_t slNews = { 1.0f, 0.8f, 0.35f, 0.95f }, slCyan = { 0.3f, 0.85f, 1.0f, 0.95f };
static const vec4_t slWing = { 1.0f, 0.72f, 0.2f, 0.95f };

static void SL_Line( slKind_t kind, const char *text ) {
	slLine_t l;

	l.text = text;
	l.kind = kind;
	l.time = cls.realtime;
	sl.lines.push_back( l );
	if ( sl.lines.size() > 32 )
		sl.lines.erase( sl.lines.begin() );
	Com_Printf( "space: %s\n", text );
	if ( kind != SL_INFO )
		CL_ChatLog_Space( text );
}

static void SL_Register( void ) {
	if ( sl.registered )
		return;
	sl.registered = qtrue;
	sl.sHyperIn = S_RegisterSound( "sound/vehicles/common/hyperend.mp3" );
	sl.sHyperOut = S_RegisterSound( "sound/vehicles/common/hyperstartreb.wav" );
	sl.sHail = S_RegisterSound( "sound/interface/secret_area.mp3" );
}

/*
===============================================================================

Asking C1B3R

===============================================================================
*/

static qboolean SL_Post( slAsk_t &a, const char *path, const std::string &fields, const char *what ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session ) {
		SL_Line( SL_INFO, "not connected to C1B3R" );
		return qfalse;
	}
	if ( a.req.state == HTTP_BUSY ) {
		SL_Line( SL_INFO, "a moment: still asking C1B3R" );
		return qfalse;
	}
	CL_Presence_Json( body, session );
	body += fields;
	body += "}";
	a.what = what ? what : "";
	return CL_Presence_Post( &a.req, path, body );
}

// C1B3R's answer: said when it's done (what), or why not
static qboolean SL_Answered( slAsk_t &a ) {
	char why[160];

	if ( !HTTP_Poll( &a.req ) )
		return qfalse;
	if ( a.req.status == 200 && !strncmp( a.req.answer, "ok", 2 ) ) {
		if ( !a.what.empty() )
			SL_Line( SL_INFO, a.what.c_str() );
		return qtrue;
	}
	Q_strncpyz( why, a.req.answer[0] ? a.req.answer : "C1B3R didn't answer", sizeof( why ) );
	if ( strchr( why, '\n' ) )
		*strchr( why, '\n' ) = '\0';
	SL_Line( SL_INFO, va( "not done: %s", why ) );
	return qfalse;
}

static void SL_Say( const char *text, slTo_t to ) {
	std::string f = ",\"channel\":";

	if ( !text[0] )
		return;
	if ( to == SL_TO_LINK && !sl.linkId ) {
		SL_Line( SL_INFO, "not linked to a ship: hail one first (T to target it, then /space hail)" );
		return;
	}
	if ( to == SL_TO_WING && !sl.wingLeader ) {
		SL_Line( SL_INFO, "not in a wing: /space wing invite (on your target) makes one" );
		return;
	}
	CL_Presence_Json( f, to == SL_TO_LINK ? "link" : to == SL_TO_WING ? "wing" : "sector" );
	f += ",\"text\":";
	CL_Presence_Json( f, text );
	SL_Post( sl.say, "/v2/space/say", f, NULL );
}

static void SL_Hail( void ) {
	const int id = CL_Space_TargetId();

	if ( id <= 0 ) {
		SL_Line( SL_INFO, va( "target a ship first (%s), then hail it", SPK_Name( SPK_TARGET ) ) );
		return;
	}
	if ( SL_Post( sl.hail, "/v2/space/hail", va( ",\"id\":%i", id ), NULL ) )
		SL_Line( SL_INFO, va( "hailing %s...", SPB_OtherName( id ) ) );
}

static void SL_Answer( const char *answer ) {
	if ( !Q_stricmp( answer, "end" ) ) {
		SL_Post( sl.answer, "/v2/space/answer", ",\"answer\":\"end\"", NULL );
		return;
	}
	if ( !sl.hailFrom ) {
		SL_Line( SL_INFO, "no hail to answer" );
		return;
	}
	SL_Post( sl.answer, "/v2/space/answer", va( ",\"id\":%i,\"answer\":\"%s\"", sl.hailFrom, !Q_stricmp( answer, "yes" ) ? "yes" : "no" ),
		!Q_stricmp( answer, "yes" ) ? NULL : "hail turned down" );
	sl.hailFrom = 0;
}

static void SL_Land( void ) {
	if ( !sl.landNum )
		return;
	if ( SL_Post( sl.land, "/v2/space/touchdown", va( ",\"planet\":%i", sl.landNum ), NULL ) )
		SL_Line( SL_INFO, va( "asking to land on %s...", sl.landName.c_str() ) );
}

void CL_SpaceLife_Event( const char *what, const char *ship, int count, const char *mode, int at, int to, float minutes, const char *name ) {
	std::string f = ",\"action\":";

	if ( !CL_RpAdmin_Allow( "Space events", "space" ) )
		return;
	CL_Presence_Json( f, what );
	if ( ship && ship[0] ) {
		f += ",\"ship\":";
		CL_Presence_Json( f, ship );
	}
	if ( count > 0 )
		f += va( ",\"count\":%i", count );
	if ( mode && mode[0] ) {
		f += ",\"mode\":";
		CL_Presence_Json( f, mode );
	}
	if ( at > 0 )
		f += va( ",\"beacon\":%i", at );
	if ( to > 0 )
		f += va( ",\"to\":%i", to );
	if ( minutes > 0.0f )
		f += va( ",\"minutes\":%g", minutes );
	if ( name && name[0] ) {
		f += ",\"name\":";
		CL_Presence_Json( f, name );
	}
	SL_Post( sl.event, "/v2/space/event", f, !Q_stricmp( what, "clear" ) ? "the sector's events ended" : va( "%s started", what ) );
}

static void SL_ScanBegin( void ) {
	const int id = CL_Space_TargetId();

	if ( id <= 0 ) {
		SL_Line( SL_INFO, va( "target a ship first (%s), then hold %s to scan it", SPK_Name( SPK_TARGET ), SPK_Name( SPK_SCAN ) ) );
		return;
	}
	if ( SL_Post( sl.scanBegin, "/v2/space/scan", va( ",\"id\":%i,\"step\":\"begin\"", id ), NULL ) ) {
		sl.scanId = id;
		sl.scanStart = cls.realtime;
		sl.scanFinishing = qfalse;
	}
}

static void SL_Wing( const char *action, int id ) {
	SL_Post( sl.wingAsk, "/v2/space/wing", va( ",\"action\":\"%s\"%s", action, id > 0 ? va( ",\"id\":%i", id ) : "" ),
		!Q_stricmp( action, "invite" ) ? va( "wing invite sent to %s", SPB_OtherName( id ) ) : NULL );
}

qboolean CL_SpaceLife_Wingmate( int id ) {
	if ( !sl.wingLeader || id == SPB_OwnId() )
		return qfalse;
	for ( const auto &m : sl.wing )
		if ( m.first == id )
			return qtrue;
	return qfalse;
}

int CL_SpaceLife_Leader( void ) {
	return sl.wingLeader && sl.wingLeader != SPB_OwnId() ? sl.wingLeader : 0;
}

// our slot in the wing: behind and beside the leader, by our place in it (left, right, further back)
qboolean CL_SpaceLife_FollowSlot( vec3_t at, float *speed ) {
	vec3_t pos, ang, fwd, right;
	const int lead = CL_SpaceLife_Leader();
	int place = 0;

	if ( !lead || !SPB_OtherPose( lead, pos, ang, speed ) )
		return qfalse;
	for ( size_t i = 0; i < sl.wing.size(); i++ )
		if ( sl.wing[i].first == SPB_OwnId() )
			place = (int)i;
	if ( place < 1 )
		place = 1;
	{
		const float r = SPB_Radius() * 1.5f, rank = (float)( ( place + 1 ) / 2 ), side = place % 2 ? -1.0f : 1.0f;
		const vec3_t flat = { 0.0f, ang[YAW], 0.0f };

		AngleVectors( flat, fwd, right, NULL );
		AngleVectors( ang, fwd, NULL, NULL );
		for ( int k = 0; k < 3; k++ )
			at[k] = pos[k] - fwd[k] * r * 3.0f * rank + right[k] * side * r * 2.5f * rank;
	}
	return qtrue;
}

/*
===============================================================================

What C1B3R tells: cmd:space/<kind>/<a>: <message>

===============================================================================
*/

// "a|b|c" split into up to max fields
// a ship and its pilot: "Red Five (Wedge)", or once when they're the same (a public ship's is its pilot's)
static std::string SL_Who( const std::string &ship, const std::string &pilot ) {
	return pilot.empty() || pilot == ship ? ship : ship + " (" + pilot + ")";
}

static int SL_Fields( const char *message, std::string *out, int max ) {
	int n = 0;
	std::string cur;

	for ( const char *p = message; ; p++ ) {
		if ( !*p || ( *p == '|' && n < max - 1 ) ) {
			out[n++] = cur;
			cur.clear();
			if ( !*p || n >= max )
				break;
			continue;
		}
		cur += *p;
	}
	return n;
}

void CL_SpaceLife_Hook( char **argv, int argc, const char *message ) {
	std::string f[3];

	if ( argc < 1 || CL_Presence_Replaying() )
		return;
	SL_Register();
	if ( !Q_stricmp( argv[0], "say" ) && argc >= 2 ) {
		// ship|name|text
		SL_Fields( message, f, 3 );
		const qboolean link = (qboolean)!Q_stricmp( argv[1], "link" ), wing = (qboolean)!Q_stricmp( argv[1], "wing" );

		SL_Line( link ? SL_LINK : wing ? SL_WING : SL_SECTOR, va( "%s%s^7: %s", link ? "[link] " : wing ? "[wing] " : "",
			f[1].empty() ? f[0].c_str() : f[1].c_str(), f[2].c_str() ) );
	} else if ( !Q_stricmp( argv[0], "hail" ) && argc >= 2 ) {
		SL_Fields( message, f, 2 );
		sl.hailFrom = atoi( argv[1] );
		sl.hailName = SL_Who( f[0], f[1] );
		sl.hailAt = cls.realtime;
		S_StartLocalSound( sl.sHail, CHAN_LOCAL_SOUND );
		SL_Line( SL_INFO, va( "%s is hailing you: F1 answer, F2 turn down", sl.hailName.c_str() ) );
	} else if ( !Q_stricmp( argv[0], "linked" ) && argc >= 2 ) {
		SL_Fields( message, f, 2 );
		sl.linkId = atoi( argv[1] );
		sl.linkName = f[0];
		sl.to = SL_TO_LINK;
		SL_Line( SL_LINK, va( "linked with %s: %s talks to them (Tab: the sector)", f[0].c_str(), SPK_Name( SPK_TALK ) ) );
	} else if ( !Q_stricmp( argv[0], "declined" ) ) {
		SL_Line( SL_INFO, va( "%s didn't answer the hail", message ) );
	} else if ( !Q_stricmp( argv[0], "unlinked" ) ) {
		sl.linkId = 0;
		if ( sl.to == SL_TO_LINK )
			sl.to = SL_TO_SECTOR;
		SL_Line( SL_LINK, va( "link ended: %s", message ) );
	} else if ( !Q_stricmp( argv[0], "winginvite" ) && argc >= 2 ) {
		SL_Fields( message, f, 2 );
		sl.inviteFrom = atoi( argv[1] );
		sl.inviteName = SL_Who( f[0], f[1] );
		sl.inviteAt = cls.realtime;
		S_StartLocalSound( sl.sHail, CHAN_LOCAL_SOUND );
		SL_Line( SL_WING, va( "%s invites you into their wing: F1 join, F2 no", sl.inviteName.c_str() ) );
	} else if ( !Q_stricmp( argv[0], "wing" ) && argc >= 2 ) {
		// the wing now: id,name;id,name;... (leader first); leader 0: we're out of it (the message says why)
		const int leader = atoi( argv[1] );
		const qboolean was = (qboolean)( sl.wingLeader != 0 );

		sl.wing.clear();
		if ( !leader ) {
			sl.wingLeader = 0;
			if ( SPB_Following() )
				SPB_Follow( qfalse );
			if ( sl.to == SL_TO_WING )
				sl.to = SL_TO_SECTOR;
			SL_Line( SL_WING, va( "out of the wing: %s", message ) );
			return;
		}
		for ( const char *p = message; *p; ) {
			const char *semi = strchr( p, ';' ), *end = semi ? semi : p + strlen( p ), *comma = strchr( p, ',' );

			if ( comma && comma < end )
				sl.wing.push_back( std::make_pair( atoi( p ), std::string( comma + 1, end - comma - 1 ) ) );
			p = semi ? semi + 1 : end;
		}
		sl.wingLeader = leader;
		if ( !was )
			SL_Line( SL_WING, va( "in %s's wing: Y then Tab talks to it, J follows the leader", sl.wing.empty() ? "a" : sl.wing[0].second.c_str() ) );
		else
			SL_Line( SL_WING, va( "the wing: %i ships, led by %s", (int)sl.wing.size(), sl.wing.empty() ? "?" : sl.wing[0].second.c_str() ) );
	} else if ( !Q_stricmp( argv[0], "scanned" ) && argc >= 2 ) {
		SL_Fields( message, f, 2 );
		S_StartLocalSound( sl.sHail, CHAN_LOCAL_SOUND );
		SL_Line( SL_NEWS, va( "You're being scanned by %s", SL_Who( f[0], f[1] ).c_str() ) );
	} else if ( !Q_stricmp( argv[0], "news" ) ) {
		SL_Line( SL_NEWS, message );
		S_StartLocalSound( sl.sHail, CHAN_LOCAL_SOUND );
	}
}

// MARKS: tick u32, count u8, then kind u8, id u16, pos 3f, colour 3 u8, name (u8 length + bytes)
void CL_SpaceLife_Marks( const uint8_t *q, int len ) {
	const uint8_t *end = q + len;
	int count;

	if ( len < 5 )
		return;
	count = q[4];
	q += 5;
	sl.marks.clear();
	for ( int i = 0; i < count && q + 18 <= end; i++ ) {
		slMark_t m;
		uint32_t u;

		m.kind = q[0];
		m.id = q[1] | q[2] << 8;
		for ( int k = 0; k < 3; k++ ) {
			u = (uint32_t)q[3 + k * 4] | (uint32_t)q[4 + k * 4] << 8 | (uint32_t)q[5 + k * 4] << 16 | (uint32_t)q[6 + k * 4] << 24;
			memcpy( &m.pos[k], &u, 4 );
			m.color[k] = q[15 + k] / 255.0f;
		}
		q += 18;
		if ( q + 1 + q[0] > end )
			break;
		m.name.assign( (const char *)q + 1, q[0] );
		q += 1 + q[0];
		sl.marks.push_back( m );
	}
}

void CL_SpaceLife_Hyper( const vec3_t pos, qboolean in ) {
	slFlash_t f;
	vec3_t me;

	SL_Register();
	VectorCopy( pos, f.pos );
	f.born = cls.realtime;
	f.in = in;
	sl.flashes.push_back( f );
	if ( SPB_OwnPos( me ) && Distance( me, pos ) < 9000.0f )
		S_StartLocalSound( in ? sl.sHyperIn : sl.sHyperOut, CHAN_AUTO );
}

void CL_SpaceLife_Ended( void ) {
	sl.linkId = sl.hailFrom = sl.inviteFrom = sl.wingLeader = sl.scanId = 0;
	sl.wing.clear();
	sl.scanCard.clear();
	sl.to = SL_TO_SECTOR;
	sl.typing = qfalse;
	sl.marks.clear();
	sl.flashes.clear();
	sl.landNum = 0;
}

/*
===============================================================================

Each frame: answers, the planet below, landing

===============================================================================
*/

void CL_SpaceLife_Frame( void ) {
	vec3_t pos, ang, axis[3];

	SL_Answered( sl.say );
	SL_Answered( sl.hail );
	SL_Answered( sl.answer );
	SL_Answered( sl.waypoint );
	SL_Answered( sl.event );
	SL_Answered( sl.wingAsk );
	// the helm left: the card with it (its key isn't ours any more), and a scan under way
	{
		const qboolean piloting = SPB_Pose( pos, ang, axis );

		if ( sl.piloting && !piloting ) {
			sl.scanCard.clear();
			sl.scanId = 0;
		}
		sl.piloting = piloting;
	}
	if ( HTTP_Poll( &sl.scanBegin.req ) && !( sl.scanBegin.req.status == 200 && !strncmp( sl.scanBegin.req.answer, "ok", 2 ) ) ) {
		char why[160];

		Q_strncpyz( why, sl.scanBegin.req.answer[0] ? sl.scanBegin.req.answer : "C1B3R didn't answer", sizeof( why ) );
		if ( strchr( why, '\n' ) )
			*strchr( why, '\n' ) = '\0';
		SL_Line( SL_INFO, va( "can't scan: %s", why ) );
		sl.scanId = 0;
	}
	// held long enough: what it is
	if ( sl.scanId && !sl.scanFinishing && cls.realtime - sl.scanStart >= SL_SCAN_MS ) {
		if ( CL_Space_TargetId() != sl.scanId ) {
			sl.scanId = 0;
			SL_Line( SL_INFO, "scan stopped: the target changed" );
		} else if ( SL_Post( sl.scanFinish, "/v2/space/scan", va( ",\"id\":%i,\"step\":\"finish\"", sl.scanId ), NULL ) ) {
			sl.scanFinishing = qtrue;
		}
	}
	// the card goes by itself, sooner when another ship's targeted
	if ( !sl.scanCard.empty() && ( cls.realtime - sl.scanCardAt >= SL_CARD_MS
		|| ( CL_Space_TargetId() > 0 && CL_Space_TargetId() != sl.scanCardId ) ) )
		sl.scanCard.clear();
	if ( HTTP_Poll( &sl.scanFinish.req ) ) {
		const int scanned = sl.scanId;

		sl.scanId = 0;
		sl.scanFinishing = qfalse;
		if ( !scanned ) {
			// the helm was left meanwhile: not shown
		} else if ( sl.scanFinish.req.status == 200 && !strncmp( sl.scanFinish.req.answer, "ok", 2 ) ) {
			// type, name, owner, hull, shield, aboard, fit <slot> <component> lines
			const char *p = strchr( sl.scanFinish.req.answer, '\n' );
			std::vector<std::string> fit;

			sl.scanCard.clear();
			sl.scanCardId = scanned;
			sl.scanCardAt = cls.realtime;
			sl.scanTitle = "Scan";
			while ( p && *++p ) {
				const char *end = strchr( p, '\n' );
				std::string line( p, end ? end - p : strlen( p ) ), key, val;
				const size_t tab = line.find( '\t' );

				p = end;
				if ( tab == std::string::npos )
					continue;
				key = line.substr( 0, tab );
				val = line.substr( tab + 1 );
				if ( key == "name" ) sl.scanTitle = "Scan: " + val;
				else if ( key == "type" ) sl.scanCard.push_back( "Type: " + val );
				else if ( key == "owner" ) sl.scanCard.push_back( "Owner: " + ( val.empty() ? std::string( "unknown" ) : val ) );
				else if ( key == "hull" ) sl.scanCard.push_back( "Hull: " + val + "%" );
				else if ( key == "shield" ) sl.scanCard.push_back( "Shield: " + val + "%" );
				else if ( key == "aboard" ) sl.scanCard.push_back( "Aboard: " + ( val.empty() ? std::string( "no one" ) : val ) );
				else if ( key == "fit" ) {
					const size_t t2 = val.find( '\t' );

					fit.push_back( t2 == std::string::npos ? val : val.substr( 0, t2 ) + ": " + val.substr( t2 + 1 ) );
				}
			}
			if ( !fit.empty() ) {
				sl.scanCard.push_back( "Fitted:" );
				for ( const std::string &x : fit )
					sl.scanCard.push_back( "  " + x );
			}
			Com_Printf( "space: %s\n", sl.scanTitle.c_str() );
			for ( const std::string &x : sl.scanCard )
				Com_Printf( "  %s\n", x.c_str() );
		} else {
			char why[160];

			Q_strncpyz( why, sl.scanFinish.req.answer[0] ? sl.scanFinish.req.answer : "C1B3R didn't answer", sizeof( why ) );
			if ( strchr( why, '\n' ) )
				*strchr( why, '\n' ) = '\0';
			SL_Line( SL_INFO, va( "scan failed: %s", why ) );
		}
	}
	if ( sl.inviteFrom && cls.realtime - sl.inviteAt > SL_HAIL_MS )
		sl.inviteFrom = 0;
	if ( HTTP_Poll( &sl.land.req ) ) {
		if ( sl.land.req.status == 200 && !strncmp( sl.land.req.answer, "ok\t", 3 ) ) {
			// ok <server> <place> <planet>
			char server[128];
			const char *p = sl.land.req.answer + 3;
			int n = 0;

			while ( p[n] && p[n] != '\t' && p[n] != '\n' && n < (int)sizeof( server ) - 1 ) {
				server[n] = p[n];
				n++;
			}
			server[n] = '\0';
			sl.landingTo = server;
			sl.landingAt = cls.realtime;
			SL_Line( SL_INFO, va( "landing on %s%s%s", sl.landName.c_str(), sl.landPlace.empty() ? "" : ": ", sl.landPlace.c_str() ) );
		} else {
			char why[160];

			Q_strncpyz( why, sl.land.req.answer[0] ? sl.land.req.answer : "C1B3R didn't answer", sizeof( why ) );
			if ( strchr( why, '\n' ) )
				*strchr( why, '\n' ) = '\0';
			SL_Line( SL_INFO, va( "can't land: %s", why ) );
		}
	}
	// landed: after the fade, off the flight and to the server (the same one: just back on the ground)
	if ( sl.landingAt && cls.realtime - sl.landingAt > SL_LAND_FADE_MS ) {
		const std::string to = sl.landingTo;
		const qboolean same = (qboolean)( !Q_stricmp( to.c_str(), NET_AdrToString( &clc.serverAddress ) ) || !Q_stricmp( to.c_str(), cls.servername ) );

		sl.landingAt = 0;
		Cbuf_AddText( "space leave\n" );
		if ( !same && !to.empty() )
			Cbuf_AddText( va( "connect %s\n", to.c_str() ) );
	}
	if ( sl.hailFrom && cls.realtime - sl.hailAt > SL_HAIL_MS )
		sl.hailFrom = 0;
	while ( !sl.flashes.empty() && cls.realtime - sl.flashes[0].born > SL_FLASH_MS )
		sl.flashes.erase( sl.flashes.begin() );

	// a planet landed on, within reach: the prompt
	sl.landNum = 0;
	spSector_t *s = SPB_Sector();
	if ( s && SPB_FreeFlight() && SPB_Pose( pos, ang, axis ) && !sl.landingAt ) {
		float best = 1e30f;

		for ( const spThing_t &t : s->things ) {
			const float d = Distance( pos, t.pos ) - t.size * 1.15f;

			if ( t.kind == SPT_PLANET && !t.server.empty() && d < 300.0f && d < best ) {
				best = d;
				sl.landNum = t.num;
				sl.landName = t.name.empty() ? "the planet" : t.name;
				sl.landServer = t.server;
				sl.landPlace = t.place;
			}
		}
	}
}

/*
===============================================================================

Keys and typing

===============================================================================
*/

qboolean CL_SpaceLife_Typing( void ) {
	return sl.typing;
}

void CL_SpaceLife_Char( int ch ) {
	const size_t n = strlen( sl.text );

	if ( sl.skipChar ) {
		sl.skipChar = qfalse;
		return;
	}
	if ( ch >= 32 && ch < 127 && n + 1 < sizeof( sl.text ) ) {
		sl.text[n] = (char)ch;
		sl.text[n + 1] = '\0';
	}
}

// qtrue: the key was ours (not flown with)
qboolean CL_SpaceLife_Key( int key, qboolean down ) {
	if ( sl.typing ) {
		if ( !down )
			return qtrue;
		if ( key == A_ENTER || key == A_KP_ENTER ) {
			SL_Say( sl.text, sl.to );
			sl.text[0] = '\0';
			sl.typing = qfalse;
		} else if ( key == A_ESCAPE ) {
			sl.typing = qfalse;
		} else if ( key == A_TAB ) {
			// sector, link (when linked), wing (when in one), round again
			for ( int i = 0; i < 3; i++ ) {
				sl.to = (slTo_t)( ( sl.to + 1 ) % 3 );
				if ( sl.to == SL_TO_SECTOR || ( sl.to == SL_TO_LINK && sl.linkId ) || ( sl.to == SL_TO_WING && sl.wingLeader ) )
					break;
			}
		} else if ( key == A_BACKSPACE ) {
			const size_t n = strlen( sl.text );

			if ( n )
				sl.text[n - 1] = '\0';
		}
		sl.skipChar = qfalse;
		return qtrue;
	}
	if ( SPK_Is( key, SPK_SCAN ) ) {
		if ( SB_IsOpen() )
			return qfalse;		// building: G tilts the ghost
		if ( down && !sl.scanId )
			SL_ScanBegin();
		else if ( !down && sl.scanId && !sl.scanFinishing ) {
			sl.scanId = 0;
			SL_Line( SL_INFO, va( "scan stopped: hold %s for 3 seconds", SPK_Name( SPK_SCAN ) ) );
		}
		return qtrue;
	}
	if ( !down )
		return qfalse;
	if ( sl.scanCard.size() && SPK_Is( key, SPK_TARGET_NONE ) ) {
		sl.scanCard.clear();		// the card put away (Backspace also lets go of the target)
		return qfalse;
	}
	if ( SPK_Is( key, SPK_TALK ) && !CL_Space_BuildTyping() ) {
		sl.typing = qtrue;
		sl.skipChar = qtrue;
		sl.text[0] = '\0';
		return qtrue;
	}
	if ( sl.hailFrom && ( key == A_F1 || key == A_F2 ) ) {
		SL_Answer( key == A_F1 ? "yes" : "no" );
		return qtrue;
	}
	if ( sl.inviteFrom && ( key == A_F1 || key == A_F2 ) ) {
		if ( key == A_F1 )
			SL_Post( sl.wingAsk, "/v2/space/wing", va( ",\"action\":\"join\",\"id\":%i", sl.inviteFrom ), NULL );
		else
			SL_Line( SL_INFO, "wing invite turned down" );
		sl.inviteFrom = 0;
		return qtrue;
	}
	if ( sl.landNum && SPK_Is( key, SPK_DOCK ) ) {
		SL_Land();
		return qtrue;
	}
	return qfalse;
}

qboolean CL_SpaceLife_Escape( void ) {
	if ( !sl.typing )
		return qfalse;
	sl.typing = qfalse;
	return qtrue;
}

/*
===============================================================================

Drawn: the messages, the line typed, a hail, landing; markers on the radar, the map and in space

===============================================================================
*/

void CL_SpaceLife_Draw( void ) {
	float y = SCREEN_HEIGHT - 150;
	int shown = 0;

	// the newest at the bottom of the left column
	for ( int i = (int)sl.lines.size() - 1; i >= 0 && shown < SL_LINES; i-- ) {
		const slLine_t &l = sl.lines[i];
		const int age = cls.realtime - l.time;
		vec4_t c;

		if ( age > SL_LINE_MS + 2000 && !sl.typing )
			break;
		memcpy( c, l.kind == SL_LINK ? slLink : l.kind == SL_WING ? slWing : l.kind == SL_NEWS ? slNews : l.kind == SL_INFO ? slDim : slSector, sizeof( c ) );
		if ( !sl.typing && age > SL_LINE_MS )
			c[3] *= 1.0f - ( age - SL_LINE_MS ) / 2000.0f;
		WG_TypedText( 8, y, 300, l.text.c_str(), c, cls.menuFont, 0.5f, qfalse, qtrue );
		y -= 12;
		shown++;
	}
	if ( sl.typing ) {
		static const vec4_t back = { 0.0f, 0.05f, 0.1f, 0.75f };
		const char *to = sl.to == SL_TO_LINK ? va( "To %s:", sl.linkName.c_str() ) : sl.to == SL_TO_WING ? "To the wing:" : "To the sector:";

		SCR_FillRect( 6, SCREEN_HEIGHT - 136, 320, 14, back );
		WG_TypedText( 10, SCREEN_HEIGHT - 135, 316, va( "%s %s%s", to, sl.text, ( cls.realtime >> 8 ) & 1 ? "_" : " " ),
			sl.to == SL_TO_LINK ? slLink : sl.to == SL_TO_WING ? slWing : slSector, cls.menuFont, 0.5f, qfalse, qtrue );
		WG_TypedText( 10, SCREEN_HEIGHT - 121, 316, sl.linkId || sl.wingLeader ? "Enter send   Esc close   Tab: sector, link, wing" : "Enter send   Esc close",
			slDim, cls.menuFont, 0.4f, qfalse, qtrue );
	}
	if ( sl.hailFrom ) {
		static const vec4_t back = { 0.02f, 0.08f, 0.14f, 0.85f };
		const float w = 280, x = ( SCREEN_WIDTH - w ) * 0.5f, cy = 100;

		SCR_FillRect( x, cy, w, 44, back );
		SCR_FillRect( x, cy, w, 1, slCyan );
		SCR_FillRect( x, cy + 43, w, 1, slCyan );
		WG_TypedText( x, cy + 5, w, "Incoming transmission", slCyan, cls.menuFont, 0.55f, qtrue, qtrue );
		WG_TypedText( x, cy + 18, w, sl.hailName.c_str(), slWhite, cls.menuFont, 0.6f, qtrue, qtrue );
		WG_TypedText( x, cy + 31, w, va( "F1 answer   F2 turn down   (%i)", ( SL_HAIL_MS - ( cls.realtime - sl.hailAt ) ) / 1000 + 1 ),
			slDim, cls.menuFont, 0.45f, qtrue, qtrue );
	}
	if ( sl.inviteFrom && !sl.hailFrom ) {
		static const vec4_t back = { 0.12f, 0.08f, 0.02f, 0.85f };
		const float w = 280, x = ( SCREEN_WIDTH - w ) * 0.5f, cy = 100;

		SCR_FillRect( x, cy, w, 44, back );
		SCR_FillRect( x, cy, w, 1, slWing );
		SCR_FillRect( x, cy + 43, w, 1, slWing );
		WG_TypedText( x, cy + 5, w, "Wing invite", slWing, cls.menuFont, 0.55f, qtrue, qtrue );
		WG_TypedText( x, cy + 18, w, sl.inviteName.c_str(), slWhite, cls.menuFont, 0.6f, qtrue, qtrue );
		WG_TypedText( x, cy + 31, w, va( "F1 join   F2 no   (%i)", ( SL_HAIL_MS - ( cls.realtime - sl.inviteAt ) ) / 1000 + 1 ),
			slDim, cls.menuFont, 0.45f, qtrue, qtrue );
	}
	if ( sl.scanId ) {
		static const vec4_t back = { 0.0f, 0.05f, 0.1f, 0.7f };
		const float k = Com_Clamp( 0.0f, 1.0f, ( cls.realtime - sl.scanStart ) / (float)SL_SCAN_MS );

		SCR_FillRect( SCREEN_WIDTH * 0.5f - 60, SCREEN_HEIGHT * 0.5f + 92, 120, 6, back );
		SCR_FillRect( SCREEN_WIDTH * 0.5f - 60, SCREEN_HEIGHT * 0.5f + 92, 120 * k, 6, slCyan );
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 100, SCREEN_WIDTH, sl.scanFinishing ? "Scanned: reading..." : va( "Scanning: keep %s held", SPK_Name( SPK_SCAN ) ),
			slCyan, cls.menuFont, 0.45f, qtrue, qtrue );
	}
	if ( !sl.scanCard.empty() && !SB_IsOpen() ) {
		const float fade = Com_Clamp( 0.0f, 1.0f, ( SL_CARD_MS - ( cls.realtime - sl.scanCardAt ) ) / 1000.0f );
		const vec4_t back = { 0.02f, 0.05f, 0.1f, 0.85f * fade };
		const float x = 400, w = 232;
		float y = 82;		// under the target's panel
		vec4_t cyan, white, dim;

		VectorCopy4( slCyan, cyan );
		VectorCopy4( slWhite, white );
		VectorCopy4( slDim, dim );
		cyan[3] *= fade;
		white[3] *= fade;
		dim[3] *= fade;
		SCR_FillRect( x, y - 4, w, 32 + 12 * (float)sl.scanCard.size(), back );
		SCR_FillRect( x, y - 4, w, 1, cyan );
		WG_TypedText( x + 6, y, w - 12, sl.scanTitle.c_str(), cyan, cls.menuFont, 0.55f, qfalse, qtrue );
		y += 14;
		for ( const std::string &line : sl.scanCard ) {
			WG_TypedText( x + 6, y, w - 12, line.c_str(), white, cls.menuFont, 0.45f, qfalse, qtrue );
			y += 12;
		}
		WG_TypedText( x + 6, y + 1, w - 12, va( "%s: close", SPK_Name( SPK_TARGET_NONE ) ), dim, cls.menuFont, 0.4f, qfalse, qtrue );
	}
	if ( sl.wingLeader && !sl.typing ) {
		std::string names;

		for ( size_t i = 0; i < sl.wing.size(); i++ )
			names += ( i ? ", " : "" ) + sl.wing[i].second;
		WG_TypedText( 8, SCREEN_HEIGHT - 162 - 12 * SL_LINES, 300, va( "Wing: %s%s", names.c_str(), SPB_Following() ? "  (following)" : "" ),
			slWing, cls.menuFont, 0.42f, qfalse, qtrue );
	}
	if ( sl.landNum && !sl.landingAt ) {
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f + 76, SCREEN_WIDTH, va( "%s: land on %s%s%s", SPK_Name( SPK_DOCK ), sl.landName.c_str(),
			sl.landPlace.empty() ? "" : ", ", sl.landPlace.c_str() ), slCyan, cls.menuFont, 0.6f, qtrue, qtrue );
	}
	if ( sl.landingAt ) {
		const vec4_t black = { 0.0f, 0.0f, 0.0f, Com_Clamp( 0.0f, 1.0f, ( cls.realtime - sl.landingAt ) / (float)SL_LAND_FADE_MS ) };

		SCR_FillRect( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, black );
		WG_TypedText( 0, SCREEN_HEIGHT * 0.5f - 8, SCREEN_WIDTH, va( "Landing on %s...", sl.landName.c_str() ), slWhite, cls.menuFont, 0.8f, qtrue, qtrue );
	}
	if ( sl.linkId && !sl.typing )
		WG_TypedText( 8, SCREEN_HEIGHT - 136, 300, va( "Linked: %s (%s to talk)", sl.linkName.c_str(), SPK_Name( SPK_TALK ) ), slLink, cls.menuFont, 0.42f, qfalse, qtrue );
}

static void SL_RadarDot( float rx, float ry, float rr, float range, const vec3_t me, float cs, float sn, const vec3_t at, const float *color, float size ) {
	vec3_t rel;
	float fx, fy;

	VectorSubtract( at, me, rel );
	fy = -( rel[0] * cs + rel[1] * sn ) / range * rr;
	fx = -( -rel[0] * sn + rel[1] * cs ) / range * rr;
	// the radar's round: past its edge, on it (and as wide as the screen's shape makes a circle)
	{
		const float n = sqrtf( fx * fx + fy * fy );

		if ( n > rr - 2 ) {
			fx *= ( rr - 2 ) / n;
			fy *= ( rr - 2 ) / n;
		}
	}
	fx *= cls.widthRatioCoef > 0.0f ? cls.widthRatioCoef : 1.0f;
	SCR_FillRect( rx + fx - size * 0.5f, ry + fy - size * 0.5f, size, size, color );
}

// on the radar: the sector's beacons, and the markers (a distress signal blinking)
void CL_SpaceLife_Radar( float rx, float ry, float rr, float range, const vec3_t me, float cs, float sn ) {
	spSector_t *s = SPB_Sector();

	if ( s ) {
		for ( const spThing_t &t : s->things ) {
			if ( t.kind == SPT_BEACON ) {
				const vec4_t c = { t.color[0], t.color[1], t.color[2], 0.95f };

				SL_RadarDot( rx, ry, rr, range, me, cs, sn, t.pos, c, 4 );
			}
		}
	}
	for ( const slMark_t &m : sl.marks ) {
		const vec4_t c = { m.color[0], m.color[1], m.color[2], m.kind == 1 && ( ( cls.realtime >> 8 ) & 1 ) ? 0.3f : 0.95f };

		SL_RadarDot( rx, ry, rr, range, me, cs, sn, m.pos, c, 5 );
	}
}

// the markers, for the sector map
void CL_SpaceLife_MapMarks( std::vector<smMark_t> &out ) {
	out.clear();
	for ( const slMark_t &m : sl.marks ) {
		smMark_t o;

		o.kind = m.kind;
		VectorCopy( m.pos, o.pos );
		VectorCopy( m.color, o.color );
		o.name = m.name;
		out.push_back( o );
	}
}

// in space: beacons and markers as glows, and NPCs' hyperspace flashes
void CL_SpaceLife_AddScene( const vec3_t cam ) {
	spSector_t *s = SPB_Sector();

	if ( s ) {
		for ( const spThing_t &t : s->things ) {
			if ( t.kind == SPT_BEACON ) {
				const float pulse = 0.75f + 0.25f * sinf( cls.realtime * 0.004f + t.num );
				const byte rgba[4] = { (byte)( t.color[0] * 255 ), (byte)( t.color[1] * 255 ), (byte)( t.color[2] * 255 ), (byte)( 230 * pulse ) };

				SPB_AddMarker( t.pos, 200.0f + 0.01f * Distance( cam, t.pos ), cam, rgba );
			}
		}
	}
	for ( const slMark_t &m : sl.marks ) {
		const qboolean blink = (qboolean)( m.kind == 1 && ( ( cls.realtime >> 8 ) & 1 ) );
		const byte rgba[4] = { (byte)( m.color[0] * 255 ), (byte)( m.color[1] * 255 ), (byte)( m.color[2] * 255 ), (byte)( blink ? 90 : 220 ) };

		SPB_AddMarker( m.pos, 250.0f + 0.012f * Distance( cam, m.pos ), cam, rgba );
	}
	for ( const slFlash_t &f : sl.flashes ) {
		const float k = ( cls.realtime - f.born ) / (float)SL_FLASH_MS;
		const float bright = k < 0.15f ? k / 0.15f : 1.0f - ( k - 0.15f ) / 0.85f;
		const byte rgba[4] = { 200, 225, 255, (byte)Com_Clampi( 0, 255, (int)( 255 * bright ) ) };

		SPB_AddMarker( f.pos, ( f.in ? 900.0f : 600.0f ) * ( 0.4f + k ), cam, rgba );
	}
}

/*
===============================================================================

/space say|hail|answer|waypoint|event|land

===============================================================================
*/

qboolean CL_SpaceLife_Command( const char *what ) {
	if ( !Q_stricmp( what, "say" ) ) {
		const qboolean link = (qboolean)!Q_stricmp( Cmd_Argv( 2 ), "link" ), wing = (qboolean)!Q_stricmp( Cmd_Argv( 2 ), "wing" );
		const char *text = Cmd_ArgsFrom( link || wing ? 3 : 2 );

		if ( !text[0] )
			Com_Printf( "usage: space say <text> | space say link <text> | space say wing <text>\n" );
		else
			SL_Say( text, link ? SL_TO_LINK : wing ? SL_TO_WING : SL_TO_SECTOR );
		return qtrue;
	}
	if ( !Q_stricmp( what, "wing" ) ) {
		const char *a = Cmd_Argv( 2 );

		if ( !Q_stricmp( a, "invite" ) ) {
			const int id = Cmd_Argc() >= 4 ? atoi( Cmd_Argv( 3 ) ) : CL_Space_TargetId();

			if ( id <= 0 )
				SL_Line( SL_INFO, va( "target a ship first (%s), then invite it into your wing", SPK_Name( SPK_TARGET ) ) );
			else
				SL_Wing( "invite", id );
		} else if ( !Q_stricmp( a, "join" ) && sl.inviteFrom ) {
			SL_Wing( "join", sl.inviteFrom );
			sl.inviteFrom = 0;
		} else if ( !Q_stricmp( a, "leave" ) ) {
			SL_Wing( "leave", 0 );
		} else if ( !Q_stricmp( a, "kick" ) && Cmd_Argc() >= 4 ) {
			SL_Wing( "kick", atoi( Cmd_Argv( 3 ) ) );
		} else if ( !Q_stricmp( a, "follow" ) ) {
			if ( SPB_Following() ) {
				SPB_Follow( qfalse );
				SL_Line( SL_INFO, "follow off" );
			} else if ( !CL_SpaceLife_Leader() ) {
				SL_Line( SL_INFO, sl.wingLeader ? "you lead the wing: the others follow you" : "not in a wing" );
			} else if ( !SPB_FreeFlight() ) {
				SL_Line( SL_INFO, "only a ship of your own follows (not a ship map's)" );
			} else {
				SPB_Follow( qtrue );
				SL_Line( SL_WING, "following the leader: W, S or X take over" );
			}
		} else {
			Com_Printf( "usage: space wing invite [id]   your target (or that ship) asked into your wing\n"
				"       space wing join            the invite you got answered (F1)\n"
				"       space wing leave | kick <id> | follow\n" );
		}
		return qtrue;
	}
	if ( !Q_stricmp( what, "scan" ) ) {
		// as G held: begun now, finished 3 seconds on (the target kept)
		if ( !sl.scanId )
			SL_ScanBegin();
		return qtrue;
	}
	if ( !Q_stricmp( what, "hail" ) ) {
		SL_Hail();
		return qtrue;
	}
	if ( !Q_stricmp( what, "answer" ) ) {
		const char *a = Cmd_Argv( 2 );

		if ( Q_stricmp( a, "yes" ) && Q_stricmp( a, "no" ) && Q_stricmp( a, "end" ) )
			Com_Printf( "usage: space answer yes|no|end\n" );
		else
			SL_Answer( a );
		return qtrue;
	}
	if ( !Q_stricmp( what, "waypoint" ) ) {
		const char *a = Cmd_Argv( 2 );

		if ( !Q_stricmp( a, "here" ) )
			SL_Post( sl.waypoint, "/v2/space/waypoint", ",\"action\":\"here\"", "waypoint set here: everyone aboard sees it" );
		else if ( !Q_stricmp( a, "clear" ) )
			SL_Post( sl.waypoint, "/v2/space/waypoint", ",\"action\":\"clear\"", "waypoint cleared" );
		else if ( Cmd_Argc() >= 5 )
			SL_Post( sl.waypoint, "/v2/space/waypoint", va( ",\"action\":\"at\",\"pos\":\"%s %s %s\"", Cmd_Argv( 2 ), Cmd_Argv( 3 ), Cmd_Argv( 4 ) ),
				"waypoint set" );
		else
			Com_Printf( "usage: space waypoint here|clear|<x y z>\n" );
		return qtrue;
	}
	if ( !Q_stricmp( what, "land" ) && sl.landNum ) {
		SL_Land();
		return qtrue;
	}
	if ( !Q_stricmp( what, "event" ) ) {
		const char *a = Cmd_Argv( 2 );

		if ( !Q_stricmp( a, "wave" ) && Cmd_Argc() >= 4 ) {
			// wave <ship> [count] [aggressive|passive] [beacon <n>] [name...]
			int argi = 4, count = 3, beacon = 0;
			const char *mode = "aggressive";

			if ( Cmd_Argc() > argi && atoi( Cmd_Argv( argi ) ) > 0 )
				count = atoi( Cmd_Argv( argi++ ) );
			if ( Cmd_Argc() > argi && ( !Q_stricmp( Cmd_Argv( argi ), "aggressive" ) || !Q_stricmp( Cmd_Argv( argi ), "passive" ) ) )
				mode = Cmd_Argv( argi++ );
			if ( Cmd_Argc() > argi + 1 && !Q_stricmp( Cmd_Argv( argi ), "beacon" ) ) {
				beacon = atoi( Cmd_Argv( argi + 1 ) );
				argi += 2;
			}
			CL_SpaceLife_Event( "wave", Cmd_Argv( 3 ), count, mode, beacon, 0, 0.0f, Cmd_ArgsFrom( argi ) );
		} else if ( !Q_stricmp( a, "distress" ) && Cmd_Argc() >= 5 ) {
			// distress <minutes> [beacon <n>] <name...>
			int argi = 4, beacon = 0;

			if ( Cmd_Argc() > argi + 1 && !Q_stricmp( Cmd_Argv( argi ), "beacon" ) ) {
				beacon = atoi( Cmd_Argv( argi + 1 ) );
				argi += 2;
			}
			CL_SpaceLife_Event( "distress", "", 0, "", beacon, 0, (float)atof( Cmd_Argv( 3 ) ), Cmd_ArgsFrom( argi ) );
		} else if ( !Q_stricmp( a, "convoy" ) && Cmd_Argc() >= 6 ) {
			// convoy <ship> <count> <station number> [name...]
			CL_SpaceLife_Event( "convoy", Cmd_Argv( 3 ), atoi( Cmd_Argv( 4 ) ), "", 0, atoi( Cmd_Argv( 5 ) ), 0.0f, Cmd_ArgsFrom( 6 ) );
		} else if ( !Q_stricmp( a, "clear" ) ) {
			CL_SpaceLife_Event( "clear", "", 0, "", 0, 0, 0.0f, "" );
		} else {
			Com_Printf( "usage: space event wave <ship> [count] [aggressive|passive] [beacon <n>] [name]\n"
				"       space event distress <minutes> [beacon <n>] <name>\n"
				"       space event convoy <ship> <count> <station number> [name]\n"
				"       space event clear\n" );
		}
		return qtrue;
	}
	return qfalse;
}
