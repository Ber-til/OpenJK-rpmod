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

// cl_space.cpp -- space travel: space drawn where a ship map's sky is, and (to come) the flight itself
//
// Space outside a ship map: before each world view, the space scene (its sky box, planets, ships)
// is drawn as the view's sky, the way a map's 3D skybox is: the renderer leaves the map's sky
// surfaces out and space shows through them (re->ext.SkySceneMark / RenderSkyScene).

#include "cl_space.h"

#define SP_BOX		1024.0f		// the sky box's half size round the camera (the scene's far plane is beyond it)

static const char *spFaces[6] = { "rt", "lf", "bk", "ft", "up", "dn" };	// the renderer's order: +X -X +Y -Y up down

static struct {
	qboolean	skyTest;			// /space skytest: space as the sky, a ship going round
	qboolean	skyShown;			// the world's sky is ours now
	qhandle_t	face[6];
	qhandle_t	ship;
	char		sky[MAX_QPATH];
} sp;

static void SP_Register( void ) {
	for ( int i = 0; i < 6; i++ ) {
		// the content's own face shaders (depth written, so ships in front of the box stay in front)
		sp.face[i] = re->RegisterShader( va( "space/sky_%s_%s", sp.sky, spFaces[i] ) );
		if ( !sp.face[i] )
			sp.face[i] = re->RegisterShaderNoMip( va( "textures/skies/%s_%s", sp.sky, spFaces[i] ) );
	}
	sp.ship = re->RegisterModel( "models/map_objects/ships/x_wing_nogear.md3" );
}

// a point of the sky box's face axis at s, t (-1..1), as the renderer's own sky box has it
static void SP_SkyVec( float s, float t, int axis, vec3_t out ) {
	static const int stToVec[6][3] = { { 3, -1, 2 }, { -3, 1, 2 }, { 1, 3, 2 }, { -1, -3, 2 }, { -2, -1, 3 }, { 2, -1, -3 } };
	const vec3_t b = { s * SP_BOX, t * SP_BOX, SP_BOX };

	for ( int j = 0; j < 3; j++ ) {
		const int k = stToVec[axis][j];

		out[j] = k < 0 ? -b[-k - 1] : b[k - 1];
	}
}

// the sky box round the camera, at the scene's origin
static void SP_AddSkyBox( void ) {
	static const float corners[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };

	for ( int f = 0; f < 6; f++ ) {
		polyVert_t v[4];

		if ( !sp.face[f] )
			continue;
		memset( v, 0, sizeof( v ) );
		for ( int c = 0; c < 4; c++ ) {
			SP_SkyVec( corners[c][0], corners[c][1], f, v[c].xyz );
			v[c].st[0] = ( corners[c][0] + 1.0f ) * 0.5f;
			v[c].st[1] = 1.0f - ( corners[c][1] + 1.0f ) * 0.5f;
			v[c].modulate[0] = v[c].modulate[1] = v[c].modulate[2] = v[c].modulate[3] = 255;
		}
		re->AddPolyToScene( sp.face[f], 4, v, 1 );
	}
}

// before a world view: space drawn as its sky. The camera turns as the view does; space doesn't move
// with it, it's around (later: the ship's place and facing)
void CL_Space_SkyScene( const refdef_t *fd ) {
	refdef_t sky;

	if ( !re->ext.SkySceneMark || !re->ext.RenderSkyScene )
		return;
	if ( !sp.skyTest ) {
		if ( sp.skyShown ) {
			re->ext.RenderSkyScene( NULL );
			sp.skyShown = qfalse;
		}
		return;
	}
	if ( fd->rdflags & ( RDF_NOWORLDMODEL | RDF_SKYBOXPORTAL | RDF_AUTOMAP ) )
		return;

	re->ext.SkySceneMark();
	SP_AddSkyBox();
	// a ship going round, a little above the camera
	if ( sp.ship ) {
		refEntity_t ent;
		const float a = cls.realtime * 0.0004f;
		vec3_t angles;

		memset( &ent, 0, sizeof( ent ) );
		ent.reType = RT_MODEL;
		ent.hModel = sp.ship;
		// in front of the camera, swinging a little from side to side
		VectorScale( fd->viewaxis[0], 300.0f, ent.origin );
		VectorMA( ent.origin, sinf( a * 3.0f ) * 80.0f, fd->viewaxis[1], ent.origin );
		VectorCopy( ent.origin, ent.oldorigin );
		VectorSet( angles, 0.0f, RAD2DEG( a ) + 90.0f, 25.0f );
		AnglesToAxis( angles, ent.axis );
		ent.renderfx = RF_NOSHADOW | RF_LIGHTING_ORIGIN;
		VectorCopy( ent.origin, ent.lightingOrigin );
		ent.shaderRGBA[0] = ent.shaderRGBA[1] = ent.shaderRGBA[2] = ent.shaderRGBA[3] = 255;
		re->AddRefEntityToScene( &ent );
	}

	sky = *fd;
	VectorClear( sky.vieworg );
	memset( sky.areamask, 0, sizeof( sky.areamask ) );
	re->ext.RenderSkyScene( &sky );
	sp.skyShown = qtrue;
}

static void SP_SkyTest_f( void ) {
	sp.skyTest = (qboolean)!sp.skyTest;
	if ( Cmd_Argc() > 1 )
		Q_strncpyz( sp.sky, Cmd_Argv( 1 ), sizeof( sp.sky ) );
	if ( sp.skyTest )
		SP_Register();
	Com_Printf( "space: sky test %s (%s)\n", sp.skyTest ? "on" : "off", sp.sky );
}

void CL_Space_RendererRestarted( void ) {
	if ( sp.skyTest )
		SP_Register();
	sp.skyShown = qfalse;
}

void CL_Space_Init( void ) {
	memset( &sp, 0, sizeof( sp ) );
	Q_strncpyz( sp.sky, "space", sizeof( sp.sky ) );
	Cmd_AddCommand( "spaceskytest", SP_SkyTest_f, "Space travel test: space drawn as the sky [sky name]" );
}
