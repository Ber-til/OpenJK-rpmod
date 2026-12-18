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

// cl_spacenet.cpp -- a space flight's UDP to C1B3R (c1b3r/space.py)
//
// The flight is launched over HTTPS with the game's C1B3R session (/v2/space/launch), which gives a
// token and a key of its own; from then on what flies goes over UDP straight to C1B3R's space port,
// on the host cl_c1b3rUrl names. Every packet is signed with the key (HMAC-SHA256, 8 bytes), so the
// session never travels in the open; what isn't signed by our flight is dropped. These packets never
// count as the ground server's: they're taken before CL_PacketEvent looks at anything else.
//
// Packet, little-endian: 'C1SP' ver:u8 type:u8 token:u32 seq:u16 ack:u16 ackbits:u32 | payload | mac:8

#include "cl_space.h"
#include "cl_space_local.h"
#include "cl_presence.h"
#include <string>

#define SN_VERSION		8			// 2: heat in SNAP, kind in ROSTER; 3: the galaxy map's hyperspace (HYPER); 4: looks in ROSTER;
									// 5: built sectors (their versions in ROSTER, IMPACT events); 6: MARKS, NPCs' hyperspace;
									// 7: maneuvers (MOVE, MOVE events); 8: weapons fitted, of kinds (FIRE's weapon and target,
									// BOLT's and HIT's kind, shots left in SNAP)
#define SN_HEADER		18
#define SN_MAC			8
#define SN_MAX			1200
#define SN_WINDOW		64

enum { SN_PING = 1, SN_PONG = 2, SN_POSE = 3, SN_SNAP = 4, SN_ROSTER = 5, SN_CORRECT = 6, SN_FIRE = 7, SN_EVENTS = 8, SN_JUMP = 9, SN_SECTOR = 10, SN_DOCK = 11, SN_HYPER = 12, SN_MARKS = 13, SN_MOVE = 14 };
enum { SN_E_BOLT = 1, SN_E_HIT = 2, SN_E_DOWN = 3, SN_E_IMPACT = 4, SN_E_HYPER_OUT = 5, SN_E_HYPER_IN = 6, SN_E_MOVE = 7 };
#define SN_SEEN_EVENTS	256			// event numbers kept, to take each once

#define SN_POSE_MS		33			// poses 30 a second
#define SN_SNAP_HEAD	10			// tick u32, count u8, my hull u8, my shield u8, my heat u8 (0-100, 0x80 overheated, 255 none
									// off the bar), my two weapons' shots left u8 each (255: not one with shots)
#define SN_SNAP_SHIP	28			// id u16, pos 3f, angles 3h, velocity 3h, hull u8, shield u8

static struct {
	qboolean	flying;				// a flight is launched
	uint32_t	token;
	uint8_t		key[16];
	int			port;
	netadr_t	adr;				// C1B3R's space port
	qboolean	adrKnown;
	uint16_t	sent;				// our seq
	qboolean	gotAny;
	uint16_t	newest;				// theirs, the newest taken
	uint64_t	window;

	int			pings;				// /space ping: how many left to send
	int			nextPing;
	int			pingSent[8];		// when each was sent, by its number
	int			rtt[8];
	int			answered;

	int			lastHeard;			// cls.realtime of C1B3R's last signed packet
	int			lastSent;			// and of our last
	uint32_t	seenEvents[SN_SEEN_EVENTS];
	int			seenAt;
	int			nextPose;
} sn;

static httpRequest_t snLaunchHttp, snLeaveHttp, snShipsHttp, snNpcHttp, snShipMapHttp;
static int snShipMapItem;						// the ship item C1B3R last told the map of,
static char snShipMapState[160];				// and what it said: <map|-> <helm|-> <turrets>

static void SN_Put16( uint8_t *p, uint16_t v ) { p[0] = (uint8_t)v; p[1] = (uint8_t)( v >> 8 ); }
static void SN_Put32( uint8_t *p, uint32_t v ) { for ( int i = 0; i < 4; i++ ) p[i] = (uint8_t)( v >> ( 8 * i ) ); }
static uint16_t SN_Get16( const uint8_t *p ) { return (uint16_t)( p[0] | p[1] << 8 ); }
static uint32_t SN_Get32( const uint8_t *p ) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void SN_PutF( uint8_t *p, float f ) { uint32_t u; memcpy( &u, &f, 4 ); SN_Put32( p, u ); }
static float SN_GetF( const uint8_t *p ) { const uint32_t u = SN_Get32( p ); float f; memcpy( &f, &u, 4 ); return f; }
static float SN_GetAngle( const uint8_t *p ) { return (int16_t)SN_Get16( p ) * ( 360.0f / 65536.0f ); }

// C1B3R's host, from cl_c1b3rUrl ("https://c1b3r.keztor.tech", "http://192.168.1.110:8787/")
static qboolean SN_Host( char *host, size_t size ) {
	const char *url = CL_C1b3rUrl()->string, *p = strstr( url, "://" );
	size_t n = 0;

	p = p ? p + 3 : url;
	while ( p[n] && p[n] != ':' && p[n] != '/' && n + 1 < size )
		n++;
	if ( !n )
		return qfalse;
	memcpy( host, p, n );
	host[n] = '\0';
	return qtrue;
}

