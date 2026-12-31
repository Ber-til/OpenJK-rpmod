// OpenJK-rpmod: what the composed sky has in it (sky.frag): stars and their galaxy, suns, planets, gas giants,
// moons, a battle station, rings, nebulae, fleets that fight, rainbows, lightning's bolts. All worked out
// here from their numbers and the noise. Colours are linear. Needs Noise( vec3 ) and PixelAngle().

struct Sky {
	vec3 Hour;			// toward the hour's sun
	vec3 Mean, Moon;	// what the whole sky gives, the moon's part
	float Night, Time;
	float Flash, FlashFrom, FlashAge;
};

struct Thing {
	vec3 Way, Color, Right, Up;
	float Size, Seed, Tilt, Rings;
	int Kind;			// OBJ_*
};

struct Fleet {
	vec3 Ahead, Side, Top;
};

float Sat( float v ) { return clamp( v, 0.0, 1.0 ); }
vec3 Sat( vec3 v ) { return clamp( v, vec3( 0.0 ), vec3( 1.0 ) ); }

// smoothstep, the edges either way round (GLSL's own isn't defined for a falling one)
float Ease( float a, float b, float v )
{
	const float t = clamp( ( v - a ) / ( b - a ), 0.0, 1.0 );
	return t * t * ( 3.0 - 2.0 * t );
}

float SkyLuck( vec2 c )
{
	const ivec2 i = ivec2( floor( c ) );
	uint n = ( uint( i.x ) * 1597334673u ^ uint( i.y ) * 3812015801u ) * 1597334673u;
	n = ( n ^ n >> 16 ) * 2246822519u;
	return float( n ^ n >> 13 ) / 4294967296.0;
}

vec3 SkyStars( Sky S, vec3 d )
{
	const vec3 a = abs( d );
	const vec3 f = a.x >= a.y && a.x >= a.z ? vec3( d.yz / a.x, d.x > 0.0 ? 0.0 : 1.0 ) : a.y >= a.z ? vec3( d.xz / a.y, d.y > 0.0 ? 2.0 : 3.0 ) : vec3( d.xy / a.z, d.z > 0.0 ? 4.0 : 5.0 );
	// the galaxy: a band of stars too many to tell apart, with dust before it
	const vec3 Pole = normalize( vec3( 0.62, -0.38, 0.55 ) );
	const float Off = dot( d, Pole ) + ( Noise( d * 0.23 ).b - 0.5 ) * 0.22;
	const float Core = Sat( dot( d, normalize( cross( Pole, vec3( 0.3, 0.8, 0.1 ) ) ) ) );
	const float Band = exp( -Off * Off / mix( 0.012, 0.045, Core * Core ) );
	const float Lumps = Noise( d * 0.55 + 0.3 ).b * 0.6 + Noise( d * 1.7 ).a * 0.4;
	const float Lane = Ease( 0.42, 0.62, Noise( d * 0.8 + 0.71 ).b * 0.65 + Noise( d * 2.3 ).a * 0.35 ) * exp( -Off * Off / 0.006 );
	vec3 c = mix( vec3( 0.55, 0.65, 1.0 ), vec3( 1.0, 0.82, 0.62 ), Core * Band ) * Band * ( 0.25 + 1.3 * Lumps * Lumps ) * ( 1.0 - 0.85 * Lane ) * ( 0.35 + 0.9 * Core ) * 0.060;
	// the stars themselves: few bright ones, many faint, blue to orange
	for ( int i = 0; i < 3; i++ ) {
		const float Many = i == 0 ? 90.0 : i == 1 ? 210.0 : 330.0;
		const vec2 g = f.xy * Many, Cell = floor( g );
		const vec2 Of = Cell + f.z * vec2( 977.0, 431.0 ) + i * 5501.0;
		const float Luck = SkyLuck( Of ), Rare = i == 0 ? 0.985 : i == 1 ? 0.985 : 0.98 - Band * 0.09;
		if ( Luck < Rare )
			continue;
		const vec2 At = vec2( SkyLuck( Of + 17.0 ), SkyLuck( Of + 59.0 ) ) * 0.5 + 0.25;
		const float Bright = pow( ( Luck - Rare ) / ( 1.0 - Rare ), 4.0 ) + 0.08, Warm = SkyLuck( Of + 91.0 );
		const float Wide = ( i == 0 ? 0.16 : i == 1 ? 0.26 : 0.34 ) * ( 0.75 + 0.5 * Bright );
		const float r = length( g - Cell - At ) / Wide;
		const float Shiver = 1.0 - 0.45 * Sat( 1.15 - d.z ) * ( 0.5 + 0.5 * sin( S.Time * ( 3.0 + Warm * 9.0 ) + Luck * 4000.0 ) );
		c += mix( vec3( 0.62, 0.76, 1.0 ), vec3( 1.0, 0.72, 0.45 ), Warm * Warm ) * Bright * Shiver * exp( -r * r * 3.0 ) * ( i == 0 ? 2.6 : i == 1 ? 0.9 : 0.35 );
	}
	return c * 1.8 * Ease( -0.02, 0.18, d.z ) * S.Night * ( 1.0 - 0.6 * Sat( dot( S.Moon, vec3( 0.33 ) ) ) );
}

