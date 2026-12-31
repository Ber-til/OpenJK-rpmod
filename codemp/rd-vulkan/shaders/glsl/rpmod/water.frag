#version 450
#extension GL_GOOGLE_include_directive : enable

// OpenJK-rpmod: water (r_water). The map's water surfaces (by material or content), drawn alone into a
// depth image of their own, get what JKA's flat scrolling textures lack:
//   waves        irregular ones of many sizes, worked out in the world so they stay put as you move; those
//                too small to see far away roughen the reflection instead
//   refraction   what's under the water bent by the waves, more where it's deep
//   depth        light lost on its way through the water, red first; clear where it's shallow
//   caustics     the light the waves gather, moving over a shallow floor
//   reflections  the view mirrored along the waves, more at a glancing look (Fresnel), and the sun's glints
//   foam         along the shore, round what stands in it, and where water falls in
// Water that slopes or falls (a slide, a waterfall) flows instead: strands of foam run down it, in the
// map's own light, and what's seen through them wavers.

#include "view.glsl"

layout(set = 0, binding = 0) uniform sampler2D sourceTexture;	// the view so far
layout(set = 1, binding = 0) uniform sampler2D distanceTexture;	// the solid surfaces' distances
layout(set = 2, binding = 0) uniform sampler2D waterDepth;		// the water surfaces' depth, 1 where none

// rect: the view's pixels; a: tan half fov across and down, strength, far plane
// right, down, fwd: the camera's axes in the world, the camera's x, y, z in w
// b: time in seconds, near plane, ripple size, unused
// sun: the way to the sun in the world; sunColor: its light, black without one
layout(push_constant) uniform Params {
	vec4 rect;
	vec4 a;
	vec4 right;
	vec4 down;
	vec4 fwd;
	vec4 b;
	vec4 sun;
	vec4 sunColor;
} pc;

layout(location = 0) out vec4 out_color;

const int STEPS = 48;		// short steps growing slowly: thin edges (a chair's rim) found where they are
const int REFINE = 7;

float Dist( vec2 p )
{
	return texelFetch( distanceTexture, ivec2( ClampToView( p, pc.rect ) ), 0 ).r;
}

vec3 Source( vec2 p )
{
	return texelFetch( sourceTexture, ivec2( ClampToView( p, pc.rect ) ), 0 ).rgb;
}

// a reflection's colour where the ray landed: blended across a small footprint round the exact point,
// not the one whole pixel it falls in, so what's mirrored isn't blocky
vec3 SourceSoft( vec2 p )
{
	const vec2 size = vec2( textureSize( sourceTexture, 0 ) );
	const vec2 c = ClampToView( p, pc.rect );
	return 0.25 * ( texture( sourceTexture, ( c + vec2( -0.6, -0.6 ) ) / size ).rgb + texture( sourceTexture, ( c + vec2( 0.6, -0.6 ) ) / size ).rgb
		+ texture( sourceTexture, ( c + vec2( -0.6, 0.6 ) ) / size ).rgb + texture( sourceTexture, ( c + vec2( 0.6, 0.6 ) ) / size ).rgb );
}

// a hit is only as good as how near what's drawn there the ray ended: one that went far behind it (past a
// chair's leg) has nothing true to show, and faded out rather than smeared downward from it
float HitThickness( vec3 Q, vec2 q )
{
	const float behind = Q.z - Dist( q );
	const float thick = max( 6.0, Q.z * 0.015 );
	return 1.0 - smoothstep( thick, thick * 3.0, behind );
}

// the water surface's distance at a pixel, 0 where there's none
float WaterDist( vec2 p )
{
	const float d = texelFetch( waterDepth, ivec2( ClampToView( p, pc.rect ) ), 0 ).r;
	const float zNear = pc.b.y, zFar = pc.a.w;

	if ( d >= 0.99999 )
		return 0.0;
	return zNear * zFar / ( zFar - d * ( zFar - zNear ) );
}

