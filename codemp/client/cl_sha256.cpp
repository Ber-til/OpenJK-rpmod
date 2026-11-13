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

// cl_sha256.cpp -- SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104), for signing space flights' UDP
// packets (cl_spacenet.cpp). Written from the standard; small, the same on every platform.

#include "cl_space.h"
#include <string.h>

typedef struct {
	uint32_t	h[8];
	uint8_t		block[64];
	uint32_t	used;
	uint64_t	bits;
} sha256_t;

static const uint32_t shaK[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define ROR( x, n )	( ( ( x ) >> ( n ) ) | ( ( x ) << ( 32 - ( n ) ) ) )

static void SHA_Block( sha256_t *s, const uint8_t *p ) {
	uint32_t w[64], a, b, c, d, e, f, g, h;

	for ( int i = 0; i < 16; i++ )
		w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
	for ( int i = 16; i < 64; i++ ) {
		const uint32_t s0 = ROR( w[i - 15], 7 ) ^ ROR( w[i - 15], 18 ) ^ ( w[i - 15] >> 3 );
		const uint32_t s1 = ROR( w[i - 2], 17 ) ^ ROR( w[i - 2], 19 ) ^ ( w[i - 2] >> 10 );

		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
	e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
	for ( int i = 0; i < 64; i++ ) {
		const uint32_t t1 = h + ( ROR( e, 6 ) ^ ROR( e, 11 ) ^ ROR( e, 25 ) ) + ( ( e & f ) ^ ( ~e & g ) ) + shaK[i] + w[i];
		const uint32_t t2 = ( ROR( a, 2 ) ^ ROR( a, 13 ) ^ ROR( a, 22 ) ) + ( ( a & b ) ^ ( a & c ) ^ ( b & c ) );

		h = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
	}
	s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
	s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void SHA_Init( sha256_t *s ) {
	static const uint32_t start[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };

	memcpy( s->h, start, sizeof( start ) );
	s->used = 0;
	s->bits = 0;
}

static void SHA_Update( sha256_t *s, const uint8_t *data, size_t len ) {
	s->bits += (uint64_t)len * 8;
	while ( len ) {
		const size_t n = ( 64 - s->used ) < len ? 64 - s->used : len;

		memcpy( s->block + s->used, data, n );
		s->used += (uint32_t)n;
		data += n;
		len -= n;
		if ( s->used == 64 ) {
			SHA_Block( s, s->block );
			s->used = 0;
		}
	}
}

static void SHA_Final( sha256_t *s, uint8_t out[32] ) {
	const uint64_t bits = s->bits;
	uint8_t pad = 0x80, len[8];

	SHA_Update( s, &pad, 1 );
	pad = 0;
	while ( s->used != 56 )
		SHA_Update( s, &pad, 1 );
	for ( int i = 0; i < 8; i++ )
		len[i] = (uint8_t)( bits >> ( 56 - i * 8 ) );
	SHA_Update( s, len, 8 );
	for ( int i = 0; i < 8; i++ ) {
		out[i * 4] = (uint8_t)( s->h[i] >> 24 );
		out[i * 4 + 1] = (uint8_t)( s->h[i] >> 16 );
		out[i * 4 + 2] = (uint8_t)( s->h[i] >> 8 );
		out[i * 4 + 3] = (uint8_t)s->h[i];
	}
}

void CL_Sha256( const void *data, size_t len, uint8_t out[32] ) {
	sha256_t s;

	SHA_Init( &s );
	SHA_Update( &s, (const uint8_t *)data, len );
	SHA_Final( &s, out );
}

// HMAC-SHA256 with a key of at most 64 bytes (ours are 16)
void CL_HmacSha256( const uint8_t *key, size_t keyLen, const void *data, size_t len, uint8_t out[32] ) {
	uint8_t pad[64], inner[32];
	sha256_t s;

	memset( pad, 0, sizeof( pad ) );
	memcpy( pad, key, keyLen > 64 ? 64 : keyLen );
	for ( int i = 0; i < 64; i++ )
		pad[i] ^= 0x36;
	SHA_Init( &s );
	SHA_Update( &s, pad, 64 );
	SHA_Update( &s, (const uint8_t *)data, len );
	SHA_Final( &s, inner );
	for ( int i = 0; i < 64; i++ )
		pad[i] ^= 0x36 ^ 0x5c;
	SHA_Init( &s );
	SHA_Update( &s, pad, 64 );
	SHA_Update( &s, inner, 32 );
	SHA_Final( &s, out );
}
