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
// cl_rail.cpp -- maps whose scenery flies past, as t1_rail's (the Coruscant tram) does in singleplayer
//
// The map has it all in its entities: tracks (rail_track: which way, how fast, the size of a cell of
// their grid), lanes of a track (rail_lane) and the buildings that run along them (rail_mover, brush
// models). Multiplayer's game knows none of the three, so the tram stands in the void. Here they run
// on this screen only, as singleplayer lays them out: a row at a time, a few buildings tried at random
// where there's room.
//
// The rows are laid out once, when the map comes up, always the same way, for a stretch of RAIL_ROWS
// that joins up with its own start. Where a building is follows from the server's time alone, so
// everyone on the map sees the same one at the same moment, whenever they came, and nothing is sent.
//
// Only drawn: a building passes through anyone standing where it goes. A track or a building hidden in
// the map editor (Map, Hide here) isn't run, so an admin can stop it for everyone with a share.

#include "client.h"
#include "qcommon/cm_public.h"
#include <vector>

#define RAIL_MAX_TRACKS		8
#define RAIL_MAX_LANES		16
#define RAIL_MAX_COLS		64
#define RAIL_ROWS			1024		// laid out before it starts again
#define RAIL_SEED			1138

// how near a building goes by with a whoosh: those at the sides, those over the track, a long tunnel
#define RAIL_NEAR_SIDE		1500.0f
#define RAIL_NEAR_OVER		2500.0f
#define RAIL_NEAR_TUNNEL	3000.0f

typedef struct {
	char		name[MAX_QPATH];
	int			model;				// its *N, which marks where it is; never drawn
	qhandle_t	h;
	vec3_t		mins, maxs;
	int			w, along;			// the axes across it and along it
	float		sign;				// +1 or -1 along
	float		cell, speed;		// speed in cells a second
	int			tries;				// buildings tried a row
	int			cols, rows;
	float		snapMin, snapMax;	// across, on the grid
	float		start;				// along, where they come in
	float		length;				// the way they go, in cells
} railTrack_t;

typedef struct {
	char		name[MAX_QPATH];
	char		target[MAX_QPATH];
	vec3_t		mins, maxs;
	int			track, minCol, maxCol;
} railLane_t;

typedef struct {
	char		target[MAX_QPATH];
	int			model;
	qhandle_t	h;
	vec3_t		mins, maxs;
	qboolean	center;
	int			track, lane;		// lane -1: anywhere on the track
	int			cols, rows;
	int			firstRow, freeRow;	// laid out: first put in, and free again; -1 not yet
} railMover_t;

// a building put in: the row it comes in at, and where (along, at that moment)
typedef struct {
	int			mover;
	int			row;
	vec3_t		org;
	int			heard;				// the round its whoosh was last played in
} railPass_t;

static struct {
	qboolean	built;
	qboolean	served;				// the server runs them itself
	qboolean	started;			// a first frame is behind us: what's passed by then isn't heard
	const char	*entString;
	std::vector<railTrack_t>	tracks;
	std::vector<railLane_t>		lanes;
	std::vector<railMover_t>	movers;
	std::vector<railPass_t>		passes;
} rail;

static cvar_t *rpc_railScenery;

// what buildings sound like as they go by, by how long they are, of sound/effects/woosh1 to 29
static const byte railSmall[]	= { 2, 4, 6, 13, 17 };
static const byte railMedium[]	= { 1, 3, 14, 15, 16, 18, 19, 20, 21, 26, 27, 28 };
static const byte railLarge[]	= { 5, 10, 11, 12, 22, 23, 29 };
static const byte railOver[]	= { 7, 8, 9, 24, 25 };

// the same numbers on every machine
static unsigned railSeed;

static int RAIL_Random( int count ) {
	railSeed = railSeed * 1664525u + 1013904223u;
	return (int)( ( railSeed >> 8 ) % (unsigned)count );
}

static float RAIL_Snap( float f, float cell ) {
	return floorf( f / cell + 0.5f ) * cell;
}

