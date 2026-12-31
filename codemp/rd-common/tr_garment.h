/*
===========================================================================
Copyright (C) 2013 - 2026, OpenJK contributors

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

// tr_garment.h -- a hood, robe, cloak or mask on its way on or off a player (/hood, /cloak, /mask,
// client/cl_outfit.cpp): where the points of its surfaces go, for both renderers.
//
// The way each moves is from Vytorin's "Hood MP" mod for OpenJK (GPLv2), made for RPMod's players:
// all worked out from how far along the gesture is (pull, 0 worn to 1 off; the hood 0 down to 1 up).
// A model's points are x and y across with -y ahead and z up; the skinned body x ahead, y left, z up,
// its feet at -24.

#pragma once

#include <vector>

static inline float Garment_Ease( float x ) {
	x = Com_Clamp( 0.0f, 1.0f, x );
	return x * x * ( 3.0f - 2.0f * x );
}

// drawn on both sides: its inside shows as it comes off
static inline bool Garment_Lined( int motion ) {
	return motion == GARMENT_ROBE || motion == GARMENT_SCARF || motion == GARMENT_BLINDFOLD;
}

// the hood rolled over the head, before it's skinned: its hem stays at the collar. The points to use
static inline mdxmVertex_t *Garment_Fold( mdxmVertex_t *v, int numVerts, int motion, float pull, std::vector<mdxmVertex_t> &folded ) {
	if ( motion != GARMENT_HOOD || numVerts <= 0 )
		return v;
	folded.assign( v, v + numVerts );
	for ( mdxmVertex_t &vert : folded ) {
		float *p = vert.vertCoords, *n = vert.normal;
		const float y = p[1], ny = n[1], nz = n[2];
		const float top = Q_max( p[2] - 61.0f, 0.0f );
		const float w = Com_Clamp( 0.0f, 1.0f, ( p[2] - 57.5f ) * 0.25f );
		const float a = atan2f( top, y ), r = sqrtf( y * y + top * top );
		const float b = a * pull - ( 1.0f - pull ) * 0.14f, turn = ( b - a ) * w;

		p[0] *= 1.0f + 0.07f * w * sinf( (float)M_PI * pull );
		p[1] += w * ( cosf( b ) * r - y );
		p[2] += w * ( sinf( b ) * r - top );
		n[1] = ny * cosf( turn ) - nz * sinf( turn );
		n[2] = ny * sinf( turn ) + nz * cosf( turn );
	}
	return folded.data();
}

// a robe with sleeves: it opens at the front, the sleeves slide off behind, and it gathers on the floor
static inline void Garment_Robe( const mdxmVertex_t *rest, vec4_t *xyz, vec4_t *normal, int numVerts, bool on, float u ) {
	const float floorZ = -23.5f;
	float high = -1000.0f, low = 1000.0f;

	for ( int i = 0; i < numVerts; i++ ) {
		high = Q_max( high, rest[i].vertCoords[2] );
		low = Q_min( low, rest[i].vertCoords[2] );
	}
	const bool skirt = low < 28.0f && high <= 49.0f, bodice = low >= 38.0f && high > 51.0f;

	for ( int i = 0; i < numVerts; i++ ) {
		float *p = xyz[i], *n = normal[i];
		const float *b = rest[i].vertCoords;
		const float side = Com_Clamp( -1.0f, 1.0f, b[0] * 0.5f ), left = side * 0.5f + 0.5f;
		const float length = Com_Clamp( 0.0f, 1.0f, ( 57.0f - b[2] ) / 53.0f ), height = 1.0f - length;
		const float cuff = Garment_Ease( ( fabsf( b[0] ) - 8.0f ) / 10.0f ) * Garment_Ease( ( b[2] - 27.0f ) / 10.0f );
		const float rim = Com_Clamp( 0.0f, 1.0f, atan2f( fabsf( b[0] ), b[1] ) / 2.52f );
		const float flutter = sinf( 15.0f * rim + 3.1f * length + left * 1.1f );
		const float open = Garment_Ease( ( u - 0.04f - 0.058f * length ) / 0.265f );
		const float shrug = Garment_Ease( ( u - 0.225f ) / 0.22f );
		const float slip = Garment_Ease( ( u - 0.33f - 0.055f * ( 1.0f - left ) ) / 0.23f );
		const float sleeve = 1.0f - cuff * ( 1.0f - slip );		// the cuffs go with the wrists till they slip
		const float fan = 1.0f - Garment_Ease( ( u - 0.40f ) / 0.46f );
		float lateral = side * rim * ( 16.0f + 19.5f * length ) * ( 0.82f + 0.18f * fan );
		float back = -6.4f - 6.0f * length + rim * ( 5.0f - 3.0f * shrug ) - 5.0f * shrug;

		lateral += side * shrug * height * ( 3.0f + 3.0f * rim ) + ( 2.0f * left - 1.0f ) * flutter * length * 1.75f;
		back += flutter * ( 0.55f + 1.6f * length );

		// the panels of different surfaces onto one height, or their seam at the belt opens
		const float seam = Garment_Ease( 1.0f - fabsf( b[2] - 44.0f ) / 8.0f ), collar = Garment_Ease( ( b[2] - 56.0f ) / 10.0f );
		const float drape = b[2] - 27.0f + seam * ( skirt ? 2.45f : bodice ? -1.15f : 0.0f ) - collar * 11.4f;
		float x = p[0] + ( back - p[0] ) * open * sleeve;
		float y = ( p[1] + ( lateral - p[1] ) * open * sleeve ) * ( 1.0f - 0.6f * open * collar );
		float z = p[2] + ( drape - p[2] ) * open * sleeve;

		z += open * fan * ( length * ( 1.9f + 6.6f * rim ) + height * 1.8f );
		z -= shrug * ( 4.8f + 4.0f * height ) * sleeve;

		// down, and folded where it lands. Put on, it's gathered at the wrists behind the waist instead
		const float gravity = Com_Clamp( 0.0f, 1.0f, ( u - 0.322f - 0.09f * ( 1.0f - left ) - 0.109f * cuff ) / 0.43f );
		const float fold = cosf( 17.0f * length + 5.0f * rim + 1.7f * left );
		const float pooled = floorZ + 0.45f + height * ( 4.4f + 2.35f * fold ) + 0.85f * flutter + 1.1f * rim + ( on ? height * 16.0f : 0.0f );

		z -= gravity * gravity * ( on ? 0.2f : 1.0f ) * 64.0f;
		const float contact = Garment_Ease( ( pooled + 5.0f - z ) / 6.0f );
		const float gather = on ? Garment_Ease( ( u - 0.34f - 0.065f * ( 1.0f - left ) ) / 0.205f ) : contact;

		z = Q_max( z, pooled );
		x += gather * ( 5.1f * fold + 5.0f * ( height - 0.4f ) + 3.5f );
		y += gather * ( ( on ? 0.62f : 1.04f ) * lateral - y - 7.7f * height + flutter * 3.25f );
		if ( !on )
			z += ( floorZ - 2.0f - z ) * Garment_Ease( ( u - 0.91f ) / 0.09f );		// into the floor, nothing left lying
		VectorSet( p, x, y, z );
		n[2] += ( 0.92f - n[2] ) * contact;
		VectorNormalize( n );
	}
}

// a cloak: loose at the clasp, or a shoulder after the other, then down to one side, its collar first
static inline void Garment_Cloak( vec4_t *xyz, int numVerts, int motion, bool on, float u ) {
	for ( int i = 0; i < numVerts; i++ ) {
		float *p = xyz[i];
		const float top = Com_Clamp( 0.0f, 1.0f, ( p[2] + 24.0f ) / 54.0f );
		float loose = u;

		if ( motion != GARMENT_CLOAK ) {
			const float left = Garment_Ease( ( p[1] + 3.0f ) / 6.0f );
			const float latch = motion == GARMENT_CLOAK_NECK ? Garment_Ease( ( u - 0.085f ) / 0.18f )
				: left * Garment_Ease( ( u - 0.025f ) / 0.15f ) + ( 1.0f - left ) * Garment_Ease( ( u - 0.19f ) / 0.14f );
			const float grip = Garment_Ease( ( p[2] - 16.0f ) / 11.0f ) * Garment_Ease( ( p[0] + 3.0f ) / 6.0f ) * latch
				* ( 1.0f - Garment_Ease( ( u - 0.34f ) / 0.28f ) );

			p[0] += grip * 1.25f;
			p[1] += grip * ( 2.0f * left - 1.0f ) * ( motion == GARMENT_CLOAK_NECK ? 0.8f : 1.55f );
			p[2] += grip * ( motion == GARMENT_CLOAK_NECK ? 0.6f : -1.35f );
			loose = Com_Clamp( 0.0f, 1.0f, ( u - 0.32f ) / 0.68f );
		}
		const float t = Com_Clamp( 0.0f, 1.0f, loose - 0.15f * ( 1.0f - top ) * sinf( loose * (float)M_PI ) );
		const float slide = Garment_Ease( t / 0.86f ) * ( on ? 0.49f : 1.0f ), release = Garment_Ease( ( t - 0.05f ) / 0.46f );
		const float fall = Com_Clamp( 0.0f, 1.0f, ( t - 0.27f ) / 0.71f ) * ( on ? 0.42f : 1.0f );
		const float fold = Garment_Ease( ( t - 0.06f ) / 0.51f );
		const float wave = sinf( 5.0f * top - 7.0f * t ) * sinf( t * (float)M_PI );

		p[2] -= Com_Clamp( 0.0f, 1.0f, ( fabsf( p[1] ) - 6.0f ) / 6.0f ) * fold * 10.0f;
		p[0] = p[0] * ( 1.0f - 0.62f * fold ) - 10.0f * release + 3.4f * wave + 5.0f * top * fold;
		p[1] = p[1] * ( 1.0f - 0.65f * fold ) + slide * ( 31.0f + 13.0f * top ) + 2.5f * wave;
		p[2] = -23.3f + ( p[2] + 23.3f ) * ( 1.0f - 0.98f * fall * fall ) + 5.2f * sinf( t * (float)M_PI ) + 1.4f * wave;
		p[2] = Q_max( p[2], -23.6f );
	}
}

// a mask comes forward off the face, a helmet up over the head, then down with the hands
static inline void Garment_Mask( vec4_t *xyz, vec4_t *normal, int numVerts, bool helmet, float u ) {
	const float clear = Garment_Ease( u / ( helmet ? 0.45f : 0.37f ) );
	const float away = Garment_Ease( ( u - ( helmet ? 0.32f : 0.12f ) ) / ( helmet ? 0.39f : 0.5f ) );
	const float drop = Garment_Ease( ( u - ( helmet ? 0.57f : 0.37f ) ) / ( helmet ? 0.43f : 0.63f ) );
	const float forward = helmet ? 1.1f * clear + 12.6f * away : 7.5f * clear + 4.0f * away;
	const float height = helmet ? 11.8f * clear - 25.0f * drop : 0.7f * clear - 14.5f * drop;
	const float c = cosf( ( helmet ? 0.32f : 0.5f ) * drop ), s = sinf( ( helmet ? 0.32f : 0.5f ) * drop );

	for ( int i = 0; i < numVerts; i++ ) {
		float *p = xyz[i], *n = normal[i];
		const float x = p[0] - 1.0f, z = p[2] - 35.0f, nx = n[0];

		p[0] = 1.0f + forward + c * x + s * z;
		p[2] = 35.0f + height - s * x + c * z;
		n[0] = c * nx + s * n[2];
		n[2] = c * n[2] - s * nx;
	}
}

// a scarf unwound to one side, a blindfold taken forward, both gathered into a hand
static inline void Garment_Scarf( const mdxmVertex_t *rest, vec4_t *xyz, int numVerts, bool blindfold, float u ) {
	for ( int i = 0; i < numVerts; i++ ) {
		float *p = xyz[i];
		const float *b = rest[i].vertCoords;
		const float side = Com_Clamp( -1.0f, 1.0f, b[0] / 4.0f );
		vec3_t to, hand;
		float loose, gather;

		if ( blindfold ) {
			const float drop = Garment_Ease( ( u - 0.30f ) / 0.49f ), take = Garment_Ease( ( u - 0.56f ) / 0.35f );

			loose = Garment_Ease( u / 0.32f );
			gather = Garment_Ease( ( u - 0.81f ) / 0.19f );
			VectorSet( to, 9.0f + 4.0f * drop - 5.0f * take + 0.24f * p[0], -8.0f * take + ( 1.0f - 0.30f * drop - 0.50f * take ) * p[1],
				p[2] - 0.5f - 9.0f * drop - 6.0f * take - ( 1.0f - side * side ) * ( 1.0f + 2.0f * drop ) );
			VectorSet( hand, 7.0f, -10.0f, 16.0f );
		} else {
			const float hang = Com_Clamp( 0.0f, 1.0f, ( 57.0f - b[2] ) / 42.0f );
			const float v = Com_Clamp( 0.0f, 1.0f, u - 0.19f * hang * sinf( (float)M_PI * u ) );
			const float cast = Garment_Ease( ( v - 0.18f ) / 0.46f ), lower = Garment_Ease( ( v - 0.47f ) / 0.52f );
			const float ripple = sinf( 15.0f * hang - 6.0f * v + side );

			loose = Garment_Ease( ( v - 0.055f * ( 1.0f - side ) ) / 0.32f );
			gather = Garment_Ease( ( u - 0.72f ) / 0.28f );
			VectorSet( to, 7.0f + 4.0f * cast - 5.0f * lower + ( p[0] - 1.0f ) * ( 0.34f - 0.21f * cast ) + ripple * ( 0.25f + 2.0f * hang ),
				2.0f + 10.0f * cast + lower + side * ( 5.0f - 3.0f * cast ) - hang * ( 6.0f + 4.0f * ripple ),
				28.0f - 3.0f * cast - 11.0f * lower + ( b[2] - 57.0f ) * ( 0.98f - 0.46f * lower ) - side * ( 1.0f - cast ) );
			VectorSet( hand, 5.0f, 12.0f, 14.0f );
		}
		for ( int k = 0; k < 3; k++ ) {
			p[k] += loose * ( to[k] - p[k] );
			p[k] += gather * ( hand[k] - p[k] );
		}
	}
}

// the skinned points of one of its surfaces moved (the hood's are already, by Garment_Fold)
static inline void Garment_Move( const mdxmVertex_t *rest, vec4_t *xyz, vec4_t *normal, int numVerts, int motion, bool on, float pull ) {
	switch ( motion ) {
	case GARMENT_MASK:
	case GARMENT_HELMET:
		Garment_Mask( xyz, normal, numVerts, motion == GARMENT_HELMET, pull );
		break;
	case GARMENT_CLOAK:
	case GARMENT_CLOAK_NECK:
	case GARMENT_CLOAK_SHOULDERS:
		Garment_Cloak( xyz, numVerts, motion, on, pull );
		break;
	case GARMENT_ROBE:
		Garment_Robe( rest, xyz, normal, numVerts, on, pull );
		break;
	case GARMENT_SCARF:
	case GARMENT_BLINDFOLD:
		Garment_Scarf( rest, xyz, numVerts, motion == GARMENT_BLINDFOLD, pull );
		break;
	default:
		break;
	}
}