vec3 SkySunDisc( vec3 d, vec3 Way, float Size, vec3 Color )
{
	const float a = acos( clamp( dot( d, Way ), -1.0, 1.0 ) ), r = a / Size;
	const float Edge = sqrt( Sat( 1.0 - r * r ) );
	return Color * ( Ease( 1.0, 0.94, r ) * ( 0.45 + 0.55 * Edge ) * 34.0 + exp( -max( a - Size, 0.0 ) / 0.018 ) * 0.9 + exp( -a / 0.09 ) * 0.16 + exp( -a / 0.35 ) * 0.035 );
}

vec3 SkyTurn( vec3 p, float a )		// round its own axis, z
{
	float s, c;
	s = sin( a );
	c = cos( a );
	return vec3( p.x * c - p.y * s, p.x * s + p.y * c, p.z );
}

vec3 SkyBow( float t ) { return pow( Sat( abs( fract( 0.78 * ( 1.0 - Sat( t ) ) + vec3( 0.0, 2.0, 1.0 ) / 3.0 ) * 6.0 - 3.0 ) - 1.0 ), vec3( 1.6 ) ); }

vec3 SkyRainbow( Sky S, Thing o, vec3 d, vec3 c )
{
	const float a = acos( clamp( dot( d, o.Way ), -1.0, 1.0 ) ) / o.Size, Wide = 0.075;
	const float Much = Ease( -0.02, 0.12, d.z ) * ( 1.0 - 0.85 * S.Night ) * dot( S.Mean, vec3( 0.33 ) ) * 3.0;
	const float t = Sat( ( a - 1.0 + Wide ) / Wide ), t2 = Sat( ( a - 1.24 ) / ( Wide * 1.3 ) );
	c += SkyBow( t ) * o.Color * sin( t * 3.14159 ) * 0.45 * Much;
	if ( o.Rings > 0.0 )
		c += SkyBow( 1.0 - t2 ) * o.Color * sin( t2 * 3.14159 ) * 0.16 * Much;
	return a < 1.0 - Wide ? c * ( 1.0 + 0.10 * Ease( 0.6, 1.0 - Wide, a ) ) : c;
}

// how high a world's ground is at a place on its ball, 0 to 1
float SkyGround( vec3 p, float Seed )
{
	p = p * 0.34 + Seed * 0.137;
	p += ( Noise( p * 0.8 + 0.4 ).bab - 0.5 ) * 0.10;
	return Noise( p ).b * 0.56 + Noise( p * 2.7 ).b * 0.28 + Noise( p * 3.1 + 0.2 ).a * 0.16;
}

// bowls: their floors low, their rims high. xy: which way it slopes there, z: how bright their dust is
vec3 SkyBowls( vec3 p, float Many, float Seed )
{
	// on the sides of a cube
	const vec3 a = abs( p );
	vec3 f = a.x >= a.y && a.x >= a.z ? vec3( p.yz / a.x, p.x > 0.0 ? 0.0 : 1.0 ) : a.y >= a.z ? vec3( p.xz / a.y, p.y > 0.0 ? 2.0 : 3.0 ) : vec3( p.xy / a.z, p.z > 0.0 ? 4.0 : 5.0 );
	const vec2 g = f.xy * Many;
	vec3 Out = vec3( 0.0 );
	for ( int y = -1; y <= 1; y++ )
		for ( int x = -1; x <= 1; x++ ) {
			const vec2 Cell = floor( g ) + vec2( x, y ), Of = Cell + f.z * vec2( 311.0, 733.0 ) + floor( Seed * 97.0 );
			const float Luck = SkyLuck( Of );
			if ( Luck < 0.45 )
				continue;
			const vec2 To = g - Cell - vec2( SkyLuck( Of + 13.0 ), SkyLuck( Of + 29.0 ) );
			const float Wide = 0.18 + 0.55 * pow( SkyLuck( Of + 41.0 ), 3.0 ), r = length( To ) / Wide;
			if ( r > 1.7 )
				continue;
			Out.xy += To / max( length( To ), 0.001 ) * ( r < 1.0 ? Ease( 0.35, 0.95, r ) * 0.9 : -exp( -( r - 1.0 ) * 5.0 ) * 0.6 );
			Out.z += r < 1.0 ? -0.16 : exp( -( r - 1.0 ) * 3.0 ) * 0.10 * Luck;
		}
	return Out;
}