static void SN_Send( int type, const void *payload, int len ) {
	uint8_t buf[SN_MAX], mac[32];

	if ( !sn.flying || !sn.adrKnown || SN_HEADER + len + SN_MAC > SN_MAX )
		return;
	memcpy( buf, "C1SP", 4 );
	buf[4] = SN_VERSION;
	buf[5] = (uint8_t)type;
	SN_Put32( buf + 6, sn.token );
	SN_Put16( buf + 10, ++sn.sent );
	SN_Put16( buf + 12, sn.newest );
	SN_Put32( buf + 14, (uint32_t)sn.window );
	if ( len )
		memcpy( buf + SN_HEADER, payload, len );
	CL_HmacSha256( sn.key, sizeof( sn.key ), buf, SN_HEADER + len, mac );
	memcpy( buf + SN_HEADER + len, mac, SN_MAC );
	NET_SendPacket( NS_CLIENT, SN_HEADER + len + SN_MAC, buf, &sn.adr );
	sn.lastSent = cls.realtime;
}

// a seq from C1B3R: new (and now taken), or one already seen or too old
static qboolean SN_Take( uint16_t seq ) {
	uint16_t ahead, behind;

	if ( !sn.gotAny ) {
		sn.gotAny = qtrue;
		sn.newest = seq;
		return qtrue;
	}
	ahead = (uint16_t)( seq - sn.newest );
	if ( !ahead )
		return qfalse;
	if ( ahead < 0x8000 ) {
		sn.window = ahead <= SN_WINDOW ? ( ( sn.window << ahead ) | ( 1ULL << ( ahead - 1 ) ) ) : 0;
		sn.newest = seq;
		return qtrue;
	}
	behind = (uint16_t)( sn.newest - seq );
	if ( behind > SN_WINDOW || ( sn.window & ( 1ULL << ( behind - 1 ) ) ) )
		return qfalse;
	sn.window |= 1ULL << ( behind - 1 );
	return qtrue;
}

