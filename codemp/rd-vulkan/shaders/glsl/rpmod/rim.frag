#version 450
#extension GL_GOOGLE_include_directive : enable

// OpenJK-rpmod: rim light (r_rimLight): a character's or another model's outline, in front of what's
// farther, catches light: more of its own colour, and some of the light behind it. After
// DevoJK's (GPLv2), whose materials do it. From the distances image, the models' own depth and the view;
// added to it.

#include "view.glsl"

layout(set = 0, binding = 0) uniform sampler2D sceneTexture;
layout(set = 1, binding = 0) uniform sampler2D distanceTexture;
layout(set = 2, binding = 0) uniform sampler2D modelDepth;		// the models' depth alone, 1 where none

// rect: the view's pixels; a: tan half fov across and down, the near plane, strength; b: the far plane,
// 1 with anti-aliasing (MSAA)
layout(push_constant) uniform Params {
	vec4 rect;
	vec4 a;
	vec4 b;
} pc;

layout(location = 0) out vec4 out_color;

const float WIDTH = 3.0;		// how far in from the outline, world units

float Dist( vec2 p )
{
	return texelFetch( distanceTexture, ivec2( ClampToView( p, pc.rect ) ), 0 ).r;
}

void main()
{
	const vec2 p = floor( gl_FragCoord.xy ) + 0.5;
	const float z = Dist( p );
	const float fade = 1.0 - smoothstep( 700.0, 1600.0, z );

	out_color = vec4( 0.0 );
	if ( fade <= 0.0 || z < 8.0 )
		return;

	// a model is what this pixel shows
	const float zNear = pc.a.z, zFar = pc.b.x;
	const float d = texelFetch( modelDepth, ivec2( p ), 0 ).r;
	if ( d >= 0.99999 || abs( zNear * zFar / ( zFar - d * ( zFar - zNear ) ) - z ) > max( 2.0, z * 0.01 ) )
		return;

	// how much of what's round about is farther, more of it nearer the outline, and its light. By that and
	// not by the way the surface faces: a model's flat triangles would show in it
	const float px = clamp( WIDTH / ( z * pc.a.y ) * 0.5 * ( pc.rect.w - pc.rect.y ), 1.5, 48.0 );
	vec3 behind = vec3( 0.0 );
	vec2 outward = vec2( 0.0 );
	float open = 0.0, all = 0.0;

	for ( int ring = 0; ring < 4; ring++ ) {
		const float reach = ( float( ring ) + 1.0 ) * 0.25;
		const float weight = 1.25 - reach;

		for ( int i = 0; i < 12; i++ ) {
			const float at = ( float( i ) + 0.5 * float( ring & 1 ) ) * 0.5235988;
			const vec2 way = vec2( cos( at ), sin( at ) );
			const vec2 q = p + way * px * reach;
			const float w = smoothstep( 12.0, 40.0, Dist( q ) - z ) * weight;

			all += weight;
			if ( w > 0.0 ) {
				open += w;
				outward += way * w;
				behind += texelFetch( sceneTexture, ivec2( ClampToView( q, pc.rect ) ), 0 ).rgb * w;
			}
		}
	}
	if ( open <= 0.0 )
		return;

	const float edge = clamp( open / all * 2.2, 0.0, 1.0 );
	const float rim = edge * edge * fade * pc.a.w;
	vec3 own = texelFetch( sceneTexture, ivec2( p ), 0 ).rgb;
	float part = 1.0;

	// anti-aliased, a pixel on the outline has the model's depth but a mix of its colour and what's behind
	// it: only the model's part of it is lit, or it'd be brighter than either, a dotted line along it
	if ( pc.b.y > 0.0 && dot( outward, outward ) > 1e-6 ) {
		const vec2 o = normalize( outward );

		if ( Dist( p + o * 1.5 ) - z > 12.0 ) {
			const vec2 q = p - o * 1.5;
			const vec3 inner = abs( Dist( q ) - z ) < 12.0 ? texelFetch( sceneTexture, ivec2( ClampToView( q, pc.rect ) ), 0 ).rgb : own;
			const vec3 outer = texelFetch( sceneTexture, ivec2( ClampToView( p + o * 1.5, pc.rect ) ), 0 ).rgb;
			const vec3 span = inner - outer;

			part = clamp( dot( own - outer, span ) / max( dot( span, span ), 1e-4 ), 0.0, 1.0 );
			own = inner;
		}
	}

	out_color = vec4( ( own * 0.9 + min( behind / open, vec3( 1.0 ) ) * 0.25 ) * rim * part, 0.0 );
}