float SkyRingAt( float e, float Seed )
{
	const float n = Noise( vec3( e * 1.9, Seed * 0.31, 0.5 ) ).a * 0.6 + Noise( vec3( e * 5.3, 0.2, Seed * 0.17 ) ).a * 0.5;
	const float Gap = 1.0 - Ease( 0.035, 0.015, abs( e - 1.92 ) ) * 0.9;
	return Sat( 0.25 + 1.5 * ( n - 0.28 ) ) * Ease( 1.32, 1.40, e ) * Ease( 2.30, 2.22, e ) * Gap;
}

// planets, moons, stations: Air: the sky before them, by day it's in front of all they are
vec3 SkyBall( Sky S, Thing o, vec3 d, vec3 c, vec3 Air )
{
	const float Ahead = dot( d, o.Way );
	const bool Ringed = o.Kind == 7 || ( o.Rings > 0.0 && o.Kind < 3 );
	if ( Ahead <= 0.0 || acos( min( Ahead, 1.0 ) ) > o.Size * ( Ringed ? 2.6 : 1.3 ) + 0.002 )
		return c;
	const vec2 q = vec2( dot( d, o.Right ), dot( d, o.Up ) ) / ( Ahead * tan( o.Size ) );
	const float r = length( q ), Pixel = max( PixelAngle() / tan( o.Size ), 0.0005 );
	// the sun shines on it from behind the eye a little: never only its dark side
	const vec3 L = normalize( S.Hour - o.Way * 0.55 );
	float s, k;
	s = sin( o.Tilt + 0.32 );
	k = cos( o.Tilt + 0.32 );
	const vec3 Axis = normalize( o.Up * k + o.Right * s * 0.6 - o.Way * s * 0.8 );
	const vec3 East = normalize( cross( Axis, o.Way ) ), North = cross( o.Way, East );
	const vec3 AxisX = normalize( cross( Axis, abs( Axis.z ) < 0.9 ? vec3( 0.0, 0.0, 1.0 ) : vec3( 1.0, 0.0, 0.0 ) ) ), AxisY = cross( Axis, AxisX );
	const float Clear = 0.92;		// of what comes from out there, through the air
	const vec3 Sun = vec3( 1.05 );

	// its rings: where the way of sight goes through their plane
	const float Down = dot( o.Way, Axis );
	const vec3 Flat = o.Right * q.x + o.Up * q.y;
	const float Deep = abs( Down ) > 0.02 ? -dot( Flat, Axis ) / Down : 1000.0;	// how far behind its middle
	const vec3 On = Flat + o.Way * Deep;
	const float e = length( On );
	float Rung = 0.0;
	vec3 Ring = vec3( 0.0 );
	if ( Ringed && e < 2.4 ) {
		Rung = SkyRingAt( e, o.Seed );
		const float Along = dot( On, L ), Beside = length( On - L * Along );
		const float Dark = Along < 0.0 ? Ease( 1.03, 0.94, Beside ) : 0.0;		// the planet's shadow
		const float Through = 0.55 + 0.45 * Sat( -dot( L, o.Way ) ) + 0.5 * pow( Sat( dot( L, o.Way ) ), 4.0 );
		Ring = mix( o.Color, vec3( 0.80, 0.70, 0.56 ), 0.55 ) * ( 0.55 + 0.6 * Noise( vec3( e * 2.7, 0.9, o.Seed * 0.2 ) ).a ) * Sun * Through * ( 1.0 - 0.96 * Dark );
	}
	if ( Rung > 0.0 && Deep > 0.0 )
		c = mix( c, Air + Ring * Clear, Rung * 0.92 );

	const vec3 Haze = mix( normalize( o.Color + 0.02 ), vec3( 0.35, 0.60, 1.0 ), 0.72 );
	if ( r < 1.0 + Pixel ) {
		const float z = sqrt( Sat( 1.0 - r * r ) );
		const vec3 n = Flat - o.Way * z;			// the way it faces
		const vec3 p = vec3( dot( n, AxisX ), dot( n, AxisY ), dot( n, Axis ) );
		const vec3 PL = vec3( dot( L, AxisX ), dot( L, AxisY ), dot( L, Axis ) );
		vec3 Skin = o.Color, Night = vec3( 0.0 ), Bump = p;
		float Air2 = 0.0, Shine = 0.0;
		if ( o.Kind == 1 || o.Kind == 7 ) {
			// bands that shear past each other, curls between them, a storm or two
			const vec3 t = SkyTurn( p, S.Time * 0.004 );
			const vec3 w = Noise( t * vec3( 0.45, 0.45, 1.3 ) + o.Seed * 0.11 ).bar - 0.5;
			const vec3 w2 = Noise( t * vec3( 1.3, 1.3, 3.7 ) + w * 0.35 ).bar - 0.5;
			const vec3 Eye = normalize( vec3( sin( o.Seed * 7.0 ), cos( o.Seed * 7.0 ), -0.36 ) );
			const float Storm = length( ( t - Eye * dot( t, Eye ) ) * vec3( 1.0, 1.0, 1.9 ) ) / 0.26 + ( dot( t, Eye ) < 0.0 ? 9.0 : 0.0 );
			float Lat = p.z + w.x * 0.10 + w2.x * 0.045;
			Lat += ( 1.0 - Ease( 0.6, 1.8, Storm ) ) * 0.10 * sin( Storm * 9.0 + atan( t.y, t.x ) * 2.0 );
			const float b = Noise( vec3( 0.3, o.Seed * 0.23, Lat * 0.85 ) ).b, b2 = Noise( vec3( 0.7, o.Seed * 0.31, Lat * 2.6 ) ).a;
			const float Band = Sat( ( b * 0.62 + b2 * 0.42 - 0.30 ) * 2.1 );
			Skin = mix( o.Color * vec3( 0.62, 0.42, 0.30 ), mix( o.Color, vec3( 1.0 ), 0.42 ), Band ) * ( 0.86 + 0.5 * w2.y );
			Skin = mix( Skin, o.Color * vec3( 1.15, 0.50, 0.30 ), ( 1.0 - Ease( 0.55, 1.0, Storm ) ) * 0.75 );
			Air2 = 0.35;
		} else if ( o.Kind == 2 ) {
			const float Sea = Ease( 0.50, 0.60, SkyGround( p * 1.3, o.Seed ) );
			const vec3 Big = SkyBowls( p, 2.6, o.Seed ), Mid = SkyBowls( p, 7.0, o.Seed + 1.0 ), Small = SkyBowls( p, 17.0, o.Seed + 2.0 );
			const vec2 Slopes = ( Big.xy * 0.9 + Mid.xy * 0.8 + Small.xy * 0.6 ) * mix( 1.0, 0.45, Sea ) * Sat( 0.02 / Pixel );
			const vec3 a = abs( p );
			Bump = normalize( p + ( a.x >= a.y && a.x >= a.z ? vec3( 0.0, Slopes ) : a.y >= a.z ? vec3( Slopes.x, 0.0, Slopes.y ) : vec3( Slopes, 0.0 ) ) * 0.55 );
			Skin = o.Color * ( 0.60 - 0.26 * Sea + Big.z + Mid.z * 0.8 + Small.z * 0.5 + 0.22 * ( Noise( p * 1.9 ).a - 0.5 ) );
		} else if ( o.Kind == 4 ) {
			// plates in plates, a trench round its middle, the dish; lights where it's dark
			const vec2 At = vec2( atan( p.y, p.x ) / 6.283185 + 0.5, asin( clamp( p.z, -1.0, 1.0 ) ) / 3.141593 + 0.5 );
			const float Many = floor( 48.0 * max( cos( ( At.y - 0.5 ) * 3.0 ), 0.12 ) );
			const vec2 g1 = vec2( At.x * Many, At.y * 30.0 ), g2 = g1 * vec2( 3.0, 3.0 ) + floor( g1.y ) * 1.7;
			const float Near = Sat( 0.012 / Pixel );
			const float Plate = 0.74 + 0.20 * SkyLuck( floor( g1 ) + floor( o.Seed ) ) + 0.22 * ( SkyLuck( floor( g2 ) + 71.0 ) - 0.5 ) * Near;
			const vec2 Line = abs( fract( g1 ) - 0.5 );
			const float Seam = max( Ease( 0.46, 0.5, Line.x ), Ease( 0.46, 0.5, Line.y ) ) * Near;
			const float Trench = Ease( 0.022, 0.014, abs( p.z ) );
			const vec3 Dish = normalize( vec3( dot( -o.Way, AxisX ) * 0.75 + 0.35, dot( -o.Way, AxisY ) * 0.75 - 0.2, 0.52 ) );
			const float In = acos( clamp( dot( p, Dish ), -1.0, 1.0 ) ) / 0.36;
			Skin = o.Color * Plate * ( 1.0 - 0.35 * Seam ) * ( 1.0 - 0.72 * Trench );
			if ( In < 1.0 ) {
				Bump = normalize( mix( p, normalize( Dish * 1.6 - p ), 0.85 * Ease( 1.0, 0.9, In ) ) );		// hollow
				Skin = o.Color * ( 0.66 + 0.10 * step( 0.5, fract( In * 6.0 ) ) * Near ) * ( In < 0.12 ? 0.35 : 1.0 );
			}
			Skin *= 1.0 - 0.55 * Ease( 0.035, 0.0, abs( In - 1.0 ) );
			const vec2 w = floor( g1 * vec2( 13.0, 9.0 ) );
			Night = vec3( 1.0, 0.86, 0.60 ) * step( 0.965, SkyLuck( w + 5.0 ) ) * step( 0.35, SkyLuck( floor( g1 ) + 33.0 ) ) * 0.55 + vec3( 0.55, 0.75, 1.0 ) * Trench * step( 0.55, SkyLuck( vec2( floor( At.x * 420.0 ), 3.0 ) ) ) * 0.7;
		} else {
			// seas, coasts, deserts, woods, ice; mountains that cast their light side; clouds over them, cities in the dark
			const vec3 t = SkyTurn( p, S.Time * 0.0012 );
			const float h = SkyGround( t, o.Seed ), Shore = 0.52;
			const float Cap = Ease( 0.80, 0.90, abs( p.z ) + ( h - 0.5 ) * 0.5 );
			const float Wet = Noise( t * 0.41 + 0.63 + o.Seed * 0.07 ).b;
			const vec3 Sea = mix( vec3( 0.010, 0.035, 0.085 ), vec3( 0.03, 0.14, 0.18 ), Ease( Shore - 0.07, Shore, h ) ) * ( 0.5 + o.Color );
			vec3 Land = mix( vec3( 0.36, 0.26, 0.16 ), mix( vec3( 0.10, 0.15, 0.055 ), o.Color * 0.30, 0.45 ), Ease( 0.40, 0.58, Wet ) );
			Land = mix( Land, vec3( 0.34, 0.31, 0.28 ), Ease( 0.62, 0.72, h ) ) * ( 0.7 + 0.6 * Noise( t * 2.9 ).a );
			const float Dry = Ease( Shore - 0.004, Shore + 0.004, h );
			Skin = mix( mix( Sea, Land, Dry ), vec3( 0.78 ), Cap );
			const float Step = max( 0.012, Pixel * 1.5 );
			const vec3 Grad = vec3( SkyGround( t + vec3( Step, 0.0, 0.0 ), o.Seed ), SkyGround( t + vec3( 0.0, Step, 0.0 ), o.Seed ), SkyGround( t + vec3( 0.0, 0.0, Step ), o.Seed ) ) - h;
			Bump = normalize( p - SkyTurn( Grad, -S.Time * 0.0012 ) / Step * 0.13 * Dry );
			// clouds go their own way, in swirls
			const vec3 u = SkyTurn( p, S.Time * 0.0030 );
			const vec3 Swirl = ( Noise( u * 0.40 + 0.2 ).bab - 0.5 ) * 0.20;
			const float Cl = Noise( u * vec3( 0.5, 0.5, 0.8 ) + Swirl + o.Seed * 0.05 ).b * 0.52 + Noise( u * 1.1 + Swirl * 1.5 ).r * 0.18 + Noise( u * 2.3 + Swirl ).a * 0.26 + 0.02;
			const float Cloud = pow( Ease( 0.47, 0.70, Cl ), 1.3 );
			Skin = mix( Skin, vec3( 0.80 ), Cloud * 0.95 );
			Bump = normalize( mix( Bump, p, Cloud * 0.7 ) );
			Shine = ( 1.0 - Dry ) * ( 1.0 - Cloud ) * ( 1.0 - Cap );
			const float City = Ease( 0.55, 0.75, Noise( t * 2.1 + 0.37 ).a ) * step( 0.62, SkyLuck( floor( t.xy * 150.0 ) + floor( t.z * 150.0 ) * 37.0 ) );
			Night = vec3( 1.0, 0.62, 0.26 ) * City * Dry * ( 1.0 - Cap ) * ( 1.0 - Cloud * 0.8 ) * 0.8;
			Air2 = 1.0;
		}
		const float Facing = dot( p, PL ), Lit = Sat( dot( Bump, PL ) ) * Ease( -0.05, 0.10, Facing );
		float Shade = 1.0;
		if ( Ringed && abs( PL.z ) > 0.02 ) {
			// the rings' shadow over it
			const float t2 = -p.z / PL.z;
			if ( t2 > 0.0 )
				Shade = 1.0 - 0.75 * SkyRingAt( length( p + PL * t2 ), o.Seed );
		}
		vec3 Of = Skin * Sun * ( Lit * Shade + 0.006 );
		// dusk along the edge of its night, its air over all of it
		Of *= mix( vec3( 1.0 ), mix( vec3( 1.25, 0.62, 0.34 ), vec3( 1.0 ), Ease( 0.0, 0.28, Facing ) ), Air2 * 0.8 );
		const vec3 Back = reflect( o.Way, n );
		Of += Shine * Sun * pow( Sat( dot( Back, L ) ), 60.0 ) * 0.9;
		Of += Night * Ease( 0.06, -0.12, Facing ) * mix( 0.12, 1.0, S.Night );
		Of += Haze * Air2 * pow( 1.0 - z, 2.6 ) * Ease( -0.18, 0.35, Facing ) * 0.75;
		c = mix( c, Air + Of * Clear, 1.0 - Ease( 1.0 - Pixel, 1.0 + Pixel, r ) );
	}
	if ( r >= 1.0 - Pixel && ( o.Kind == 0 || o.Kind == 1 || o.Kind == 7 ) )		// its air stands out past its edge
		c += Haze * exp( -( r - 1.0 ) / 0.018 ) * Ease( -0.25, 0.4, dot( Flat / max( r, 0.01 ), L ) ) * ( o.Kind == 0 ? 0.55 : 0.18 ) * Ease( 1.0 - Pixel, 1.0 + Pixel, r );
	if ( Rung > 0.0 && Deep <= 0.0 )
		c = mix( c, Air + Ring * Clear, Rung * 0.92 );
	return c;
}