qboolean CL_Space_Packet( const netadr_t *from, msg_t *msg ) {
	const uint8_t *p = (const uint8_t *)msg->data;
	uint8_t mac[32];
	int len = msg->cursize, plen;

	if ( !sn.adrKnown || !NET_CompareAdr( from, &sn.adr ) )
		return qfalse;
	// from C1B3R's space port: ours, whatever it holds
	if ( !sn.flying || len < SN_HEADER + SN_MAC || memcmp( p, "C1SP", 4 ) || p[4] != SN_VERSION || SN_Get32( p + 6 ) != sn.token )
		return qtrue;
	CL_HmacSha256( sn.key, sizeof( sn.key ), p, len - SN_MAC, mac );
	if ( memcmp( mac, p + len - SN_MAC, SN_MAC ) || !SN_Take( SN_Get16( p + 10 ) ) )
		return qtrue;
	plen = len - SN_HEADER - SN_MAC;
	sn.lastHeard = cls.realtime;
	switch ( p[5] ) {
	case SN_SNAP: {
		const uint8_t *q = p + SN_HEADER;
		const int count = plen >= SN_SNAP_HEAD ? q[4] : 0;

		if ( plen < SN_SNAP_HEAD || SN_SNAP_HEAD + count * SN_SNAP_SHIP > plen )
			break;
		CL_Space_Status( q[5] / 255.0f, q[6] / 255.0f, q[7] == 255 ? -1.0f : ( q[7] & 0x7f ) / 100.0f, (qboolean)( q[7] != 255 && ( q[7] & 0x80 ) ),
			q[8] == 255 ? -1 : q[8], q[9] == 255 ? -1 : q[9] );
		q += SN_SNAP_HEAD;
		for ( int i = 0; i < count; i++, q += SN_SNAP_SHIP ) {
			vec3_t pos, ang, vel;

			for ( int k = 0; k < 3; k++ ) {
				pos[k] = SN_GetF( q + 2 + k * 4 );
				ang[k] = SN_GetAngle( q + 14 + k * 2 );
				vel[k] = (int16_t)SN_Get16( q + 20 + k * 2 );
			}
			CL_Space_Other( SN_Get16( q ), pos, ang, vel, q[26] / 255.0f, q[27] / 255.0f );
		}
		break;
	}
	case SN_EVENTS: {
		const uint8_t *q = p + SN_HEADER, *end = q + plen;
		const int count = plen >= 1 ? *q++ : 0;

		for ( int i = 0; i < count && q + 5 <= end; i++ ) {
			const uint32_t number = SN_Get32( q );
			const int kind = q[4];
			// BOLT: owner, pos, dir, speed, kind u8, target u16; HIT: target, pos, kind u8; the rest a ship and a spot
			const int size = kind == SN_E_BOLT ? 33 : kind == SN_E_IMPACT ? 12 : kind == SN_E_MOVE ? 4 : kind == SN_E_HIT ? 15 : 14;
			qboolean seen = qfalse;
			vec3_t pos, dir;

			q += 5;
			if ( q + size > end )
				break;
			for ( int k = 0; k < SN_SEEN_EVENTS && !seen; k++ )
				seen = (qboolean)( sn.seenEvents[k] == number );
			if ( !seen ) {
				sn.seenEvents[sn.seenAt] = number;
				sn.seenAt = ( sn.seenAt + 1 ) % SN_SEEN_EVENTS;
				if ( kind == SN_E_MOVE ) {
					// a ship flying a maneuver: its id, which, its side
					CL_Space_Moved( SN_Get16( q ), q[2], (qboolean)( q[3] != 0 ) );
					q += size;
					continue;
				}
				for ( int k = 0; k < 3; k++ )
					pos[k] = SN_GetF( q + ( kind == SN_E_IMPACT ? 0 : 2 ) + k * 4 );
				if ( kind == SN_E_IMPACT ) {
					// a bolt on something solid: a spark where it struck, no ship hurt
					CL_Space_Hit( -1, pos, qfalse, 0 );
				} else if ( kind == SN_E_BOLT ) {
					const int target = SN_Get16( q + 31 );

					for ( int k = 0; k < 3; k++ )
						dir[k] = SN_GetF( q + 14 + k * 4 );
					CL_Space_Bolt( SN_Get16( q ), pos, dir, SN_GetF( q + 26 ), q[30], target == 0xFFFF ? -1 : target );
				} else if ( kind == SN_E_HIT ) {
					CL_Space_Hit( SN_Get16( q ), pos, qfalse, q[14] );
				} else if ( kind == SN_E_DOWN ) {
					CL_Space_Hit( SN_Get16( q ), pos, qtrue, 0 );
				} else if ( kind == SN_E_HYPER_IN || kind == SN_E_HYPER_OUT ) {
					CL_SpaceLife_Hyper( pos, (qboolean)( kind == SN_E_HYPER_IN ) );
				}
			}
			q += size;
		}
		break;
	}
	case SN_ROSTER: {
		// the sector list's version u32, our sector's u32, count u8, then the ships
		const uint8_t *q = p + SN_HEADER, *end = q + plen;
		int count = 0;

		if ( plen < 9 )
			break;
		CL_Space_Versions( (int)SN_Get32( q ), (int)SN_Get32( q + 4 ) );
		count = q[8];
		q += 9;

		for ( int i = 0; i < count && q + 5 <= end; i++ ) {
			char ship[65], name[65];
			const int id = SN_Get16( q );
			const int kind = q[2];		// 0 a player's, 1 a passive NPC, 2 an aggressive one
			int n = q[3];

			q += 4;
			if ( q + n + 1 > end )
				break;
			memcpy( ship, q, n );
			ship[n] = '\0';
			q += n;
			n = *q++;
			if ( q + n > end )
				break;
			memcpy( name, q, n );
			name[n] = '\0';
			q += n;
			// the ship item it is, and its look's version (0: none)
			if ( q + 8 > end )
				break;
			{
				const int item = (int)SN_Get32( q ), look = (int)SN_Get32( q + 4 );

				q += 8;
				CL_Space_Roster( id, ship, name, kind, item, look );
			}
		}
		break;
	}
	case SN_SECTOR: {
		const uint8_t *q = p + SN_HEADER;

		if ( plen >= 20 && 20 + q[19] <= plen ) {
			char sector[65];
			vec3_t pos;
			const int n = Q_min( (int)q[19], 64 );

			for ( int k = 0; k < 3; k++ )
				pos[k] = SN_GetF( q + 3 + k * 4 );
			memcpy( sector, q + 20, n );
			sector[n] = '\0';
			CL_Space_Sector( q[0], SN_Get16( q + 1 ), sector, pos, SN_GetF( q + 15 ) );
		}
		break;
	}
	case SN_HYPER: {
		// state u8 (0 none, 1 calculating, 2 counting down), ms left u32, the sector (len u8 + bytes)
		const uint8_t *q = p + SN_HEADER;

		if ( plen >= 6 && 6 + q[5] <= plen ) {
			char sector[65];
			const int n = Q_min( (int)q[5], 64 );

			memcpy( sector, q + 6, n );
			sector[n] = '\0';
			CL_Space_Hyper( q[0], (int)SN_Get32( q + 1 ), sector );
		}
		break;
	}
	case SN_MARKS:
		CL_SpaceLife_Marks( p + SN_HEADER, plen );
		break;
	case SN_DOCK:
		if ( plen >= 2 )
			CL_Space_Docked( (qboolean)( p[SN_HEADER] != 0 ), p[SN_HEADER + 1] );
		break;
	case SN_CORRECT:
		if ( plen >= 36 ) {
			vec3_t pos, ang, vel;

			for ( int k = 0; k < 3; k++ ) {
				pos[k] = SN_GetF( p + SN_HEADER + k * 4 );
				ang[k] = SN_GetF( p + SN_HEADER + 12 + k * 4 );
				vel[k] = SN_GetF( p + SN_HEADER + 24 + k * 4 );
			}
			CL_Space_Correct( pos, ang, vel );
		}
		break;
	case SN_PONG:
		if ( plen >= 1 && p[SN_HEADER] < ARRAY_LEN( sn.pingSent ) && sn.pingSent[p[SN_HEADER]] ) {
			const int n = p[SN_HEADER];

			sn.rtt[n] = Sys_Milliseconds() - sn.pingSent[n];
			sn.pingSent[n] = 0;
			sn.answered++;
			Com_Printf( "space: pong %i from %s, %i ms\n", n + 1, NET_AdrToString( &sn.adr ), sn.rtt[n] );
		}
		break;
	default:
		break;
	}
	return qtrue;
}

