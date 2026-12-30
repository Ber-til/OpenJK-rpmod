#version 450
#extension GL_GOOGLE_include_directive : enable

// OpenJK-rpmod: the clouds with depth (vk_rpmod_post.cpp, r_cloudDetail 1 to 3), at half the view's size: a layer
// from 1.4 to 3.6 km up, looked through a step at a time, each step lit by what of the sun's light comes
// through the cloud before it. A different start for each pixel and frame, evened out over the frames by
// what the last ones had there, turned as the view has turned. Out: their light, and how much of what's
// behind them is left (-100: no sky near here, not worked out). sky.frag puts them over the sky.

#include "view.glsl"

layout(set = 0, binding = 0) uniform sampler2D sourceTexture;		// the view so far
layout(set = 1, binding = 0) uniform sampler2D distanceTexture;
#define SKY_TABLE_SET 2
#include "skytable.glsl"
layout(set = 3, binding = 0) uniform sampler3D noiseTexture;
layout(set = 4, binding = 0) uniform sampler2D beforeTexture;		// the frame before's

// rect: the view's pixels, full size; a: tan half fov across and down, this frame's shake, how fine 1 to 3 and
// where the lightning is from (its fraction)
// right, down, fwd: the camera's axes in the world; in w: cover, the drift x and y
// was: a world direction to where it was in the frame before: x and y of the view -1 to 1, both to be divided by
// the third; in w: rain, the lightning, how much of the frame before is kept (below 0: a composed sky, less 1)
layout(push_constant) uniform Params {
	vec4 rect;
	vec4 a;
	vec4 right;
	vec4 down;
	vec4 fwd;
	vec4 was[3];
} pc;

layout(location = 0) out vec4 out_color;

const float LOW = 1.4, HIGH = 3.6, GROUND = 6360.0;

vec4 Noise( vec3 p ) { return textureLod( noiseTexture, p, 0.0 ); }

float Dense( vec3 p, float cover, float rain, bool fine )
{
	const float h = ( p.z - LOW ) / ( HIGH - LOW );

	if ( h <= 0.0 || h >= 1.0 )
		return 0.0;
	const float where = Noise( vec3( p.xy / 41.0, 0.31 ) ).b * 0.65 + Noise( vec3( p.yx / 17.0, 0.77 ) ).b * 0.35;
	const float here = clamp( cover * 1.12 + ( where - 0.5 ) * 2.6 * ( 1.0 - cover * 0.75 ), 0.0, 1.0 );
	if ( here <= 0.02 )
		return 0.0;
	// flat below, heaped above, the higher the more there is of it
	const float base = 0.16 * Noise( vec3( p.xy / 5.3, 0.55 ) ).b;
	const float shape = smoothstep( base, base + 0.07, h ) * ( 1.0 - smoothstep( mix( 0.12, 0.62, here ), mix( 0.45, 1.0, here ), h ) );
	float v = Noise( p / vec3( 7.3, 7.3, 5.2 ) ).r;
	v = clamp( ( v * shape - ( 1.0 - mix( 0.20, 0.74, here ) ) ) / 0.26, 0.0, 1.0 );
	if ( v <= 0.0 )
		return 0.0;
	if ( fine )
		v = clamp( v - ( 1.0 - Noise( p / 1.55 + 0.3 ).g * 0.65 - Noise( p / 0.62 ).g * 0.35 ) * 0.75 * ( 1.0 - v ), 0.0, 1.0 );
	return v * ( 1.0 + rain * 0.6 );
}

float Glows( float facing, float g ) { return ( 1.0 - g * g ) / pow( 1.0 + g * g - 2.0 * g * facing, 1.5 ); }