vec2 Pixel( vec3 P )
{
	const vec2 ndc = P.xy / ( P.z * pc.a.xy );
	return pc.rect.xy + ( ndc * 0.5 + 0.5 ) * ( pc.rect.zw - pc.rect.xy );
}

vec3 ToWorld( vec3 P )
{
	return vec3( pc.right.w, pc.down.w, pc.fwd.w ) + pc.right.xyz * P.x + pc.down.xyz * P.y + pc.fwd.xyz * P.z;
}

vec3 ToCamera( vec3 v )
{
	return vec3( dot( v, pc.right.xyz ), dot( v, pc.down.xyz ), dot( v, pc.fwd.xyz ) );
}

float Hash( vec3 c )
{
	c = fract( c * 0.1031 );
	c += dot( c, c.zyx + 31.32 );
	return fract( ( c.x + c.y ) * c.z );
}

// 0 to 1, smooth between whole numbers
float Noise3( vec3 w )
{
	const vec3 i = floor( w ), f = fract( w );
	const vec3 u = f * f * ( 3.0 - 2.0 * f );
	const vec2 o = vec2( 0.0, 1.0 );

	return mix( mix( mix( Hash( i ), Hash( i + o.yxx ), u.x ), mix( Hash( i + o.xyx ), Hash( i + o.yyx ), u.x ), u.y ),
		mix( mix( Hash( i + o.xxy ), Hash( i + o.yxy ), u.x ), mix( Hash( i + o.xyy ), Hash( i + o.yyy ), u.x ), u.y ), u.z );
}

float Noise2( vec2 w )
{
	const vec2 i = floor( w ), f = fract( w );
	const vec2 u = f * f * ( 3.0 - 2.0 * f );
	const vec2 o = vec2( 0.0, 1.0 );

	return mix( mix( Hash( i.xyy ), Hash( ( i + o.yx ).xyy ), u.x ), mix( Hash( ( i + o.xy ).xyy ), Hash( ( i + o.yy ).xyy ), u.x ), u.y );
}

// how it slopes there
vec2 NoiseSlope( vec2 w )
{
	const vec2 i = floor( w ), f = fract( w );
	const vec2 u = f * f * f * ( f * ( f * 6.0 - 15.0 ) + 10.0 );
	const vec2 du = 30.0 * f * f * ( f * ( f - 2.0 ) + 1.0 );
	const vec2 o = vec2( 0.0, 1.0 );
	const float a = Hash( i.xyy ), b = Hash( ( i + o.yx ).xyy ), c = Hash( ( i + o.xy ).xyy ), d = Hash( ( i + o.yy ).xyy );

	return du * vec2( mix( b - a, d - c, u.y ), mix( c - a, d - b, u.x ) );
}

// the waves' slope over a point of the world: noise of many sizes, each drifting its own way.
// foot: a pixel's size there; waves smaller than it are left out, how steep they were in rough
vec2 Waves( vec2 w, float t, float foot, out float rough )
{
	const float s = 1.0 / max( 4.0, pc.b.z );
	const mat2 turn = mat2( 0.737, 0.676, -0.676, 0.737 );
	mat2 m = mat2( 1.0, 0.0, 0.0, 1.0 );
	vec2 slope = vec2( 0.0 );
	float f = 1.3, a = 0.055, lost = 0.0;

	for ( int i = 0; i < 6; i++ ) {
		const float seen = 1.0 - smoothstep( 0.25, 0.8, foot * f * s );
		const vec2 drift = vec2( 0.45, 0.2 ) * t * sqrt( f );		// longer waves are faster, over the ground
		vec2 n = vec2( 0.0 );

		// two against each other: they rise and sink rather than slide by
		if ( seen > 0.0 )
			n = 0.6 * ( NoiseSlope( m * w * s * f + drift + slope * 2.0 ) + NoiseSlope( m * w * s * f * 1.13 - drift * 0.8 + 17.3 ) );
		slope += ( n * m ) * a * seen;
		lost += a * a * ( 1.0 - seen );
		m = turn * m;
		f *= 1.85;
		a *= 0.88;
	}
	rough = sqrt( lost );
	return slope;
}

