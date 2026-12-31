#version 450
#extension GL_GOOGLE_include_directive : enable

// OpenJK-rpmod: surface relief in the map's stored light (r_relief 2). The map's lit surfaces drawn once
// more over the picture, which is multiplied by twice what comes out here: 0.5 leaves it as it is, less
// darkens, more brightens. The texture's brightness is taken as height, as the lights' own relief has it
// (light_frag.tmpl); where the light comes from is the map's light grid's, in a 3D image. light_vert.tmpl
// is the vertex shader.

#include "../global.h"

layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_MAIN_BINDING) uniform UBO {
	vec4 eyePos;
	vec4 toGrid[3];				// rows: a point here to the light grid's image, 0 to 1
	vec4 fogDistanceVector;
	vec4 fogDepthVector;
	vec4 fogEyeT;
	vec4 fogColor;
	mat4 modelMatrix;
	vec4 relief;				// how steep the fine and the broad relief are, how dark low places, all of it's strength
};

layout(set = VK_DESC_TEXTURE0, binding = 0) uniform sampler2D texture0;
layout(set = VK_DESC_TEXTURE1, binding = 0) uniform sampler2D fogtexture;
layout(set = VK_DESC_TEXTURE2, binding = 0) uniform sampler3D gridTexture;	// rgb: toward the light, a: how much of the light that is

layout(location = 0) centroid in vec2 frag_tex_coord;
layout(location = 1) in vec3 N;
layout(location = 3) in vec4 V;
#ifdef USE_FOG
layout(location = 4) in vec2 fog_tex_coord;

layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_CAMERA_BINDING) uniform Camera {
	vkUniformCamera_t u_camera;
};
layout(set = VK_DESC_UNIFORM, binding = VK_DESC_UNIFORM_FOGS_BINDING) uniform Fog {
	vkUniformFog_t u_fogs;
};
layout (constant_id = 5) const int hw_fog = 0;
const int acff = 0;
#include "../common/fog.glsl"
#endif

layout(location = 0) out vec4 out_color;

const vec3 lumW = vec3( 0.299, 0.587, 0.114 );

float Lum( vec2 uv, float lod )
{
	return dot( textureLod( texture0, uv, lod ).rgb, lumW );
}