/*
===============================================================================

Launching, leaving, and /space

===============================================================================
*/

static qboolean SN_Post( httpRequest_t *req, const char *path ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session || req->state == HTTP_BUSY )
		return qfalse;
	CL_Presence_Json( body, session );
	body += "}";
	return CL_Presence_Post( req, path, body );
}

static char snShip[32], snSector[32];

// /space npc spawn <ship> [passive|aggressive] [count] [name], remove (the ship in the target box), clear,
// list: NPC ships C1B3R flies, put where you fly; RPMod admins only (C1B3R asks RPMod as well)
void CL_SpaceNet_Npc( void ) {
	const char *session = CL_Presence_Session();
	const char *action = Cmd_Argv( 2 );
	std::string body = "{\"session\":";

	if ( !CL_RpAdmin_Allow( "Space NPCs", "space" ) )
		return;
	if ( !session || !sn.flying ) {
		Com_Printf( "space npc: fly first (space launch): NPCs are put where you are\n" );
		return;
	}
	if ( snNpcHttp.state == HTTP_BUSY ) {
		Com_Printf( "space npc: a moment, still asking\n" );
		return;
	}
	CL_Presence_Json( body, session );
	body += ",\"action\":";
	if ( !Q_stricmp( action, "spawn" ) && Cmd_Argc() >= 4 ) {
		CL_Presence_Json( body, "spawn" );
		body += ",\"ship\":";
		CL_Presence_Json( body, Cmd_Argv( 3 ) );
		if ( Cmd_Argc() >= 5 ) {
			body += ",\"mode\":";
			CL_Presence_Json( body, Cmd_Argv( 4 ) );
		}
		if ( Cmd_Argc() >= 6 )
			body += va( ",\"count\":%i", atoi( Cmd_Argv( 5 ) ) );
		// then its pilots' skill, if named (else a mix), and a name
		int nameAt = 6;

		if ( Cmd_Argc() >= 7 && ( !Q_stricmp( Cmd_Argv( 6 ), "rookie" ) || !Q_stricmp( Cmd_Argv( 6 ), "veteran" ) || !Q_stricmp( Cmd_Argv( 6 ), "ace" ) ) ) {
			body += ",\"skill\":";
			CL_Presence_Json( body, Cmd_Argv( 6 ) );
			nameAt = 7;
		}
		if ( Cmd_Argc() > nameAt ) {
			body += ",\"name\":";
			CL_Presence_Json( body, Cmd_ArgsFrom( nameAt ) );
		}
	} else if ( !Q_stricmp( action, "remove" ) ) {
		const int id = Cmd_Argc() >= 4 ? atoi( Cmd_Argv( 3 ) ) : CL_Space_TargetId();

		if ( id <= 0 ) {
			Com_Printf( "space npc remove: put the NPC in your target box first (or give its id: space npc list)\n" );
			return;
		}
		CL_Presence_Json( body, "remove" );
		body += va( ",\"id\":%i", id );
	} else if ( !Q_stricmp( action, "clear" ) || !Q_stricmp( action, "list" ) ) {
		CL_Presence_Json( body, action );
	} else {
		Com_Printf( "usage: space npc spawn <ship> [passive|aggressive] [count] [rookie|veteran|ace] [name]   put NPC ships ahead of you\n" );
		Com_Printf( "       space npc remove [id]     the NPC in your target box (or by its id) taken away\n" );
		Com_Printf( "       space npc clear           every NPC in this sector taken away\n" );
		Com_Printf( "       space npc list            the NPCs in this sector, nearest first\n" );
		Com_Printf( "Passive ones roam and flee when shot; aggressive ones attack whoever comes within 4000 units, two at a time\n" );
		Com_Printf( "Their pilots: rookie, veteran or ace (how well they aim and dodge); none named, a mix\n" );
		return;
	}
	body += "}";
	if ( !CL_Presence_Post( &snNpcHttp, "/v2/space/npc", body ) )
		Com_Printf( "space npc: not connected to C1B3R\n" );
}

// C1B3R's answer: npc <id> <name> <ship> <mode> <hull %> <distance> lines, or ok <count> for a clear
static void SN_NpcAnswer( void ) {
	std::string all( snNpcHttp.answer );
	size_t at = 0;
	int n = 0;

	if ( snNpcHttp.status != 200 ) {
		Com_Printf( "space npc: %s", snNpcHttp.answer[0] ? snNpcHttp.answer : "C1B3R didn't answer\n" );
		return;
	}
	if ( !strncmp( snNpcHttp.answer, "ok\t", 3 ) ) {
		Com_Printf( "space npc: %i taken away\n", atoi( snNpcHttp.answer + 3 ) );
		return;
	}
	while ( at < all.size() ) {
		size_t end = all.find( '\n', at );
		char line[256], *f[8];
		int k = 0;

		if ( end == std::string::npos )
			end = all.size();
		Q_strncpyz( line, all.substr( at, end - at ).c_str(), sizeof( line ) );
		at = end + 1;
		if ( strncmp( line, "npc\t", 4 ) )
			continue;
		for ( char *p = line; p && k < 8; k++ ) {
			f[k] = p;
			p = strchr( p, '\t' );
			if ( p )
				*p++ = '\0';
		}
		if ( k < 7 )
			continue;
		Com_Printf( "  %-5s %s^7 (%s, %s%s%s), hull %s%%, %s away\n", f[1], f[2], f[3], f[4], k >= 8 ? ", " : "", k >= 8 ? f[7] : "", f[5], f[6] );
		n++;
	}
	if ( !n )
		Com_Printf( "space npc: none here\n" );
}