// light the waves gather into lines on the floor, about 1 on the whole
float Caustic( vec2 w, float t )
{
	const float s = 2.6 / max( 4.0, pc.b.z );
	const vec2 warp = vec2( Noise2( w * s * 0.7 + t * 0.25 ), Noise2( w * s * 0.7 + 9.1 - t * 0.21 ) ) * 1.3;
	const float a = 1.0 - abs( 2.0 * Noise2( w * s + warp + vec2( t * 0.35, 0.0 ) ) - 1.0 );
	const float b = 1.0 - abs( 2.0 * Noise2( w * s * 1.37 - warp + vec2( 5.2, t * 0.3 ) ) - 1.0 );
	const float c = min( a, b );

	return 0.75 + 1.6 * c * c * c * c;
}

// noise in lines across by long down, run down by way; facing: the surface's, along the ground
float Strand( vec3 W, vec2 facing, float across, float down, float way )
{
	const float z = ( W.z + way ) / down;
	const float byX = smoothstep( 0.3, 0.7, facing.y );

	return ( byX <= 0.0 ? 0.0 : Noise2( vec2( W.x / across, z ) ) * byX ) + ( byX >= 1.0 ? 0.0 : Noise2( vec2( W.y / across, z ) ) * ( 1.0 - byX ) );
}

// sloping or falling water at p, at the world point W; up: how much it faces up
vec3 Flowing( vec2 p, vec3 here, vec3 W, float wz, float up, vec2 facing )
{
	const float t = pc.b.x;
	const float strength = clamp( pc.a.z, 0.0, 2.0 );
	const float steep = smoothstep( 0.2, 0.7, 1.0 - clamp( up, 0.0, 1.0 ) );
	const float speed = 170.0;		// the same for all: by how steep, the facets' strands would part
	// noise drawn out along the fall, running down, by the place in the world: across it by x and by y,
	// whichever the surface is wider in. (By both at once a leaning wall's strands step sideways as it
	// leans; along each facet's own way they part from one facet to the next)
	const float wide = Strand( W, facing, 26.0, 110.0, speed * 0.8 * t );
	const float mid = Strand( W + 57.7, facing, 8.0, 62.0, speed * t );
	const float fine = Strand( W + 23.1, facing, 3.0, 34.0, speed * 1.2 * t );
	const float thin = Strand( W + 91.9, facing, 1.4, 26.0, speed * 1.35 * t );
	const float foam = smoothstep( 0.36, 0.72, wide * 0.24 + mid * 0.30 + fine * 0.30 + thin * 0.16 ) * mix( 0.4, 0.9, steep );
	const vec2 q = p + vec2( mid - 0.5, fine - 0.5 ) * ( pc.rect.w - pc.rect.y ) * 0.012 * min( 1.0, 200.0 / wz );
	vec3 c = here, light = vec3( 0.0 );

	// drawn out along the fall, so the texture the map scrolls down it and its facets don't show
	if ( WaterDist( q ) > 0.0 && Dist( q ) > wz - 4.0 ) {
		const float far = ( pc.rect.w - pc.rect.y ) * min( 0.05, 9.0 / wz ) * steep;
		float n = 0.0;

		c = vec3( 0.0 );
		for ( int i = -4; i <= 4; i++ ) {
			const vec2 at = q + vec2( 0.0, ( float( i ) + PixelNoise( p ) - 0.5 ) * 0.25 * far );

			if ( WaterDist( at ) > 0.0 ) {
				c += Source( at );
				n += 1.0;
			}
		}
		c = n > 0.0 ? c / n : here;
	}
	// how lit it is there: what the map has, over a few pixels
	const float o = clamp( ( pc.rect.w - pc.rect.y ) * 5.0 / wz, 2.0, 40.0 );
	for ( int i = 0; i < 4; i++ )
		light += Source( p + vec2( ( i & 1 ) == 0 ? o : -o, ( i & 2 ) == 0 ? o : -o ) );
	light = mix( vec3( Luma( light ) * 0.25 ), light * 0.25, 0.35 );

	// between the strands clear water, darker than they are; the strands lit, their fine lines within
	c *= mix( vec3( 1.0 ), vec3( 0.70, 0.78, 0.82 ), steep );
	const vec3 white = min( light * vec3( 1.65, 1.75, 1.8 ) + 0.04, vec3( 0.92 ) ) * ( 0.45 + 0.6 * fine + 0.5 * thin );
	c = mix( c, white, foam );
	return mix( here, c, clamp( strength, 0.0, 1.0 ) );
}