void main()
{
	const vec2 uv = frag_tex_coord;
	const float lod = max( textureQueryLod( texture0, uv ).y, 0.0 );
	// nothing left of the relief so far away
	const float near = 1.0 - smoothstep( 3.5, 6.0, lod );

	// the surface across a pixel, and from that along the texture
	const vec3 sX = dFdx( -V.xyz ), sY = dFdy( -V.xyz );
	const vec2 dx = dFdx( uv ), dy = dFdy( uv );
	const float det = dx.x * dy.y - dy.x * dx.y;
	const vec3 Pu = sX * dy.y - sY * dx.y, Pv = sY * dx.x - sX * dy.x;	// times det
	const float lu = length( Pu ), lv = length( Pv );

	if ( near <= 0.0 || abs( det ) < 1e-14 || lu <= 0.0 || lv <= 0.0 ) {
		out_color = vec4( 0.5 );
		return;
	}
	const float s = sign( det );
	const vec3 T = Pu * ( s / lu ), B = Pv * ( s / lv );
	const vec2 perUv = vec2( lu, lv ) / abs( det );			// world units

	vec3 n = normalize( N );
	if ( dot( n, V.xyz ) < 0.0 )
		n = -n;

	// heights: brightness beside what's usual around, so dark textures have as much relief as light ones
	const vec2 texel = 1.0 / vec2( textureSize( texture0, 0 ) );
	const float usual = Lum( uv, lod + 5.0 );
	const float scale = 0.5 / ( usual + 0.05 );
	const vec2 f = texel * exp2( lod );
	const vec2 b = f * 4.0;
	const float lodB = lod + 2.0;
	const vec2 slopeF = vec2( Lum( uv + vec2( f.x, 0.0 ), lod ) - Lum( uv - vec2( f.x, 0.0 ), lod ),
		Lum( uv + vec2( 0.0, f.y ), lod ) - Lum( uv - vec2( 0.0, f.y ), lod ) ) * scale;
	const vec2 slopeB = vec2( Lum( uv + vec2( b.x, 0.0 ), lodB ) - Lum( uv - vec2( b.x, 0.0 ), lodB ),
		Lum( uv + vec2( 0.0, b.y ), lodB ) - Lum( uv - vec2( 0.0, b.y ), lodB ) ) * scale;
	vec2 slope = slopeF * relief.x + slopeB * relief.y;
	slope /= max( 1.0, length( slope ) / 1.2 );
	const vec3 rough = normalize( n - slope.x * T - slope.y * B );

	// where the light comes from
	const vec4 p = vec4( eyePos.xyz - V.xyz, 1.0 );
	const vec4 grid = texture( gridTexture, vec3( dot( toGrid[0], p ), dot( toGrid[1], p ), dot( toGrid[2], p ) ) );
	const vec3 way = grid.rgb * 2.0 - 1.0;
	const vec3 wx = normalize( toGrid[0].xyz ), wy = normalize( toGrid[1].xyz ), wz = normalize( toGrid[2].xyz );
	const float most = sqrt( grid.a );
	// and a little from above, as light bounced about does
	vec3 L = ( way.x * wx + way.y * wy + way.z * wz ) * most + wz * 0.2;
	// from behind the surface it lights something else: what's left comes along it
	const float front = dot( L, n );
	L -= n * min( front, 0.0 );
	L *= clamp( 1.0 + front * 1.5, 0.0, 1.0 );

	const float bias = 0.25 + 0.4 * ( 1.0 - most );
	float shade = ( bias + max( dot( rough, L ), 0.0 ) ) / ( bias + max( dot( n, L ), 0.0 ) );

	// low places get less of it
	const float h0 = Lum( uv, lod + 1.0 ) * scale;
	shade *= clamp( 1.0 + ( h0 - usual * scale ) * relief.z, 0.7, 1.2 );

	// and what stands higher toward the light shades them
	const vec2 along = vec2( dot( L, T ), dot( L, B ) );
	const float flat_ = length( along );
	if ( flat_ > 0.05 && relief.z > 0.0 ) {
		const float unit = max( f.x * perUv.x, f.y * perUv.y );		// a texel, in world units
		const float deep = unit * 3.0 * ( relief.x + relief.y );		// from low to high
		const float rise = max( dot( L, n ), 0.05 ) / flat_;
		const vec2 go = along / flat_ / perUv;
		float hidden = 0.0;

		for ( int i = 1; i <= 6; i++ ) {
			const float t = unit * 1.5 * float( i );
			const float over = ( Lum( uv + go * t, lod + 1.0 ) * scale - h0 ) * deep - rise * t;
			hidden = max( hidden, over * ( 1.0 - float( i ) / 8.0 ) );
		}
		shade *= 1.0 - 0.4 * most * clamp( hidden / ( unit * 1.5 ), 0.0, 1.0 );
	}

	float amount = near * relief.w;
#ifdef USE_FOG
	vec4 fog;

	if ( hw_fog == 1 ) {
		const vec3 world = u_camera.viewOrigin.xyz - vec3( dot( wx, V.xyz ), dot( wy, V.xyz ), dot( wz, V.xyz ) );
		fog = CalcFog( u_camera.viewOrigin.xyz, world, u_fogs.fogs[int( fogDistanceVector[1] )] );
	} else {
		fog = vec4( fogColor.rgb, texture( fogtexture, fog_tex_coord ).a );
	}
	// the picture is the surface and the fog before it: only as much as the surface is of it. How well
	// lit it is isn't known here: as most of a map is
	const float surface = ( 1.0 - fog.a ) * usual * 0.4;
	amount *= surface / max( surface + fog.a * dot( fog.rgb, lumW ), 1e-4 );
#endif
	shade = clamp( mix( 1.0, shade, amount ), 0.3, 1.9 );
	out_color = vec4( vec3( shade * 0.5 ), 0.5 );
}