void CL_SpaceNet_Launch( const char *ship, const char *sector ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session ) {
		Com_Printf( "space: not connected to C1B3R (join a server with cl_c1b3rUrl set)\n" );
		return;
	}
	if ( snLaunchHttp.state == HTTP_BUSY ) {
		Com_Printf( "space: a moment, still asking\n" );
		return;
	}
	Q_strncpyz( snShip, ship ? ship : "", sizeof( snShip ) );
	Q_strncpyz( snSector, sector ? sector : "", sizeof( snSector ) );
	CL_Presence_Json( body, session );
	// a number: a ship item of yours (or a crew's); else a ship file (only a C1B3R with its public shuttle on flies one)
	if ( snShip[0] && strspn( snShip, "0123456789" ) == strlen( snShip ) )
		body += va( ",\"item\":%i", atoi( snShip ) );
	else {
		body += ",\"ship\":";
		CL_Presence_Json( body, snShip );
	}
	body += ",\"sector\":";
	CL_Presence_Json( body, snSector );
	// the map we're on: a ship of ours whose inside it is takes everyone on it aboard
	body += ",\"map\":";
	CL_Presence_Json( body, CL_Space_MapName() );
	body += "}";
	CL_Presence_Post( &snLaunchHttp, "/v2/space/launch", body );
}

// aboard a ship map's ship: /v2/space/helm or board, the map named; answered as a launch
void CL_SpaceNet_Aboard( const char *path, const char *mapname, int item ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session || snLaunchHttp.state == HTTP_BUSY )
		return;
	CL_Presence_Json( body, session );
	body += ",\"map\":";
	CL_Presence_Json( body, mapname );
	if ( item > 0 )
		body += va( ",\"item\":%i", item );
	body += "}";
	CL_Presence_Post( &snLaunchHttp, path, body );
}

qboolean CL_SpaceNet_Busy( void ) {
	return (qboolean)( snLaunchHttp.state == HTTP_BUSY );
}

static void SN_Launch( void ) {
	CL_SpaceNet_Launch( "", "" );
}

void CL_SpaceNet_Leave( qboolean tell );
static void SN_Leave( qboolean tell ) {
	if ( sn.flying && tell )
		SN_Post( &snLeaveHttp, "/v2/space/leave" );
	sn.flying = qfalse;
	sn.adrKnown = qfalse;
	sn.pings = 0;
}

// /v2/space/launch's answer: ok <token> <key hex> <port> <tick> <sector> <ship> <id> <x> <y> <z> <yaw>
// <docked> <its own name, - none>
static void SN_Launched( const char *answer ) {
	char host[256], keyHex[64], sector[64] = "", ship[64] = "", name[80] = "", stats[1024] = "", role[16] = "", moves[256] = "";
	int item = 0, look = 0;
	unsigned int token = 0;
	int port = 0, tick = 0, id = 0, docked = 0;
	vec3_t pos = { 0, 0, 0 };
	float yaw = 0.0f;

	if ( sscanf( answer, "ok\t%u\t%63s\t%i\t%i\t%63s\t%63s\t%i\t%f\t%f\t%f\t%f", &token, keyHex, &port, &tick, sector, ship, &id,
			&pos[0], &pos[1], &pos[2], &yaw ) < 4 || strlen( keyHex ) != 32 ) {
		Com_Printf( "space: C1B3R's answer wasn't a flight: %s\n", answer );
		return;
	}
	{
		// the fields after the yaw, when C1B3R sends them: docked, the ship's name, the numbers it flies by
		const char *f = answer;

		for ( int n = 0; n < 12 && f; n++ ) {
			f = strchr( f, '\t' );
			if ( f )
				f++;
		}
		if ( f ) {
			docked = atoi( f );
			f = strchr( f, '\t' );
			if ( f ) {
				Q_strncpyz( name, f + 1, sizeof( name ) );
				name[strcspn( name, "\t\r\n" )] = '\0';
				if ( !strcmp( name, "-" ) )
					name[0] = '\0';
				f = strchr( f + 1, '\t' );
				if ( f ) {
					Q_strncpyz( stats, f + 1, sizeof( stats ) );
					stats[strcspn( stats, "\t\r\n" )] = '\0';
					// then the ship item it is, and its look's version
					f = strchr( f + 1, '\t' );
					if ( f ) {
						item = atoi( f + 1 );
						f = strchr( f + 1, '\t' );
						if ( f ) {
							look = atoi( f + 1 );
							// then free, pilot or crew; then the maneuvers its pilot may fly
							f = strchr( f + 1, '\t' );
							if ( f ) {
								Q_strncpyz( role, f + 1, sizeof( role ) );
								role[strcspn( role, "\t\r\n" )] = '\0';
								f = strchr( f + 1, '\t' );
								if ( f ) {
									Q_strncpyz( moves, f + 1, sizeof( moves ) );
									moves[strcspn( moves, "\t\r\n" )] = '\0';
								}
							}
						}
					}
				}
			}
		}
	}
	for ( int i = 0; i < 16; i++ ) {
		unsigned int b;

		sscanf( keyHex + i * 2, "%2x", &b );
		sn.key[i] = (uint8_t)b;
	}
	sn.token = token;
	sn.port = port;
	sn.sent = 0;
	sn.gotAny = qfalse;
	sn.window = 0;
	if ( !SN_Host( host, sizeof( host ) ) || !NET_StringToAdr( va( "%s:%i", host, port ), &sn.adr ) ) {
		Com_Printf( "space: couldn't find C1B3R's space port (%s)\n", host );
		return;
	}
	sn.adrKnown = qtrue;
	sn.flying = qtrue;
	sn.lastHeard = cls.realtime;
	memset( sn.seenEvents, 0, sizeof( sn.seenEvents ) );
	Com_DPrintf( "space: flight %u launched, UDP to %s\n", token, NET_AdrToString( &sn.adr ) );
	if ( sector[0] && ship[0] )
		CL_Space_Launched( sector, ship, id, pos, yaw, (qboolean)( docked != 0 ), name, stats, item, look, role, moves );
}