vec3 SkyNebula( Thing o, vec3 d, vec3 c, float Dark )
{
	const float Ahead = dot( d, o.Way );
	if ( Ahead <= 0.0 || Dark <= 0.01 )
		return c;
	const vec2 q = vec2( dot( d, o.Right ), dot( d, o.Up ) ) / ( Ahead * tan( o.Size ) );
	const float r = length( q );
	if ( r > 1.25 )
		return c;
	// looked through from its front to its back: gas that glows, dust that hides what's behind it
	const vec3 Other = Sat( o.Color.brg * 0.8 + vec3( 0.05, 0.12, 0.20 ) );
	vec3 Sum = vec3( 0.0 );
	float Left = 1.0;
	for ( int i = 0; i < 9; i++ ) {
		const float z = ( i + 0.5 ) / 9.0 * 2.0 - 1.0;
		const vec3 p = vec3( q * ( 1.0 + z * 0.16 ), z ) * 0.30 + o.Seed * 0.119;
		const vec3 w = Noise( p * 0.7 ).bab - 0.5;
		const vec4 n = Noise( p + w * 0.36 ), n2 = Noise( p * 3.1 + w * 0.7 );
		const float Ball = Sat( 1.0 - dot( vec3( q, z * 0.8 ), vec3( q, z * 0.8 ) ) * ( 0.75 + 0.8 * n.a ) );
		const float a = Sat( 1.0 - abs( n.b - 0.5 ) * 8.0 ), b = Sat( 1.0 - abs( n2.b - 0.5 ) * 9.0 );
		const float Body = Ease( 0.44, 0.66, Noise( p * 0.55 + 0.17 ).b * 0.7 + n.a * 0.3 );
		const float Gas = Ball * ( Body * Body * 0.30 + ( a * a * 0.55 + b * b * 0.30 ) * ( 0.12 + Body ) );
		const float Soot = Ball * Ease( 0.55, 0.72, n2.b * 0.45 + n.a * 0.55 );
		Sum += Left * Gas * mix( o.Color, Other, Sat( n.a * 2.6 - 0.95 + z * 0.3 ) ) * 0.34;
		Left *= exp( -Soot * 1.1 - Gas * 0.12 );
	}
	// young stars in it
	const vec2 g = q * 9.0, Cell = floor( g ), Of = Cell + floor( o.Seed * 31.0 );
	const float Luck = SkyLuck( Of );
	if ( Luck > 0.90 ) {
		const float s = length( g - Cell - 0.3 - 0.4 * vec2( SkyLuck( Of + 3.0 ), SkyLuck( Of + 7.0 ) ) );
		Sum += ( exp( -s * s * 900.0 * o.Size ) * 2.5 + exp( -s * 9.0 ) * 0.10 ) * mix( vec3( 0.7, 0.85, 1.0 ), o.Color + 0.4, 0.3 ) * Sat( 1.2 - r ) * Left;
	}
	return mix( c, c * Left + Sum * 1.5, Dark );
}

