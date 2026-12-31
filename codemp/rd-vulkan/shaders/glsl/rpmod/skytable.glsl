// OpenJK-rpmod: the composed sky's numbers and its air, for sky.frag, clouds.frag and aerial.frag, from the sky
// composer's table (vk_rpmod_post.cpp RP_SkyNumbers). Row 0: its objects, four texels each. Row 1: 0 the
// sun's or the moon's light, how much night; 1 toward it, how bright the air is shown; 2 what the whole
// sky gives; 3 the moon's part. From row 2 on: the air, round from the sun and up from straight down
// (vk_rpmod_sky.cpp). Colours here are linear. SKY_TABLE_SET is the set the table is bound at.

layout(set = SKY_TABLE_SET, binding = 0) uniform sampler2D skyTable;

const ivec2 AIR = ivec2( 48, 128 );

vec4 SkyNumber( int i ) { return texelFetch( skyTable, ivec2( i, 1 ), 0 ); }

vec3 AirTexel( ivec2 t ) { return texelFetch( skyTable, clamp( t, ivec2( 0 ), AIR - 1 ) + ivec2( 0, 2 ), 0 ).rgb; }

// the air that way. hour: toward the hour's sun
vec3 SkyAir( vec3 d, vec3 hour )
{
	const float night = SkyNumber( 0 ).w, gain = SkyNumber( 1 ).w;
	const vec3 moon = SkyNumber( 3 ).rgb;
	const float under = clamp( -d.z, 0.0, 1.0 );		// far below it's haze: no edge where the ground would be

	d.z = max( d.z, 0.003 );
	const float up = asin( clamp( d.z, -1.0, 1.0 ) ) / 1.570796;
	const float around = acos( clamp( dot( normalize( d.xy + 1e-5 ), normalize( hour.xy + 1e-5 ) ), -1.0, 1.0 ) ) / 3.141593;
	const vec2 at = vec2( around, 0.5 + 0.5 * sqrt( up ) ) * vec2( AIR ) - 0.5;
	const ivec2 t = ivec2( floor( at ) );
	const vec2 f = at - floor( at );
	vec3 c = mix( mix( AirTexel( t ), AirTexel( t + ivec2( 1, 0 ) ), f.x ), mix( AirTexel( t + ivec2( 0, 1 ) ), AirTexel( t + ivec2( 1, 1 ) ), f.x ), f.y ) * gain;
	const float low = pow( 1.0 - clamp( d.z, 0.0, 1.0 ), 4.0 );

	c += night * ( mix( vec3( 0.0016, 0.0027, 0.0075 ), vec3( 0.0060, 0.0080, 0.0150 ), low ) + moon * vec3( 0.006, 0.010, 0.020 ) * ( 0.6 + low ) );
	return mix( c, mix( vec3( dot( c, vec3( 0.3, 0.59, 0.11 ) ) ), c, 0.4 ) * 0.30, smoothstep( 0.0, 0.32, under ) );
}

// what's in front of all that's out there: the air, or under a closed sky the cloud it fades into
vec3 SkyFront( vec3 d, vec3 air, float cover, float rain )
{
	const vec3 mean = SkyNumber( 2 ).rgb;
	const vec3 closed = dot( mean, vec3( 0.3, 0.59, 0.11 ) ) * vec3( 0.90, 0.95, 1.0 ) * mix( 0.75, 0.42, rain ) * mix( 1.0, 0.6, SkyNumber( 0 ).w ) * ( d.z < 0.0 ? mix( 1.0, 0.45, smoothstep( 0.0, 0.3, -d.z ) ) : 1.0 );

	return mix( air, closed, smoothstep( 0.5, 1.0, cover ) * 0.9 );
}

vec3 ToLinear( vec3 c ) { return pow( max( c, vec3( 0.0 ) ), vec3( 2.2 ) ); }

// to the screen, what's too bright for it bent under white
vec3 ToScreen( vec3 c )
{
	const vec3 over = max( c - 0.7, vec3( 0.0 ) );

	return pow( max( min( c, vec3( 0.7 ) ) + 0.3 * ( 1.0 - exp( -over / 0.3 ) ), vec3( 0.0 ) ), vec3( 1.0 / 2.2 ) );
}