vec4 Clouds( vec3 d, vec3 air, float cover, vec2 drift, float rain, float flash, float flashFrom, int fine, float shake )
{
	const vec4 n0 = SkyNumber( 0 ), n1 = SkyNumber( 1 );
	const vec3 light = n0.rgb, way = n1.xyz, mean = SkyNumber( 2 ).rgb;
	const float b = GROUND * d.z;
	const float t0 = sqrt( b * b + 2.0 * GROUND * LOW ) - b, t1 = min( sqrt( b * b + 2.0 * GROUND * HIGH ) - b, t0 + 14.0 );

	if ( t0 > 70.0 )
		return vec4( 0.0, 0.0, 0.0, 1.0 );
	const vec3 to = normalize( vec3( way.xy, max( way.z, 0.10 ) ) );
	const float facing = dot( d, way );
	const float phase = mix( Glows( facing, 0.72 ) * 0.42, Glows( facing, -0.25 ), 0.55 );
	const vec3 bolt = vec3( cos( flashFrom * 6.283 ) * 7.0, sin( flashFrom * 6.283 ) * 7.0, 2.0 );
	const vec3 around = mix( mean, dot( mean, vec3( 0.3, 0.59, 0.11 ) ) * vec3( 0.96, 0.99, 1.03 ), 0.35 + 0.5 * smoothstep( 0.4, 1.0, cover ) ) * mix( 1.0, 0.55, rain )
		* mix( 1.0, 0.5, n0.w * ( 1.0 - clamp( dot( SkyNumber( 3 ).rgb, vec3( 0.5 ) ), 0.0, 1.0 ) ) );		// darker than the stars' sky with no moon up
	const int steps = fine <= 1 ? 16 : fine == 2 ? 30 : 52, rays = fine <= 1 ? 2 : fine == 2 ? 3 : 5;
	const float len = ( t1 - t0 ) / float( steps );
	vec3 sum = vec3( 0.0 );
	float left = 1.0, far = 0.0, weight = 0.0;

	for ( int i = 0; i < steps && left > 0.02; i++ ) {
		const float t = t0 + ( float( i ) + shake ) * len;
		vec3 p = d * t;
		p.z = sqrt( GROUND * GROUND + 2.0 * GROUND * p.z + t * t ) - GROUND;
		p.xy += drift;
		const float thick = Dense( p, cover, rain, true );
		if ( thick <= 0.003 )
			continue;
		float before = 0.0, u = 0.10;
		for ( int k = 0; k < rays; k++ ) {
			before += Dense( p + to * u, cover, rain, false ) * u * 1.3;
			u *= rays > 3 ? 1.9 : 2.6;
		}
		const float h = clamp( ( p.z - LOW ) / ( HIGH - LOW ), 0.0, 1.0 ), depth = before * 7.0;
		// light that was scattered many times comes through further and from all sides
		const float sun = exp( -depth ) * phase + exp( -depth * 0.28 ) * 0.38 + exp( -depth * 0.08 ) * 0.10;
		vec3 its = light * sun * 1.75 + around * mix( 0.26, 1.35, sqrt( h ) );
		if ( flash > 0.0 ) {
			const vec3 off = p - vec3( drift, 0.0 ) - bolt;
			its += vec3( 0.62, 0.74, 1.0 ) * flash * ( 5.5 * exp( -dot( off, off ) / 7.0 ) + 0.10 );
		}
		const float stops = 1.0 - exp( -thick * len * 15.0 );
		sum += left * stops * its;
		far += left * stops * t;
		weight += left * stops;
		left *= 1.0 - stops;
	}
	if ( weight < 0.001 )
		return vec4( 0.0, 0.0, 0.0, 1.0 );
	// the farther, the more air before them
	sum = mix( air * weight, sum, exp( -far / weight / 24.0 ) );
	const float fade = smoothstep( 70.0, 34.0, t0 ) * smoothstep( 0.0, 0.02, d.z );
	return vec4( sum * fade, mix( 1.0, left, fade ) );
}

bool SkyAt( vec2 p, float far )
{
	return texelFetch( distanceTexture, ivec2( ClampToView( p, pc.rect ) ), 0 ).r >= far;
}

void main()
{
	const vec2 p = gl_FragCoord.xy * 2.0;		// in the view's own pixels, a corner between four
	const vec3 v = ViewPoint( p, 1.0, pc.rect, pc.a.xy );
	const vec3 d = normalize( pc.right.xyz * v.x + pc.down.xyz * v.y + pc.fwd.xyz * v.z );
	const float cover = pc.right.w, rain = pc.was[0].w, flash = pc.was[1].w;
	const bool composed = pc.was[2].w < 0.0;
	const float keep = composed ? -1.0 - pc.was[2].w : pc.was[2].w;
	const float far = SkyNumber( 3 ).w;			// from how far on it's sky

	out_color = vec4( 0.0, 0.0, 0.0, -100.0 );
	if ( d.z <= 0.002 ) {
		out_color.a = 1.0;
		return;
	}
	// only where some sky shows, or is about to
	const bool here = SkyAt( p, far );
	bool near = here;
	for ( int i = 0; i < 8 && !near; i++ ) {
		const float a = float( i ) * 0.7854;
		near = SkyAt( p + vec2( cos( a ), sin( a ) ) * ( ( i & 1 ) == 0 ? 6.0 : 14.0 ), far );
	}
	if ( !near )
		return;

	vec3 air;
	if ( composed ) {
		// toward the hour's sun: only its side matters here
		air = SkyFront( d, SkyAir( d, SkyNumber( 4 ).xyz ), cover, rain );
	} else {
		air = here ? ToLinear( texelFetch( sourceTexture, ivec2( ClampToView( p, pc.rect ) ), 0 ).rgb ) : SkyNumber( 2 ).rgb;
	}
	const float shake = fract( PixelNoise( gl_FragCoord.xy ) + pc.a.z );
	vec4 c = Clouds( d, air, cover, vec2( pc.down.w, pc.fwd.w ), rain, flash, fract( pc.a.w ), int( pc.a.w ), shake );

	if ( keep > 0.0 ) {
		const vec3 w = vec3( dot( pc.was[0].xyz, d ), dot( pc.was[1].xyz, d ), dot( pc.was[2].xyz, d ) );
		if ( w.z > 0.0 ) {
			const vec2 ndc = w.xy / w.z;
			const vec2 size = vec2( textureSize( beforeTexture, 0 ) );
			const vec2 at = ( pc.rect.xy + ( ndc * 0.5 + 0.5 ) * ( pc.rect.zw - pc.rect.xy ) ) * 0.5;
			if ( at.x > pc.rect.x * 0.5 + 1.0 && at.y > pc.rect.y * 0.5 + 1.0 && at.x < pc.rect.z * 0.5 - 1.0 && at.y < pc.rect.w * 0.5 - 1.0 ) {
				const vec4 before = textureLod( beforeTexture, at / size, 0.0 );
				if ( before.a >= 0.0 )
					c = mix( c, before, keep );
			}
		}
	}
	out_color = c;
}