// the map's tracks, lanes and buildings
static void RAIL_Parse( const char *p ) {
	const int numModels = CM_NumInlineModels();
	char key[MAX_TOKEN_CHARS];

	COM_BeginParseSession( "rail" );
	for ( ;; ) {
		char classname[MAX_QPATH] = "", name[MAX_QPATH] = "", target[MAX_QPATH] = "";
		float angle = 0.0f, speed = 0.0f, radius = 0.0f;
		int model = 0, count = 0, flags = 0;
		vec3_t mins, maxs;
		const char *token = COM_ParseExt( &p, qtrue );

		if ( strcmp( token, "{" ) )
			break;
		for ( ;; ) {
			token = COM_ParseExt( &p, qtrue );
			if ( !token[0] || !strcmp( token, "}" ) )
				break;
			Q_strncpyz( key, token, sizeof( key ) );
			token = COM_ParseExt( &p, qtrue );
			if ( !Q_stricmp( key, "classname" ) )
				Q_strncpyz( classname, token, sizeof( classname ) );
			else if ( !Q_stricmp( key, "targetname" ) )
				Q_strncpyz( name, token, sizeof( name ) );
			else if ( !Q_stricmp( key, "target" ) )
				Q_strncpyz( target, token, sizeof( target ) );
			else if ( !Q_stricmp( key, "model" ) && token[0] == '*' )
				model = atoi( token + 1 );
			else if ( !Q_stricmp( key, "angle" ) )
				angle = atof( token );
			else if ( !Q_stricmp( key, "speed" ) )
				speed = atof( token );
			else if ( !Q_stricmp( key, "radius" ) )
				radius = atof( token );
			else if ( !Q_stricmp( key, "count" ) )
				count = atoi( token );
			else if ( !Q_stricmp( key, "spawnflags" ) )
				flags = atoi( token );
		}
		if ( Q_stricmpn( classname, "rail_", 5 ) || model <= 0 || model >= numModels )
			continue;
		CM_ModelBounds( CM_InlineModel( model ), mins, maxs );

		if ( !Q_stricmp( classname, "rail_track" ) && rail.tracks.size() < RAIL_MAX_TRACKS ) {
			railTrack_t t;
			const int turn = (int)floorf( AngleNormalize360( angle ) / 90.0f + 0.5f ) & 3;

			memset( &t, 0, sizeof( t ) );
			Q_strncpyz( t.name, name, sizeof( t.name ) );
			t.model = model;
			VectorCopy( mins, t.mins );
			VectorCopy( maxs, t.maxs );
			t.along = turn & 1;
			t.w = 1 - t.along;
			t.sign = turn >= 2 ? -1.0f : 1.0f;
			t.cell = radius >= 1.0f ? radius : 1.0f;
			t.speed = speed;
			t.tries = count > 0 ? Q_min( count, 32 ) : 3;
			t.snapMin = RAIL_Snap( mins[t.w], t.cell );
			t.snapMax = RAIL_Snap( maxs[t.w], t.cell );
			t.start = RAIL_Snap( t.sign < 0.0f ? maxs[t.along] : mins[t.along], t.cell );
			t.length = ( maxs[t.along] - mins[t.along] ) / t.cell;
			t.cols = Q_min( RAIL_MAX_COLS, (int)( ( t.snapMax - t.snapMin ) / t.cell + 0.5f ) );
			t.rows = (int)t.length;
			if ( t.speed > 0.0f && t.cols > 0 && t.rows > 0 && t.length < RAIL_ROWS / 2 )
				rail.tracks.push_back( t );
		} else if ( !Q_stricmp( classname, "rail_lane" ) && rail.lanes.size() < RAIL_MAX_LANES ) {
			railLane_t l;

			memset( &l, 0, sizeof( l ) );
			Q_strncpyz( l.name, name, sizeof( l.name ) );
			Q_strncpyz( l.target, target, sizeof( l.target ) );
			VectorCopy( mins, l.mins );
			VectorCopy( maxs, l.maxs );
			l.track = -1;
			rail.lanes.push_back( l );
		} else if ( !Q_stricmp( classname, "rail_mover" ) ) {
			railMover_t m;

			memset( &m, 0, sizeof( m ) );
			Q_strncpyz( m.target, target, sizeof( m.target ) );
			m.model = model;
			VectorCopy( mins, m.mins );
			VectorCopy( maxs, m.maxs );
			m.center = (qboolean)( ( flags & 1 ) != 0 );
			m.track = m.lane = -1;
			m.firstRow = m.freeRow = -1;
			rail.movers.push_back( m );
		}
	}
}