// to 1 where water falls into it near a point of the flat water: falling water stands just over it
float FallsIn( vec3 W, float wz, float t )
{
	// a little different for each place, so what it leaves has no straight edge
	const float turn = Noise2( W.xy / 9.0 + t * 0.4 ) * 6.0;
	const float far = 0.6 + 0.8 * Noise2( W.xy / 5.0 - t * 0.5 );
	float near = 0.0;

	for ( int i = 0; i < 18; i++ ) {
		const float at = float( i ) * 2.39996 + turn, reach = 3.0 + 36.0 * float( i ) / 18.0;
		const vec3 Q = ToCamera( W + vec3( vec2( cos( at ), sin( at ) ) * reach * far, 12.0 ) - vec3( pc.right.w, pc.down.w, pc.fwd.w ) );

		if ( Q.z <= 4.0 )
			continue;
		const vec2 q = Pixel( Q );
		if ( any( lessThan( q, pc.rect.xy ) ) || any( greaterThan( q, pc.rect.zw ) ) )
			continue;
		const float d = WaterDist( q );
		if ( d > 0.0 && abs( d - Q.z ) < 9.0 && Dist( q ) > d - 4.0 )
			near = max( near, 1.0 - reach / 42.0 );
	}
	return near;
}

void main()
{
	const vec2 p = floor( gl_FragCoord.xy ) + 0.5;
	const vec3 here = Source( p );
	const float wz = WaterDist( p );

	out_color = vec4( here, 1.0 );
	if ( wz <= 0.0 )
		return;
	// water behind something solid isn't seen
	const float z = Dist( p );
	if ( wz > z + max( 2.0, z * 0.01 ) )
		return;

	const vec3 P = ViewPoint( p, wz, pc.rect, pc.a.xy );
	const vec3 W = ToWorld( P );
	const vec3 V = normalize( P );

	// flat water ripples and mirrors; water that slopes or falls flows
	const vec3 upCam = ToCamera( vec3( 0.0, 0.0, 1.0 ) );
	{
		// each way, the neighbour on the same surface (the nearer in depth, and water), a few pixels
		// off: a triangle's edge, the water's own edge or two layers of it fighting don't bend the facing
		const float o = 4.0;
		const float zr = WaterDist( p + vec2( o, 0.0 ) ), zl = WaterDist( p - vec2( o, 0.0 ) );
		const float zd = WaterDist( p + vec2( 0.0, o ) ), zu = WaterDist( p - vec2( 0.0, o ) );
		const bool useR = zl <= 0.0 || ( zr > 0.0 && abs( zr - wz ) <= abs( zl - wz ) );
		const bool useD = zu <= 0.0 || ( zd > 0.0 && abs( zd - wz ) <= abs( zu - wz ) );
		const vec3 dx = useR ? ViewPoint( p + vec2( o, 0.0 ), zr, pc.rect, pc.a.xy ) - P : P - ViewPoint( p - vec2( o, 0.0 ), zl, pc.rect, pc.a.xy );
		const vec3 dy = useD ? ViewPoint( p + vec2( 0.0, o ), zd, pc.rect, pc.a.xy ) - P : P - ViewPoint( p - vec2( 0.0, o ), zu, pc.rect, pc.a.xy );
		vec3 Nf = normalize( cross( dy, dx ) );
		if ( dot( Nf, P ) > 0.0 )
			Nf = -Nf;
		if ( dot( Nf, upCam ) < 0.7 ) {
			vec2 facing = abs( vec2( dot( Nf, vec3( pc.right.x, pc.down.x, pc.fwd.x ) ), dot( Nf, vec3( pc.right.y, pc.down.y, pc.fwd.y ) ) ) );
			facing /= max( facing.x + facing.y, 1e-3 );
			out_color = vec4( Flowing( p, here, W, wz, dot( Nf, upCam ), facing ), 1.0 );
			return;
		}
	}

	const float t = pc.b.x;
	const float strength = clamp( pc.a.z, 0.0, 2.0 );
	const float vUp = abs( dot( V, upCam ) );
	const bool below = dot( V, upCam ) > 0.0;		// seen from under the water
	const float foot = wz * 2.0 * pc.a.y / ( pc.rect.w - pc.rect.y ) / sqrt( max( vUp, 0.05 ) );
	float rough;
	const vec2 slope = Waves( W.xy, t, foot, rough ) * mix( 0.6, 1.0, min( strength, 1.0 ) );

	// what's under it, bent by the waves, more where it's deep (but never what's in front)
	const float path = max( 0.0, z - wz ) * length( P ) / wz;
	const float deep = path * vUp;
	vec2 q = Pixel( P * ( z / wz ) - ToCamera( vec3( slope, 0.0 ) ) * min( deep, 90.0 ) * 0.6 );
	if ( WaterDist( q ) <= 0.0 || Dist( q ) <= wz )
		q = p;
	vec3 under = Source( q );
	const float zq = Dist( q );
	const float through = below ? 0.0 : min( ( zq - wz ) * length( P ) / wz, 4000.0 );

	if ( !below ) {
		// the gathered light on the floor, where it's shallow enough to reach
		const vec3 F = ToWorld( ViewPoint( ClampToView( q, pc.rect ), zq, pc.rect, pc.a.xy ) );
		const float fd = W.z - F.z;
		const float lit = smoothstep( 1.0, 10.0, fd ) * exp( -fd / 110.0 ) * ( 1.0 - smoothstep( 500.0, 1400.0, wz ) );
		if ( lit > 0.01 )
			under *= mix( 1.0, Caustic( F.xy + F.z * 0.4, t ), lit * 0.45 );
		// light lost on the way, red first, and the water's own colour, lit as it is there
		const vec3 left = exp( -through * vec3( 0.0030, 0.0018, 0.0015 ) );
		const vec3 own = mix( here, Luma( here ) * vec3( 0.75, 1.08, 1.12 ), 0.55 );		// the map's own colour for it still tells
		under = under * left + own * 0.42 * ( 1.0 - exp( -through * 0.0035 ) );
	}

	// reflections along the waves, calmer at a glancing look, where only their near sides show
	const float cosFlat = clamp( vUp, 0.0, 1.0 );
	const vec3 Nw = normalize( vec3( -slope * mix( 0.45, 1.0, cosFlat ), 1.0 ) );
	vec3 N = ToCamera( Nw );
	if ( dot( N, P ) > 0.0 )
		N = -N;
	vec3 R = reflect( V, N );
	const float rise = dot( R, upCam );
	if ( !below && rise < 0.02 )
		R = normalize( R + upCam * ( 0.02 - rise ) );
	const float cosT = clamp( dot( -V, N ), 0.0, 1.0 );
	const float fresnel = 0.04 + 0.96 * pow( 1.0 - cosT, 4.0 ) * ( 1.0 - min( rough * 1.5, 0.35 ) );
	// steps that grow with the distance, barely turned: a jitter between neighbours makes an outline ragged
	float stepLen = max( 2.0, wz * 0.008 ) * ( 0.95 + 0.1 * PixelNoise( gl_FragCoord.xy ) );
	vec3 Q = P + ( below ? -upCam : upCam ), prev = Q;
	bool hit = false;

	for ( int i = 0; i < STEPS; i++ ) {
		prev = Q;
		Q += R * stepLen;
		stepLen *= 1.08;
		if ( Q.z <= 1.0 )
			break;
		const vec2 s = Pixel( Q );
		if ( any( lessThan( s, pc.rect.xy ) ) || any( greaterThan( s, pc.rect.zw ) ) )
			break;
		const float behind = Q.z - Dist( s );
		if ( behind > 0.0 && behind < max( 24.0, stepLen * 2.0 ) ) {
			hit = true;
			break;
		}
	}

	vec2 at;
	float reflectW;
	bool sky = false;
	if ( hit ) {
		for ( int i = 0; i < REFINE; i++ ) {
			const vec3 M = ( prev + Q ) * 0.5;
			if ( M.z - Dist( Pixel( M ) ) > 0.0 )
				Q = M;
			else
				prev = M;
		}
		at = Pixel( Q );
		const vec2 edge = min( at - pc.rect.xy, pc.rect.zw - at ) / ( pc.rect.zw - pc.rect.xy );
		reflectW = smoothstep( 0.0, 0.08, min( edge.x, edge.y ) ) * ( 1.0 - smoothstep( 800.0, 1600.0, length( Q - P ) ) ) * HitThickness( Q, at );
	} else {
		// nothing found: what lies that way at the top of the view, likely sky, more faintly if it isn't
		at = clamp( Pixel( P + R * 4096.0 ), pc.rect.xy + 0.5, pc.rect.zw - 0.5 );
		at.y = min( at.y, p.y );
		sky = Dist( at ) >= pc.a.w * 0.99;
		reflectW = sky ? 0.9 : 0.5;
	}
	// drawn out up and down by the waves too small to see
	vec3 reflected = SourceSoft( at ) * 0.36;
	const float smear = ( pc.rect.w - pc.rect.y ) * ( 0.0015 + min( rough, 0.12 ) * 0.22 );
	reflected += ( SourceSoft( at + vec2( 0.0, smear * 0.5 ) ) + SourceSoft( at - vec2( 0.0, smear * 0.5 ) ) ) * 0.21;
	reflected += ( SourceSoft( at + vec2( 0.0, smear ) ) + SourceSoft( at - vec2( 0.0, smear ) ) ) * 0.11;

	vec3 c = mix( here, under, clamp( strength, 0.0, 1.0 ) );
	c = mix( c, reflected, clamp( fresnel * reflectW * min( strength, 1.3 ), 0.0, 0.92 ) );

	// the sun's glints, where the sky is over it
	if ( sky && !below ) {
		const float shine = max( 0.0, dot( R, ToCamera( pc.sun.xyz ) ) );
		const float tight = mix( 900.0, 120.0, clamp( rough * 9.0, 0.0, 1.0 ) );
		c += pc.sunColor.rgb * pow( shine, tight ) * mix( 1.2, 0.35, clamp( rough * 9.0, 0.0, 1.0 ) ) * strength;
	}

	if ( !below ) {
		// foam: a thin broken line where it meets the shore or what stands in it, more where water falls in
		const float shore = ( 1.0 - smoothstep( 0.0, 7.0, deep ) ) * ( 1.0 - smoothstep( 600.0, 1500.0, wz ) );
		const float falls = wz < 2500.0 ? FallsIn( W, wz, t ) : 0.0;
		const float most = max( shore * 0.7, falls );

		if ( most > 0.01 ) {
			const float n = Noise2( W.xy / 7.0 + slope * 6.0 + t * vec2( 0.25, -0.18 ) ) * 0.6 + Noise2( W.xy / 2.6 - slope * 5.0 - t * vec2( 0.3, 0.22 ) ) * 0.4;
			const float foam = smoothstep( 1.0 - most * 0.75, 1.25 - most * 0.55, n + most * 0.3 ) * most;
			const float light = max( Luma( here ), Luma( reflected ) * 0.5 );

			c = mix( c, min( light * vec3( 1.5, 1.6, 1.65 ) + 0.03, vec3( 0.9 ) ), clamp( foam * strength, 0.0, 0.8 ) );
		}
		// and its very edge soft rather than cut
		c = mix( here, c, smoothstep( 0.0, 1.5, deep ) );
	}
	out_color = vec4( c, 1.0 );
}