// ---- ships: a wedge with what stands on it, its bow at x 1, its stern at -1

float SkyBox( vec3 p, vec3 b ) { const vec3 e = abs( p ) - b; return length( max( e, 0.0 ) ) + min( max( e.x, max( e.y, e.z ) ), 0.0 ); }

float SkyShip( vec3 p, float Kind )
{
	const float Back = 1.0 - p.x;
	const float Wide = Kind < 0.5 ? 0.30 : 0.20, High = Kind < 0.5 ? 0.060 : 0.075;
	float Hull = max( ( abs( p.y ) - Back * Wide ) * 0.95, ( abs( p.z ) - 0.004 - Back * High * ( 1.0 - 0.55 * Sat( abs( p.y ) / max( Back * Wide, 0.01 ) ) ) ) * 0.95 );
	Hull = max( max( Hull, -1.0 - p.x ), -( SkyBox( p, vec3( 2.0, 2.0, 0.006 ) ) ) * 0.6 );		// a line along its sides
	float Up = SkyBox( p - vec3( -0.48, 0.0, 0.115 ), vec3( 0.30, 0.15, 0.035 ) );
	Up = min( Up, SkyBox( p - vec3( -0.60, 0.0, 0.165 ), vec3( 0.18, 0.10, 0.03 ) ) );
	Up = min( Up, SkyBox( p - vec3( -0.74, 0.0, 0.23 ), vec3( 0.045, 0.045, 0.06 ) ) );
	Up = min( Up, SkyBox( p - vec3( -0.74, 0.0, 0.30 ), vec3( 0.045, Kind < 0.5 ? 0.13 : 0.07, 0.020 ) ) );
	const float Belly = length( ( p - vec3( -0.35, 0.0, -0.085 ) ) * vec3( 1.0, 1.0, 1.4 ) ) - 0.055;
	return min( min( Hull, Up ), Belly );
}