// each lane to its track, each building to its track or lane, and how many cells it takes
static void RAIL_Link( void ) {
	for ( size_t i = 0; i < rail.lanes.size(); i++ ) {
		railLane_t &l = rail.lanes[i];

		for ( size_t j = 0; j < rail.tracks.size(); j++ ) {
			const railTrack_t &t = rail.tracks[j];

			if ( Q_stricmp( t.name, l.target ) )
				continue;
			l.track = (int)j;
			l.minCol = Com_Clampi( 0, t.cols - 1, (int)( ( RAIL_Snap( l.mins[t.w], t.cell ) - t.snapMin ) / t.cell ) );
			l.maxCol = Com_Clampi( l.minCol, t.cols - 1, (int)( ( RAIL_Snap( l.maxs[t.w], t.cell ) - t.snapMin - t.cell * 0.5f ) / t.cell ) );
			break;
		}
	}
	for ( size_t i = 0; i < rail.movers.size(); i++ ) {
		railMover_t &m = rail.movers[i];

		for ( size_t j = 0; j < rail.tracks.size() && m.track < 0; j++ ) {
			if ( !Q_stricmp( rail.tracks[j].name, m.target ) )
				m.track = (int)j;
		}
		for ( size_t j = 0; j < rail.lanes.size() && m.track < 0; j++ ) {
			if ( !Q_stricmp( rail.lanes[j].name, m.target ) && rail.lanes[j].track >= 0 ) {
				m.track = rail.lanes[j].track;
				m.lane = (int)j;
			}
		}
		if ( m.track < 0 )
			continue;

		const railTrack_t &t = rail.tracks[m.track];
		const int wide = m.lane >= 0 ? rail.lanes[m.lane].maxCol - rail.lanes[m.lane].minCol + 1 : t.cols;

		m.cols = Com_Clampi( 1, wide, (int)( ( m.maxs[t.w] - m.mins[t.w] ) / t.cell ) + 1 );
		m.rows = Com_Clampi( 1, t.rows, (int)( ( m.maxs[t.along] - m.mins[t.along] ) / t.cell ) + 1 );
	}
}

// where a building stands as it comes in at that column: drawn there, its brushes having their own
// place in the map
static void RAIL_Place( const railTrack_t &t, const railMover_t &m, int col, vec3_t org ) {
	const float middle = ( m.mins[t.w] + m.maxs[t.w] ) * 0.5f;
	float across = t.snapMin + ( col + m.cols * 0.5f ) * t.cell;

	// over the middle of the track, exactly; or as the map has it if it's nearly there
	if ( m.center ) {
		const float center = RAIL_Snap( ( t.snapMin + t.snapMax ) * 0.5f, t.cell );

		across = center - middle < t.cell * 0.5f ? middle : center;
	}
	org[t.w] = across - middle;
	org[t.along] = t.start - t.sign * m.rows * 0.5f * t.cell - ( m.mins[t.along] + m.maxs[t.along] ) * 0.5f;
	org[2] = 0.0f;
}