void CL_SpaceNet_SendPose( const vec3_t pos, const vec3_t ang, const vec3_t vel, float throttle ) {
	uint8_t payload[37];

	if ( !sn.flying || cls.realtime < sn.nextPose )
		return;
	sn.nextPose = cls.realtime + SN_POSE_MS;
	for ( int k = 0; k < 3; k++ ) {
		SN_PutF( payload + k * 4, pos[k] );
		SN_PutF( payload + 12 + k * 4, ang[k] );
		SN_PutF( payload + 24 + k * 4, vel[k] );
	}
	payload[36] = (uint8_t)Com_Clampi( 0, 255, (int)( throttle * 255.0f ) );
	SN_Send( SN_POSE, payload, sizeof( payload ) );
}

// a shot: the guns along the nose, or a turret where it looks; which weapon (0 the first, 1 the second), and
// the ship a torpedo or missile homes in on (-1 none)
void CL_SpaceNet_Fire( const vec3_t dir, int weapon, int target ) {
	uint8_t payload[15];

	for ( int k = 0; k < 3; k++ )
		SN_PutF( payload + k * 4, dir[k] );
	payload[12] = (uint8_t)Com_Clampi( 0, 1, weapon );
	SN_Put16( payload + 13, target < 0 ? 0xFFFF : (uint16_t)target );
	SN_Send( SN_FIRE, payload, sizeof( payload ) );
}

// from the galaxy map: the jump to a sector asked for ("": called off)
void CL_SpaceNet_Hyper( const char *sector ) {
	uint8_t payload[65];
	const int n = Q_min( (int)strlen( sector ), 64 );

	payload[0] = (uint8_t)n;
	memcpy( payload + 1, sector, n );
	SN_Send( SN_HYPER, payload, 1 + n );
}

// a maneuver flown: its number (C1B3R's order), its side
void CL_SpaceNet_Move( int move, qboolean right ) {
	const uint8_t payload[2] = { (uint8_t)move, (uint8_t)( right ? 1 : 0 ) };

	SN_Send( SN_MOVE, payload, sizeof( payload ) );
}

// a ship item's map (its inside), asked or set by an RPMod admin standing on it: set (this map), helm (here, facing
// the way the nose points), turret (here, turning arc degrees), clearturrets, clear; get asks
void CL_SpaceNet_ShipMap( int item, const char *action, float arc ) {
	const char *session = CL_Presence_Session();
	std::string body = "{\"session\":";

	if ( !session || item <= 0 ) {
		Com_Printf( "space: not connected to C1B3R\n" );
		return;
	}
	if ( snShipMapHttp.state == HTTP_BUSY )
		return;
	if ( snShipMapItem != item )
		snShipMapState[0] = '\0';
	snShipMapItem = item;
	CL_Presence_Json( body, session );
	body += va( ",\"item\":%i,\"action\":", item );
	CL_Presence_Json( body, action );
	body += ",\"map\":";
	CL_Presence_Json( body, CL_Space_MapName() );
	body += va( ",\"pos\":[%.0f,%.0f,%.0f],\"yaw\":%.0f,\"arc\":%.0f}", cl.snap.ps.origin[0], cl.snap.ps.origin[1], cl.snap.ps.origin[2],
		cl.snap.ps.viewangles[YAW], arc );
	CL_Presence_Post( &snShipMapHttp, "/v2/space/shipmap", body );
}

const char *CL_SpaceNet_ShipMapState( int item ) {
	return item == snShipMapItem && snShipMapState[0] ? snShipMapState : NULL;
}

void CL_SpaceNet_Dock( qboolean dock ) {
	const uint8_t payload[1] = { (uint8_t)( dock ? 1 : 0 ) };

	SN_Send( SN_DOCK, payload, sizeof( payload ) );
}

// how long since C1B3R was last heard from, in ms; 0 when not flying
int CL_SpaceNet_Silence( void ) {
	return sn.flying ? cls.realtime - sn.lastHeard : 0;
}

qboolean CL_SpaceNet_Flying( void ) {
	return sn.flying;
}