Fleet SkyFleetOf( Thing o )
{
	Fleet F;
	float s, c;
	s = sin( o.Tilt + o.Seed * 2.4 + 0.5 );
	c = cos( o.Tilt + o.Seed * 2.4 + 0.5 );
	F.Ahead = normalize( o.Right * c - o.Way * s * 0.8 + o.Up * 0.10 );
	F.Side = normalize( cross( vec3( 0.0, 0.0, 1.0 ), F.Ahead ) );
	F.Top = cross( F.Ahead, F.Side );
	return F;
}

// where a ship of it is, and half its length, in the fleet's radii
vec3 SkyShipAt( Sky S, Thing o, int i )
{
	if ( i == 0 )
		return vec3( sin( S.Time * 0.004 + o.Seed ) * 0.06, 0.05, 0.46 );
	const float a = i * 2.4 + o.Seed * 5.0, r = 0.45 + 0.5 * SkyLuck( vec2( i * 11.0 + 5.0, floor( o.Seed * 31.0 ) + 9.0 ) );
	return vec3( cos( a ) * r + sin( S.Time * 0.006 + i * 2.0 ) * 0.05, sin( a ) * r * 0.75, 0.11 + 0.12 * SkyLuck( vec2( i * 7.0 + 2.0, floor( o.Seed * 17.0 ) + 1.0 ) ) );
}