// a track's rows, the last joining up with the first: a cell taken near the end is taken at the start
static void RAIL_LayOut( int track ) {
	const railTrack_t &t = rail.tracks[track];
	std::vector<byte> taken( RAIL_ROWS * t.cols, 0 );
	std::vector<int> movers;

	for ( size_t i = 0; i < rail.movers.size(); i++ ) {
		if ( rail.movers[i].track == track )
			movers.push_back( (int)i );
	}
	if ( movers.empty() )
		return;

	for ( int row = 0; row < RAIL_ROWS; row++ ) {
		for ( int n = 0; n < t.tries; n++ ) {
			const int index = movers[RAIL_Random( (int)movers.size() )];
			railMover_t &m = rail.movers[index];
			const int busy = (int)ceilf( t.length ) + m.rows + 1;
			int first = 0, last = t.cols, cols[RAIL_MAX_COLS], numCols = 0;

			// still on its way, or it would be when it's first wanted the next time round
			if ( m.firstRow >= 0 && ( row < m.freeRow || row + busy > m.firstRow + RAIL_ROWS ) )
				continue;
			if ( m.lane >= 0 ) {
				first = rail.lanes[m.lane].minCol;
				last = rail.lanes[m.lane].maxCol + 1;
			}
			last -= m.cols - 1;
			if ( m.center && last != first + 1 ) {
				first = Q_max( 0, t.cols / 2 - m.cols / 2 );
				last = first + 1;
			}
			for ( int c = first; c < last; c++ )
				cols[numCols++] = c;

			while ( numCols > 0 ) {
				const int pick = RAIL_Random( numCols ), col = cols[pick];
				qboolean room = qtrue;

				cols[pick] = cols[--numCols];
				for ( int r = 0; r < m.rows && room; r++ ) {
					for ( int c = 0; c < m.cols && room; c++ ) {
						if ( col + c >= t.cols || taken[( ( row + r ) % RAIL_ROWS ) * t.cols + col + c] )
							room = qfalse;
					}
				}
				if ( !room )
					continue;
				for ( int r = 0; r < m.rows; r++ ) {
					for ( int c = 0; c < m.cols; c++ )
						taken[( ( row + r ) % RAIL_ROWS ) * t.cols + col + c] = 1;
				}

				railPass_t pass;

				pass.mover = index;
				pass.row = row;
				pass.heard = -1;
				RAIL_Place( t, m, col, pass.org );
				rail.passes.push_back( pass );
				if ( m.firstRow < 0 )
					m.firstRow = row;
				m.freeRow = row + busy;
				break;
			}
		}
	}
}

static void RAIL_Build( void ) {
	rail.built = qtrue;
	rail.served = rail.started = qfalse;
	rail.tracks.clear();
	rail.lanes.clear();
	rail.movers.clear();
	rail.passes.clear();
	rail.entString = CM_EntityString();
	if ( !rail.entString || !strstr( rail.entString, "rail_track" ) )
		return;

	RAIL_Parse( rail.entString );
	RAIL_Link();
	railSeed = RAIL_SEED;
	for ( size_t i = 0; i < rail.tracks.size(); i++ ) {
		rail.tracks[i].h = re->RegisterModel( va( "*%i", rail.tracks[i].model ) );
		RAIL_LayOut( (int)i );
	}
	for ( size_t i = 0; i < rail.movers.size(); i++ )
		rail.movers[i].h = rail.movers[i].track >= 0 ? re->RegisterModel( va( "*%i", rail.movers[i].model ) ) : 0;
	// their sounds now, not with a hitch as the first go by
	for ( int i = 1; i <= 29 && !rail.passes.empty(); i++ )
		S_RegisterSound( va( "sound/effects/woosh%i", i ) );
	Com_DPrintf( "Moving scenery: %i tracks, %i buildings, %i passes\n", (int)rail.tracks.size(), (int)rail.movers.size(), (int)rail.passes.size() );
}

// a game that spawns them runs them itself: ours would be seen twice
static qboolean RAIL_Served( void ) {
	for ( int i = 0; i < cl.snap.numEntities; i++ ) {
		const entityState_t *es = &cl.parseEntities[( cl.snap.parseEntitiesNum + i ) & ( MAX_PARSE_ENTITIES - 1 )];

		if ( es->solid != SOLID_BMODEL || ( es->eFlags & EF_NODRAW ) )
			continue;
		for ( size_t j = 0; j < rail.movers.size(); j++ ) {
			if ( rail.movers[j].model == es->modelindex )
				return qtrue;
		}
	}
	return qfalse;
}

// under the open sky, where the wind of a building gone by is heard
static qboolean RAIL_Outside( const vec3_t eye ) {
	trace_t tr;
	vec3_t end;

	VectorCopy( eye, end );
	end[2] += 16384.0f;
	CM_BoxTrace( &tr, eye, end, vec3_origin, vec3_origin, 0, CONTENTS_SOLID, qfalse );
	return (qboolean)( !tr.startsolid && ( tr.fraction >= 1.0f || ( tr.surfaceFlags & SURF_SKY ) ) );
}