static void SN_Space_f( void ) {
	const char *arg = Cmd_Argv( 1 );

	if ( !Q_stricmp( arg, "ping" ) ) {
		// launched first if need be; then 5 pings, a quarter of a second apart
		memset( sn.pingSent, 0, sizeof( sn.pingSent ) );
		sn.answered = 0;
		sn.pings = 5;
		sn.nextPing = cls.realtime + ( sn.flying ? 0 : 500 );
		if ( !sn.flying )
			SN_Launch();
	} else if ( !Q_stricmp( arg, "launch" ) || !Q_stricmp( arg, "leave" ) || !Q_stricmp( arg, "throttle" ) || !Q_stricmp( arg, "view" )
		|| !Q_stricmp( arg, "helm" ) || !Q_stricmp( arg, "land" ) || !Q_stricmp( arg, "move" ) || !Q_stricmp( arg, "fire" )
		|| !Q_stricmp( arg, "dock" ) || !Q_stricmp( arg, "map" ) || !Q_stricmp( arg, "course" ) || !Q_stricmp( arg, "hyper" ) || !Q_stricmp( arg, "turret" ) || !Q_stricmp( arg, "boost" )
		|| !Q_stricmp( arg, "build" ) || !Q_stricmp( arg, "say" ) || !Q_stricmp( arg, "hail" ) || !Q_stricmp( arg, "answer" )
		|| !Q_stricmp( arg, "waypoint" ) || !Q_stricmp( arg, "event" ) || !Q_stricmp( arg, "wing" ) || !Q_stricmp( arg, "scan" ) ) {
		CL_Space_Command( arg, Cmd_Argv( 2 ), Cmd_Argv( 3 ) );
	} else if ( !Q_stricmp( arg, "npc" ) ) {
		CL_SpaceNet_Npc();
	} else if ( !Q_stricmp( arg, "shipmap" ) && Cmd_Argc() >= 3 ) {
		// space shipmap <item> [set|helm|turret [arc]|clearturrets|clear]: RPMod admins, standing on the map
		const char *action = Cmd_Argc() >= 4 ? Cmd_Argv( 3 ) : "get";

		if ( Q_stricmp( action, "get" ) && Q_stricmp( action, "set" ) && Q_stricmp( action, "helm" ) && Q_stricmp( action, "turret" )
			&& Q_stricmp( action, "clearturrets" ) && Q_stricmp( action, "clear" ) ) {
			Com_Printf( "usage: space shipmap <item> [set|helm|turret [360|180|90]|clearturrets|clear]\n" );
			return;
		}
		CL_SpaceNet_ShipMap( atoi( Cmd_Argv( 2 ) ), action, Cmd_Argc() >= 5 ? (float)atof( Cmd_Argv( 4 ) ) : 360.0f );
	} else if ( !Q_stricmp( arg, "target" ) ) {
		CL_Space_Target( Cmd_Argv( 2 ) );
	} else if ( !Q_stricmp( arg, "ships" ) ) {
		if ( !SN_Post( &snShipsHttp, "/v2/space/ships" ) )
			Com_Printf( "space: not connected to C1B3R\n" );
	} else {
		Com_Printf( "usage: space launch <number>           fly a ship of yours (or one you're crew of): space ships lists them;\n" );
		Com_Printf( "                                       with none, the Inventory opens to pick one\n" );
		Com_Printf( "       space ships                     the ships you may fly, and where they are\n" );
		Com_Printf( "       space leave                     back to the ground\n" );
		Com_Printf( "       space throttle <0 to 1>         the throttle set (for a bind)\n" );
		Com_Printf( "       space view                      the cockpit's view, or from behind\n" );
		Com_Printf( "       space helm [ship]               on a ship's map: its helm (launching it, when it's yours and not in space)\n" );
		Com_Printf( "       space land                      aboard a ship map's ship: it's brought back\n" );
		Com_Printf( "       space boost on|off              boosting, as Shift held does (for a bind)\n" );
		Com_Printf( "       space turret                    at a turret spot aboard: man it, or let it go (Use does it too)\n" );
		Com_Printf( "       space move <maneuver> [left|right]   fly a maneuver you have (Skills): juke, roll, break, cartwheel, koiogran, dive\n" );
		Com_Printf( "       space shipmap <item> [set|helm|turret [arc]|clearturrets|clear]   RPMod admins: this map as the inside of a ship item\n" );
		Com_Printf( "       space fire [2]                  one shot of the ship's weapon, or its second (Mouse1 and Mouse2 hold them down)\n" );
		Com_Printf( "       space dock                      at the station, slowly: dock (repaired), or undock (F)\n" );
		Com_Printf( "       space map                       the sector map (M)\n" );
		Com_Printf( "       space course station|off        the autopilot turns you toward the station\n" );
		Com_Printf( "       space hyper [sector|cancel]     the galaxy map (H); with a sector, the jump there calculated\n" );
		Com_Printf( "       space say [link] <text>         to everyone in the sector, or to the ship linked with yours (Y)\n" );
		Com_Printf( "       space hail                      hail the ship in your target box; space answer yes|no|end\n" );
		Com_Printf( "       space waypoint here|clear       a waypoint everyone aboard your ship sees\n" );
		Com_Printf( "       space land                      near a planet that's landed on: land there (F)\n" );
		Com_Printf( "       space wing invite|join|leave|kick <id>|follow   fly in a wing (J follows the leader)\n" );
		Com_Printf( "       space scan                      scan your target, as G held for 3 seconds\n" );
		Com_Printf( "       space event ...                 RPMod admins: waves, distress signals, convoys (space event for its usage)\n" );
		Com_Printf( "       space target [nearest|next|hostile|crosshair|clear]   pick a target (T, Shift+T, the middle mouse button, Backspace)\n" );
		Com_Printf( "       space build                     RPMod admins: build the sector you fly in (N)\n" );
		Com_Printf( "       space npc ...                   RPMod admins: NPC ships in the sector (space npc for its words)\n" );
		Com_Printf( "       space ping                      the link to C1B3R tried: 5 pings and their round trips\n" );
	}
}