vec3 SkyFleet( Sky S, Thing o, vec3 d, vec3 c, vec3 Air )
{
	const float Ahead = dot( d, o.Way );
	if ( Ahead <= 0.0 )
		return c;
	const vec2 q = vec2( dot( d, o.Right ), dot( d, o.Up ) ) / ( Ahead * tan( o.Size ) );
	if ( dot( q, q ) > 3.2 )
		return c;
	const Fleet F = SkyFleetOf( o );
	const vec3 L = normalize( S.Hour - o.Way * 0.55 + vec3( 0.0, 0.0, 0.25 ) );
	const vec3 o3 = vec3( dot( o.Way, F.Ahead ), dot( o.Way, F.Side ), dot( o.Way, F.Top ) ), l3 = vec3( dot( L, F.Ahead ), dot( L, F.Side ), dot( L, F.Top ) );
	const int Ships = min( 4 + int( o.Rings ), 12 );
	const vec3 Fire = vec3( 0.35, 0.62, 1.0 );
	for ( int i = Ships - 1; i >= 0; i-- ) {
		const vec3 At = SkyShipAt( S, o, i );
		const vec2 l = ( q - At.xy ) / At.z;
		if ( dot( l, l ) > 2.6 )
			continue;
		const vec3 Across = o.Right * l.x + o.Up * l.y;
		const vec3 From = vec3( dot( Across, F.Ahead ), dot( Across, F.Side ), dot( Across, F.Top ) ) - o3 * 1.6;
		const float Kind = i > 0 && SkyLuck( vec2( i, floor( o.Seed * 7.0 ) + 77.0 ) ) > 0.5 ? 1.0 : 0.0, Pixel = max( PixelAngle() / tan( o.Size ) / At.z * 0.7, 0.002 );
		float t = 0.0, Near = 1.0;
		bool Hit = false;
		for ( int k = 0; k < 40 && t < 3.2; k++ ) {
			const float e = SkyShip( From + o3 * t, Kind );
			Near = min( Near, e );
			if ( e < 0.003 ) {
				Hit = true;
				break;
			}
			t += max( e, 0.006 );
		}
		if ( Hit || Near < Pixel ) {
			const vec3 p = From + o3 * t;
			const vec2 h = vec2( 0.006, 0.0 );
			const float e = SkyShip( p, Kind );
			const vec3 n = normalize( vec3( SkyShip( p + h.xyy, Kind ), SkyShip( p + h.yxy, Kind ), SkyShip( p + h.yyx, Kind ) ) - e + 1e-6 );
			float Sun = Sat( dot( n, l3 ) );
			if ( Hit && Sun > 0.0 )		// what stands on it casts its shadow
				for ( float u = 0.03; u < 0.5; u *= 1.7 )
					Sun *= Sat( SkyShip( p + n * 0.01 + l3 * u, Kind ) / u * 8.0 );
			const float Close = Sat( 0.02 / Pixel );
			const vec3 g = floor( p * vec3( 26.0, 34.0, 60.0 ) );
			const float Plate = 0.80 + 0.28 * ( SkyLuck( g.xy + g.z * 19.0 ) - 0.3 ) * Close;
			vec3 Of = o.Color * 0.85 * Plate * ( Sun * 1.05 + 0.03 + 0.10 * dot( S.Mean, vec3( 0.33 ) ) );
			const vec3 w = floor( p * vec3( 110.0, 110.0, 130.0 ) );
			Of += vec3( 1.0, 0.90, 0.70 ) * step( 0.93, SkyLuck( w.xy + w.z * 53.0 ) ) * ( p.z > 0.05 || abs( p.z ) < 0.03 ? 1.0 : 0.15 ) * 0.5 * Close * ( 0.25 + 0.75 * S.Night );
			c = mix( c, Air + Of * 0.9, Hit ? 1.0 : Sat( 1.0 - Near / Pixel ) );
		}
		// its engines: seen from behind and from the side
		const float Behind = Sat( dot( o3, vec3( 1.0, 0.0, 0.0 ) ) * 0.8 + 0.42 );
		for ( int m = -1; m <= 1; m++ ) {
			const vec3 Of = F.Ahead * -1.02 + F.Side * ( m * 0.17 );
			const float r = length( l - vec2( dot( Of, o.Right ), dot( Of, o.Up ) ) );
			c += Fire * ( exp( -r * r / 0.0022 ) * 2.2 + exp( -r / 0.075 ) * 0.22 ) * Behind * ( 0.9 + 0.1 * sin( S.Time * 21.0 + i * 3.0 + m ) );
		}
	}
	return c;
}