// whether a building is near enough to go by, and its whoosh if it does
static qboolean RAIL_Whoosh( const railTrack_t &t, const railMover_t &m, const vec3_t org, const vec3_t eye, qboolean play ) {
	const qboolean over = (qboolean)( m.center && m.lane < 0 );
	const byte *set;
	int count;
	vec3_t to, at;
	float dist;

	for ( int i = 0; i < 2; i++ )
		to[i] = org[i] + ( m.mins[i] + m.maxs[i] ) * 0.5f - eye[i];
	to[2] = 0.0f;
	dist = VectorNormalize( to );
	if ( over ? dist >= ( m.rows > 10 ? RAIL_NEAR_TUNNEL : RAIL_NEAR_OVER ) : dist >= RAIL_NEAR_SIDE || to[t.along] * t.sign <= -0.45f )
		return qfalse;
	if ( !play )
		return qtrue;

	VectorCopy( eye, at );
	if ( over ) {
		set = railOver;
		count = ARRAY_LEN( railOver );
		at[2] += 50.0f;
	} else {
		// nearer than it is: sounds are gone long before 1500 units
		const float part = dist / RAIL_NEAR_SIDE;

		VectorMA( eye, dist * part * part * 0.6f, to, at );
		if ( m.rows > 4 ) {
			set = railLarge;
			count = ARRAY_LEN( railLarge );
		} else if ( m.rows > 2 ) {
			set = railMedium;
			count = ARRAY_LEN( railMedium );
		} else {
			set = railSmall;
			count = ARRAY_LEN( railSmall );
		}
	}
	S_StartSound( at, ENTITYNUM_WORLD, CHAN_AUTO, S_RegisterSound( va( "sound/effects/woosh%i", set[rand() % count] ) ) );
	return qtrue;
}

static qboolean RAIL_Hidden( qhandle_t h ) {
	refEntity_t ent;

	memset( &ent, 0, sizeof( ent ) );
	ent.reType = RT_MODEL;
	ent.hModel = h;
	return CL_MapEditor_FilterEntity( &ent );
}

void CL_Rail_AddToScene( const refdef_t *fd ) {
	int outside = -1;		// not looked at yet

	if ( ( fd->rdflags & ( RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL | RDF_AUTOMAP ) ) || cls.state != CA_ACTIVE || !rpc_railScenery->integer )
		return;
	if ( !rail.built || rail.entString != CM_EntityString() )
		RAIL_Build();
	if ( rail.passes.empty() || rail.served )
		return;
	if ( RAIL_Served() ) {
		rail.served = qtrue;
		return;
	}

	qboolean stopped[RAIL_MAX_TRACKS];

	for ( size_t i = 0; i < rail.tracks.size(); i++ )
		stopped[i] = RAIL_Hidden( rail.tracks[i].h );

	for ( size_t i = 0; i < rail.passes.size(); i++ ) {
		railPass_t &pass = rail.passes[i];
		const railMover_t &m = rail.movers[pass.mover];
		const railTrack_t &t = rail.tracks[m.track];
		const double rows = fd->time * 0.001 * t.speed - pass.row;
		const int round = (int)floor( rows / RAIL_ROWS );
		const float gone = (float)( rows - (double)round * RAIL_ROWS );
		refEntity_t ent;

		if ( gone >= t.length + m.rows || stopped[m.track] || !m.h || RAIL_Hidden( m.h ) )
			continue;
		memset( &ent, 0, sizeof( ent ) );
		ent.reType = RT_MODEL;
		ent.hModel = m.h;
		AxisClear( ent.axis );
		VectorCopy( pass.org, ent.origin );
		ent.origin[t.along] += t.sign * gone * t.cell;
		VectorCopy( ent.origin, ent.oldorigin );
		VectorCopy( ent.origin, ent.lightingOrigin );
		re->AddRefEntityToScene( &ent );

		if ( pass.heard != round && RAIL_Whoosh( t, m, ent.origin, fd->vieworg, qfalse ) ) {
			pass.heard = round;
			if ( outside < 0 )
				outside = RAIL_Outside( fd->vieworg );
			if ( outside && rail.started )
				RAIL_Whoosh( t, m, ent.origin, fd->vieworg, qtrue );
		}
	}
	rail.started = qtrue;
}

// the cgame is going: the renderer's handles go with it, and maybe the map
void CL_Rail_Shutdown( void ) {
	rail.built = qfalse;
	rail.passes.clear();
}

void CL_Rail_Init( void ) {
	rpc_railScenery = Cvar_Get( "rpc_railScenery", "1", CVAR_ARCHIVE_ND, "Buildings fly past on maps made for it, t1_rail (the tram), as in singleplayer" );
}
