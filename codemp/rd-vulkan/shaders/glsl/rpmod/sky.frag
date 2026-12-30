#version 450
#extension GL_GOOGLE_include_directive : enable

// OpenJK-rpmod: the sky, taken further (vk_rpmod_post.cpp), where the view shows sky:
//   sharpening   the map's skybox, often a small picture blown up, crisper (r_skySharpen)
//   the air      a sky of the sun's place in place of the map's (the composer's "sky composed"), from how air
//                scatters light (skytable.glsl): blue by day, red and orange at dusk, deep blue at night, with
//                stars and their galaxy; the time from the sky composer, else the map's sun
//   objects      the sky composer's (/skycomposer), all drawn from their numbers (skythings.glsl)
//   clouds       with depth, from clouds.frag's picture, or one flat layer (r_cloudDetail 0); drifting with
//                the wind, lit by the sun, darker in rain, lightning in them (r_clouds, or the composer's)

#include "view.glsl"
#include "skycommon.glsl"

layout(set = 0, binding = 0) uniform sampler2D sourceTexture;	// the view so far
layout(set = 1, binding = 0) uniform sampler2D distanceTexture;
#define SKY_TABLE_SET 2
#include "skytable.glsl"
layout(set = 3, binding = 0) uniform sampler3D noiseTexture;
layout(set = 4, binding = 0) uniform sampler2D cloudTexture;	// clouds.frag's, half the size

// rect: the view's pixels; a: tan half fov across and down, far plane, time in seconds
// right, down, fwd: the camera's axes in the world, in w its x and y, and how old the lightning is
// sun: toward the hour's sun in the world, w 1 for a composed sky
// b: cloud cover 0 to 1, the wind's drift x and y, how many objects (and 100 for clouds with depth)
// c: sharpening, rain 0 to 1, lightning 0 to 1, where it's from
layout(push_constant) uniform Params {
	vec4 rect;
	vec4 a;
	vec4 right;
	vec4 down;
	vec4 fwd;
	vec4 sun;
	vec4 b;
	vec4 c;
} pc;

layout(location = 0) out vec4 out_color;

#define OBJ_PLANET		0
#define OBJ_GAS			1
#define OBJ_MOON		2
#define OBJ_SUN			3
#define OBJ_STATION		4
#define OBJ_NEBULA		5
#define OBJ_FLEET		6
#define OBJ_RINGED		7
#define OBJ_RAINBOW		8

const float CLOUD_HEIGHT = 2600.0;

vec3 Source( vec2 p )
{
	return texelFetch( sourceTexture, ivec2( ClampToView( p, pc.rect ) ), 0 ).rgb;
}

float Dist( vec2 p )
{
	return texelFetch( distanceTexture, ivec2( ClampToView( p, pc.rect ) ), 0 ).r;
}

bool IsSky( vec2 p )
{
	return Dist( p ) >= pc.a.z * 0.99;
}

vec3 ToWorld( vec3 v )
{
	return pc.right.xyz * v.x + pc.down.xyz * v.y + pc.fwd.xyz * v.z;
}

vec4 Noise( vec3 p ) { return textureLod( noiseTexture, p, 0.0 ); }

// how much of the sky a pixel is, at the middle of the view
float PixelAngle() { return 2.0 * pc.a.y / ( pc.rect.w - pc.rect.y ); }

#define OBJ_PLANET		0
#define OBJ_GAS			1
#define OBJ_MOON		2
#define OBJ_SUN			3
#define OBJ_STATION		4
#define OBJ_NEBULA		5
#define OBJ_FLEET		6
#define OBJ_RINGED		7
#define OBJ_RAINBOW		8

#include "skythings.glsl"

Thing ThingAt( int i )
{
	const vec4 a = texelFetch( skyTable, ivec2( i * 4, 0 ), 0 ), b = texelFetch( skyTable, ivec2( i * 4 + 1, 0 ), 0 ), e = texelFetch( skyTable, ivec2( i * 4 + 2, 0 ), 0 );
	Thing o;

	o.Way = normalize( a.xyz + vec3( 0.0, 0.0, 1e-5 ) );
	o.Size = max( a.w, 0.0005 );
	o.Color = ToLinear( b.rgb );
	o.Kind = int( b.w + 0.5 );
	o.Seed = e.x;
	o.Tilt = e.y;
	o.Rings = e.z;
	o.Right = normalize( cross( abs( o.Way.z ) < 0.95 ? vec3( 0.0, 0.0, 1.0 ) : vec3( 1.0, 0.0, 0.0 ), o.Way ) );
	o.Up = cross( o.Way, o.Right );
	return o;
}

// the plain clouds: one flat layer (r_cloudDetail 0, or until the noise is worked out). In the screen's colours
vec3 FlatClouds( vec3 c, vec3 d, vec3 sun )
{
	const vec2 at = vec2( pc.right.w, pc.down.w ) + d.xy * ( CLOUD_HEIGHT / d.z );
	const vec2 wind = pc.b.yz;
	const float dens = CloudDensity( at, pc.b.x, wind );

	if ( dens <= 0.0 )
		return c;
	// light through the cloud toward the sun: thicker, darker
	float toward = 0.0;
	const vec2 step = normalize( sun.xy + 1e-4 ) * 300.0;
	for ( int k = 1; k <= 3; k++ )
		toward += CloudDensity( at + step * float( k ), pc.b.x, wind );
	const float light = exp( -toward * 0.9 ) * ( 0.4 + 0.6 * SkyDay( sun ) );
	const vec3 ambient = SkyColor( vec3( 0.0, 0.0, 1.0 ), sun ) * 0.9 + vec3( 0.02 );
	vec3 cloud = mix( ambient * 0.55, SunColor( sun ) * 1.1 + ambient * 0.4, light );
	// the sun's side brighter, as light comes through their edges
	cloud += SunColor( sun ) * pow( max( dot( d, sun ), 0.0 ), 8.0 ) * ( 1.0 - dens ) * 0.6;
	// rain: heavy and grey, lightning lighting them up from inside
	cloud = mix( cloud, cloud * vec3( 0.45, 0.47, 0.52 ), pc.c.y );
	cloud += vec3( 0.75, 0.8, 1.0 ) * pc.c.z * dens * ( 0.5 + 0.5 * SkyNoise( at / 1500.0 ) );
	return mix( c, cloud, clamp( dens * 1.15, 0.0, 1.0 ) * smoothstep( 0.01, 0.2, d.z ) );
}