// two fleets near each other fight: bolts from the one to the other, and what they hit
vec3 SkyFight( Sky S, Thing a, Thing b, vec3 d, int Pair )
{
	vec3 c = vec3( 0.0 );
	if ( dot( a.Way, b.Way ) < 0.80 || dot( d, a.Way ) < 0.7 )
		return c;
	const float Size = min( a.Size, b.Size );
	for ( int i = 0; i < 14; i++ ) {
		const float Goes = 0.55 + 0.5 * SkyLuck( vec2( i, Pair + 40.0 ) ), Beat = S.Time * Goes + i * 1.7, Turn = floor( Beat ), t = fract( Beat );
		const vec2 Of = vec2( Turn, i * 13.0 + Pair );
		if ( SkyLuck( Of + 3.0 ) < 0.35 )
			continue;
		const bool Back = SkyLuck( Of ) > 0.5;
		const vec3 s = SkyShipAt( S, a, int( SkyLuck( Of + 9.0 ) * 4.0 ) ), e = SkyShipAt( S, b, int( SkyLuck( Of + 21.0 ) * 4.0 ) );
		vec3 From = normalize( a.Way + ( a.Right * s.x + a.Up * s.y ) * tan( a.Size ) ), To = normalize( b.Way + ( b.Right * e.x + b.Up * e.y ) * tan( b.Size ) );
		if ( Back ) {
			const vec3 Swap = From;
			From = To;
			To = Swap;
		}
		const vec3 Color = Back ? vec3( 1.0, 0.16, 0.10 ) : vec3( 0.20, 1.0, 0.24 );
		if ( t < 0.72 ) {
			const float At = t / 0.72;
			const vec3 p0 = mix( From, To, At ), p1 = mix( From, To, min( At + 0.07, 1.0 ) ), v = p1 - p0;
			const float u = Sat( dot( d - p0, v ) / max( dot( v, v ), 1e-8 ) ), r = length( d - p0 - v * u ) / Size;
			c += Color * ( exp( -r * r / 0.00012 ) * 3.0 + exp( -r / 0.018 ) * 0.25 );
		} else {
			const float Old = ( t - 0.72 ) / 0.28, r = length( d - To ) / Size;
			c += mix( vec3( 1.0, 0.85, 0.6 ), vec3( 1.0, 0.35, 0.1 ), Old ) * exp( -r * r / ( 0.0006 + Old * 0.006 ) ) * ( 1.0 - Old ) * ( 1.0 - Old ) * 2.4;
		}
	}
	return c;
}

vec3 SkyBolt( Sky S, vec3 d )
{
	if ( S.Flash < 0.03 || S.FlashAge > 0.30 || d.z < 0.0 || d.z > 0.24 )
		return vec3( 0.0 );
	const float Its = S.FlashFrom * 6.2831853, At = atan( d.y, d.x ), Off = At - Its - 6.2831853 * round( ( At - Its ) / 6.2831853 );
	const vec2 w = vec2( Noise( vec3( d.z * 1.1, S.FlashFrom * 7.0, 0.4 ) ).b, Noise( vec3( d.z * 6.0, S.FlashFrom * 3.0, 0.8 ) ).a ) - 0.5;
	float r = abs( Off - w.x * 0.34 - w.y * 0.05 );
	const float Fork = 0.10 + 0.07 * fract( S.FlashFrom * 13.0 );
	const float r2 = d.z < Fork ? abs( Off - w.x * 0.34 - ( Fork - d.z ) * 0.8 - ( Noise( vec3( d.z * 5.0, 0.2, S.FlashFrom * 11.0 ) ).a - 0.5 ) * 0.07 ) * 1.8 : 1.0;
	r = min( r, r2 );
	return vec3( 0.70, 0.80, 1.0 ) * S.Flash * ( exp( -r * r / 0.0000022 ) * 26.0 + exp( -r / 0.010 ) * 0.9 ) * Ease( 0.24, 0.19, d.z );
}