void CL_SpaceNet_Frame( void ) {
	if ( HTTP_Poll( &snLaunchHttp ) ) {
		if ( snLaunchHttp.status == 200 )
			SN_Launched( snLaunchHttp.answer );
		else
			CL_Space_LaunchFailed( snLaunchHttp.answer[0] ? snLaunchHttp.answer : "C1B3R didn't answer" );
	}
	HTTP_Poll( &snLeaveHttp );
	if ( HTTP_Poll( &snShipMapHttp ) ) {
		// ok <map|-> <helm x y z yaw reach|-> <turrets>, then the spots' lines
		if ( snShipMapHttp.status == 200 && !strncmp( snShipMapHttp.answer, "ok\t", 3 ) ) {
			Q_strncpyz( snShipMapState, snShipMapHttp.answer + 3, sizeof( snShipMapState ) );
			snShipMapState[strcspn( snShipMapState, "\r\n" )] = '\0';
			for ( char *c = snShipMapState; *c; c++ )
				if ( *c == '\t' )
					*c = '|';
			Com_Printf( "space: ship %i's map: %s\n", snShipMapItem, snShipMapState );
		} else {
			CL_Space_Message( snShipMapHttp.answer[0] ? snShipMapHttp.answer : "C1B3R didn't answer" );
		}
	}
	if ( HTTP_Poll( &snNpcHttp ) )
		SN_NpcAnswer();
	if ( HTTP_Poll( &snShipsHttp ) ) {
		// ship <item> <name> <type> <type's name> <owner> <state> <sector> <hull %> <map>
		if ( snShipsHttp.status != 200 ) {
			Com_Printf( "space: %s\n", snShipsHttp.answer[0] ? snShipsHttp.answer : "C1B3R didn't answer" );
		} else {
			std::string all( snShipsHttp.answer );
			size_t at = 0;
			int n = 0;

			while ( at < all.size() ) {
				size_t end = all.find( '\n', at );
				char line[512], *f[10];
				int k = 0;

				if ( end == std::string::npos )
					end = all.size();
				Q_strncpyz( line, all.substr( at, end - at ).c_str(), sizeof( line ) );
				at = end + 1;
				if ( strncmp( line, "ship\t", 5 ) )
					continue;
				for ( char *p = line; p && k < 10; k++ ) {
					f[k] = p;
					p = strchr( p, '\t' );
					if ( p )
						*p++ = '\0';
				}
				if ( k < 10 )
					continue;
				Com_Printf( "  %-5s %s^7 (%s), %s%s%s, hull %s%%%s%s\n", f[1], f[2], f[4], f[6], strcmp( f[7], "-" ) ? " in " : "",
					strcmp( f[7], "-" ) ? f[7] : "", f[8], strcmp( f[9], "-" ) ? ", its map: " : "", strcmp( f[9], "-" ) ? f[9] : "" );
				n++;
			}
			Com_Printf( n ? "space launch <number> flies one; a ship map's is flown from its helm\n" : "space: no ships of yours (staff grant them)\n" );
		}
	}
	// a flight that sends nothing else (the crew, listening) says it's there once a second: C1B3R sends
	// where its packets come from, and the way back through a router stays open
	if ( sn.flying && sn.adrKnown && cls.realtime - sn.lastSent > 1000 ) {
		const uint8_t still[1] = { 0xFF };

		SN_Send( SN_PING, still, sizeof( still ) );
	}
	if ( sn.pings > 0 && sn.flying && cls.realtime >= sn.nextPing ) {
		const int n = 5 - sn.pings;
		uint8_t payload[1] = { (uint8_t)n };

		sn.pingSent[n] = Sys_Milliseconds();
		SN_Send( SN_PING, payload, sizeof( payload ) );
		sn.pings--;
		sn.nextPing = cls.realtime + 250;
		if ( !sn.pings )
			sn.nextPing = cls.realtime + 1500;		// then the tally, once the last could have come
	} else if ( !sn.pings && sn.nextPing && cls.realtime >= sn.nextPing ) {
		sn.nextPing = 0;
		Com_Printf( "space: %i of 5 pings answered\n", sn.answered );
	}
}

void CL_SpaceNet_Shutdown( void ) {
	SN_Leave( qfalse );
	CL_Space_Ended();
}

void CL_SpaceNet_Leave( qboolean tell ) {
	SN_Leave( tell );
}

void CL_SpaceNet_Init( void ) {
	memset( &sn, 0, sizeof( sn ) );
	Cmd_AddCommand( "space", SN_Space_f, "Space travel: space launch, space leave, space ping" );
}