void main()
{
	const vec2 p = floor( gl_FragCoord.xy ) + 0.5;
	vec3 c = Source( p );

	out_color = vec4( c, 1.0 );
	if ( !IsSky( p ) )
		return;

	// the skybox sharpened, from its sky neighbours only
	if ( pc.c.x > 0.0 ) {
		vec3 sum = vec3( 0.0 );
		float n = 0.0;
		const vec2 o[4] = vec2[4]( vec2( 1.0, 0.0 ), vec2( -1.0, 0.0 ), vec2( 0.0, 1.0 ), vec2( 0.0, -1.0 ) );
		for ( int i = 0; i < 4; i++ ) {
			if ( IsSky( p + o[i] ) ) {
				sum += Source( p + o[i] );
				n += 1.0;
			}
		}
		if ( n > 0.0 )
			c = max( c + ( c - sum / n ) * pc.c.x, 0.0 );
	}

	const vec3 d = normalize( ToWorld( ViewPoint( p, 1.0, pc.rect, pc.a.xy ) ) );
	const vec3 sun = normalize( pc.sun.xyz );
	const float cover = pc.b.x;
	const bool composed = pc.sun.w > 0.0, deep = pc.b.w >= 100.0;		// deep: the clouds with depth
	const int things = min( int( pc.b.w ) % 100, 16 );

	if ( !composed && things == 0 && !deep && pc.c.z <= 0.0 ) {
		out_color = vec4( cover > 0.0 && d.z > 0.01 ? FlatClouds( c, d, sun ) : c, 1.0 );
		return;
	}

	const vec3 own = c;		// the map's sky, left as it is where nothing is put over it
	vec3 front;				// the air in front of what's out there
	Sky S;
	S.Hour = sun;
	S.Mean = SkyNumber( 2 ).rgb;
	S.Moon = SkyNumber( 3 ).rgb;
	S.Night = SkyNumber( 0 ).w;
	S.Time = pc.a.w;
	S.Flash = pc.c.z;
	S.FlashFrom = pc.c.w;
	S.FlashAge = pc.fwd.w;
	if ( composed ) {
		c = SkyAir( d, sun );
		front = SkyFront( d, c, cover, pc.c.y );
		// a closed sky has none of it, down to where it's too far to see it's cloud
		c = mix( c, front, 1.0 - smoothstep( 0.045, 0.12, d.z ) );
		if ( S.Night > 0.0 && d.z > -0.02 )
			c += SkyStars( S, d );
	} else {
		c = ToLinear( c );
		// a bright sky hides what's faint, and what's put in it is seen through some of it
		S.Night = Sat( 1.0 - dot( c, vec3( 3.0 ) ) );
		S.Mean = vec3( 0.18 );
		front = c * 0.35;
	}
	const vec3 plain = c;

	for ( int i = 0; i < things; i++ ) {
		const Thing o = ThingAt( i );
		if ( o.Kind == OBJ_NEBULA )
			c = SkyNebula( o, d, c, Sat( S.Night + 0.12 ) );
	}
	for ( int i = 0; i < things; i++ ) {
		const Thing o = ThingAt( i );
		if ( o.Kind == OBJ_SUN )
			c += SkySunDisc( d, o.Way, max( o.Size, 0.004 ), o.Color * ( composed ? mix( 0.06, 1.0, 1.0 - S.Night ) : 1.0 ) );
		else if ( o.Kind == OBJ_RAINBOW )
			c = SkyRainbow( S, o, d, c );
		else if ( o.Kind != OBJ_NEBULA && o.Kind != OBJ_FLEET )
			c = SkyBall( S, o, d, c, front );
	}
	int fleets = 0;
	Thing last;
	for ( int i = 0; i < things; i++ ) {
		const Thing o = ThingAt( i );
		if ( o.Kind == OBJ_FLEET ) {
			c = SkyFleet( S, o, d, c, front );
			if ( fleets > 0 )		// two near each other fight
				c += SkyFight( S, last, o, d, fleets );
			last = o;
			fleets++;
		}
	}

	if ( deep && d.z > 0.004 ) {
		const vec2 size = vec2( textureSize( cloudTexture, 0 ) );
		const vec4 k = textureLod( cloudTexture, p * 0.5 / size, 0.0 );
		if ( k.a >= 0.0 )
			c = c * k.a + k.rgb;
	}
	c += SkyBolt( S, d );

	c = composed || any( notEqual( c, plain ) ) ? ToScreen( c ) : own;
	if ( !deep && cover > 0.0 && d.z > 0.01 )
		c = FlatClouds( c, d, sun );
	// a night's slow shades don't step
	if ( composed )
		c += ( PixelNoise( p ) - 0.5 ) / 255.0;
	out_color = vec4( max( c, vec3( 0.0 ) ), 1.0 );
}
