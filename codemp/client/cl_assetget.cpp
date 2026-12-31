/*
===========================================================================
Copyright (C) 2026, OpenJK-rpmod contributors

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

// cl_assetget.cpp -- one asset downloaded, checked and put in its folder: see cl_assetcore.h
//
// It's written to rpmod/.updates first, under a name the game never loads, and only moved to its own once
// its size, its SHA-1 and RPMod's signature are right. One that takes the place of another, which the game has
// open, or has to be unpacked, is kept there for the next start instead (cl_assetpending.cpp).
//
// The signature is of what's in the file, not of its name or folder: those are only what the service
// says, so where a file may go is settled here (AssetGet_Place).

#include "cl_assetcore.h"
#include "cl_assetfile.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

using namespace assetfile;

#define GET_SPARE			( (int64_t)64 * 1024 * 1024 )	// left free on the disk besides
#define GET_STALE_SECS		( 24 * 60 * 60 )			// what a crash left there goes after this long

// the folders an asset may go in, spelled as they are when they have to be made
static const char *const getDirs[] = { "rpmod", "base", "JEDI" };

/*
===============================================================================

THE SIGNATURE: RSA, 2048 bits, PKCS #1 v1.5 around the bare 20 bytes of the SHA-1. RPMod's signatures don't
have the usual DigestInfo in front of them

===============================================================================
*/

#define RSA_BYTES	256
#define RSA_WORDS	( RSA_BYTES / 4 )

// RPMod's public key (its exponent 65537), the same in the RPMod Launcher and in RPMod-Updater.sh
#if defined(ASSETS_TEST_SERVER)
static const char getKey[] = ASSETS_TEST_KEY;
#else
static const char getKey[] =
	"cb6bff7a7f29d83c0aadbdd1f4f4e8560a47ee6003629363e0ee16ec34747685"
	"05d692463ab5fb7d4756266160c853d16c41e88df60c1074218f91349cab97d7"
	"c7f80673e8287d26f3e15b5d606914d8d086476dbdc3043c1338f47986500e54"
	"f51d63c59bfd2b528bd39cb2c24b9d963aeac69f3f31bd4fc3db9c727fcf0fe0"
	"c060e041e75a278b2de284ffe916e1e3f3204b6e9297da7a6c5ab53ddd36f862"
	"4d640f92a86275fd8fb5ba7cbe8aeebe8f6faeb402cfd1857a436baf4a930adc"
	"c5a314335e2887832d93500953dff9128cfcc1527c2bd320f8cbb0ae36ec174d"
	"fa1310de279888f813fa52f497436fdf6cd91f4bc71fc7abe18c91c026fd3a9d";
#endif

namespace {

struct big_t {
	uint32_t	w[RSA_WORDS];		// the lowest first
};

bool Below( const big_t &a, const big_t &b ) {
	for ( int i = RSA_WORDS - 1; i >= 0; i-- ) {
		if ( a.w[i] != b.w[i] )
			return a.w[i] < b.w[i];
	}
	return false;
}

uint32_t Add( big_t &a, const big_t &b ) {
	uint64_t carry = 0;

	for ( int i = 0; i < RSA_WORDS; i++ ) {
		carry += (uint64_t)a.w[i] + b.w[i];
		a.w[i] = (uint32_t)carry;
		carry >>= 32;
	}
	return (uint32_t)carry;
}

void Sub( big_t &a, const big_t &b ) {
	uint64_t borrow = 0;

	for ( int i = 0; i < RSA_WORDS; i++ ) {
		const uint64_t t = (uint64_t)a.w[i] - b.w[i] - borrow;

		a.w[i] = (uint32_t)t;
		borrow = t >> 63;
	}
}

// a + b mod n, both below n
void AddMod( big_t &a, const big_t &b, const big_t &n ) {
	if ( Add( a, b ) || !Below( a, n ) )
		Sub( a, n );
}

// a bit at a time: slow for arithmetic, a few ms for the 17 of these a signature takes
big_t MulMod( const big_t &a, const big_t &b, const big_t &n ) {
	big_t r;

	memset( &r, 0, sizeof( r ) );
	for ( int i = RSA_WORDS * 32 - 1; i >= 0; i-- ) {
		AddMod( r, r, n );
		if ( b.w[i / 32] >> ( i % 32 ) & 1 )
			AddMod( r, a, n );
	}
	return r;
}

big_t FromBytes( const uint8_t *p ) {
	big_t r;

	for ( int i = 0; i < RSA_WORDS; i++ ) {
		const uint8_t *q = p + RSA_BYTES - 4 - i * 4;

		r.w[i] = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8 | q[3];
	}
	return r;
}

bool FromHex( const char *hex, uint8_t *out, size_t count ) {
	if ( strlen( hex ) != count * 2 )
		return false;
	for ( size_t i = 0; i < count * 2; i++ ) {
		const char c = hex[i];
		const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;

		if ( v < 0 )
			return false;
		out[i / 2] = (uint8_t)( i & 1 ? out[i / 2] | v : v << 4 );
	}
	return true;
}

bool FromBase64( const std::string &s, std::string &out ) {
	uint32_t bits = 0;
	int have = 0;
	size_t len = s.size();

	if ( len % 4 )
		return false;
	for ( int pad = 0; pad < 2 && len && s[len - 1] == '='; pad++ )
		len--;
	for ( size_t i = 0; i < len; i++ ) {
		const char c = s[i];
		const int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
			: c == '+' ? 62 : c == '/' ? 63 : -1;

		if ( v < 0 )
			return false;
		bits = bits << 6 | (uint32_t)v;
		have += 6;
		if ( have >= 8 ) {
			have -= 8;
			out += (char)( bits >> have & 255 );
		}
	}
	return true;
}

}

bool AssetGet_Signed( const std::string &hash, const std::string &signature ) {
	uint8_t key[RSA_BYTES], want[RSA_BYTES];
	std::string raw;

	// what a right one opens to, whole: 00 01 ff... 00 and the hash
	memset( want, 0xff, sizeof( want ) );
	want[0] = 0;
	want[1] = 1;
	want[RSA_BYTES - 21] = 0;
	if ( !FromHex( getKey, key, RSA_BYTES ) || !FromHex( hash.c_str(), want + RSA_BYTES - 20, 20 )
		|| signature.size() > 1024 || !FromBase64( signature, raw ) || raw.size() != RSA_BYTES )
		return false;

	const big_t n = FromBytes( key ), s = FromBytes( (const uint8_t *)raw.data() ), w = FromBytes( want );
	if ( !Below( s, n ) )
		return false;
	big_t r = s;
	for ( int i = 0; i < 16; i++ )
		r = MulMod( r, r, n );
	r = MulMod( r, s, n );
	return !memcmp( &r, &w, sizeof( r ) );
}

/*
===============================================================================

WHERE IT GOES

===============================================================================
*/

namespace {

// names Windows keeps for devices, whatever comes after the first dot
bool Reserved( const std::string &lower ) {
	static const char *const names[] = { "con", "prn", "aux", "nul", "clock$", "conin$", "conout$" };
	std::string stem = lower.substr( 0, lower.find( '.' ) );

	while ( !stem.empty() && stem[stem.size() - 1] == ' ' )
		stem.erase( stem.size() - 1 );
	for ( size_t i = 0; i < sizeof( names ) / sizeof( names[0] ); i++ ) {
		if ( stem == names[i] )
			return true;
	}
	return stem.size() == 4 && ( !stem.compare( 0, 3, "com" ) || !stem.compare( 0, 3, "lpt" ) ) && stem[3] >= '0' && stem[3] <= '9';
}

}

bool AssetGet_Place( const assetUpdate_t &u, std::string &dir, std::string &name, std::string &why ) {
	const std::string lower = Lower( u.name );

	dir.clear();
	name.clear();
	for ( size_t i = 0; i < sizeof( getDirs ) / sizeof( getDirs[0] ); i++ ) {
		if ( Lower( u.dir ) == Lower( getDirs[i] ) )
			dir = getDirs[i];
	}
	if ( dir.empty() ) {
		why = "it goes in a folder the game doesn't put assets in";
		return false;
	}
	// what's in a name: letters, digits and these. So no path, no drive, no stream, no quote, no colour
	if ( u.name.empty() || u.name.size() > 100
		|| u.name.find_first_not_of( "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ._-+()[]!,'&=@#~" ) != std::string::npos
		|| u.name[0] == '.' || u.name[0] == ' ' || u.name.find( ".." ) != std::string::npos || Reserved( lower ) ) {
		why = "its name isn't one the game may use";
		return false;
	}
	if ( lower.size() < 5 || lower.compare( lower.size() - 4, 4, ".pk3" ) || lower[lower.size() - 5] == ' ' || lower[lower.size() - 5] == '.' ) {
		why = "it isn't a pk3";
		return false;
	}
	if ( lower.size() == 11 && !lower.compare( 0, 6, "assets" ) && lower[6] >= '0' && lower[6] <= '9' ) {
		why = "it has the name of one of the game's own pk3s";
		return false;
	}
	if ( !u.path.empty() && u.path != u.dir + "/" + u.name ) {
		why = "its folder and its path don't agree";
		return false;
	}
	name = u.name;
	return true;
}

/*
===============================================================================

DOWNLOADING

===============================================================================
*/

namespace {

struct writing_t {
	FILE				*file;
	const assetGet_t	*get;
};

bool Write( void *user, const char *data, size_t len ) {
	writing_t *w = (writing_t *)user;

	if ( fwrite( data, 1, len, w->file ) != len )
		return false;
	w->get->progress( w->get->user, (int64_t)len );
	return true;
}

// "" when it's downloaded, checked and at part
std::string Fetch( const assetUpdate_t &u, const assetGet_t &get, const native_t &part ) {
	assetRequest_t req;
	writing_t w;
	std::string hash;
	int64_t size = 0;

	for ( size_t i = 0; i < u.url.size(); i++ ) {
		if ( (unsigned char)u.url[i] < 0x20 || (unsigned char)u.url[i] >= 0x7f )
			return "its address isn't a web address";
		// the service leaves spaces in them
		if ( u.url[i] == ' ' )
			req.url += "%20";
		else
			req.url += u.url[i];
	}
	w.get = &get;
	w.file = Open( part, true );
	if ( !w.file )
		return "the game can't write in GameData/rpmod";
	req.userAgent = *get.userAgent;
	req.limit = u.size;
	req.sink = Write;
	req.user = &w;
	req.cancel = get.cancel;
#if defined(ASSETS_TEST_SERVER)
	req.allowHttp = true;
#endif
	const bool came = AssetHttp_Do( req );
	const bool written = Flush( w.file );
	if ( fclose( w.file ) != 0 || ( came && !written ) )
		return "it couldn't be written to the disk";
	if ( !came )
		return req.error;
	if ( req.status != 200 )
		return "the server answered " + std::to_string( req.status );

	get.verifying( get.user );
	if ( !HashFile( part, get.cancel, size, hash ) )
		return *get.cancel ? "cancelled" : "it couldn't be read back";
	if ( size != u.size )
		return "it isn't the size it should be";
	if ( hash != u.hash )
		return "it isn't the file it should be (its hash is another)";
	if ( !AssetGet_Signed( hash, u.signature ) )
		return "it isn't signed by RPMod";
	return "";
}

}

bool AssetGet_LauncherOnly( const assetUpdate_t &u ) {
	// the client's pk3 is unpacked into rpmod. The Launcher's own holds the Launcher, a zip a whole program
	return u.extract && ( Lower( u.dir ) != "rpmod" || Lower( u.name ) == "rpmod-launcher.pk3" );
}

bool AssetGet_Later( const assetUpdate_t &u ) {
	return u.have || u.extract || u.together;
}

void AssetGet_Do( assetUpdate_t &u, const assetGet_t &get ) {
	const native_t root = Native( *get.gameData );
	std::string dirName, name;

	const bool later = AssetGet_Later( u );

	u.installed = u.staged = false;
	u.part.clear();
	u.why.clear();
	if ( AssetGet_LauncherOnly( u ) )
		u.why = "only the RPMod Launcher can put it in place";
	else if ( !AssetGet_Place( u, dirName, name, u.why ) )
		;
	else if ( u.size <= 0 )
		u.why = "the service didn't say how big it is";
	else if ( u.hash.size() != 40 || u.signature.empty() )
		u.why = "it isn't signed by RPMod";
	if ( !u.why.empty() )
		return;

	const native_t dir = Under( root, Spelled( root, dirName ) );
	const native_t staging = Under( Under( root, Spelled( root, "rpmod" ) ), ASSETS_STAGING );

	MakeDir( Under( root, Spelled( root, "rpmod" ) ) );
	if ( !MakeDir( dir ) || !MakeDir( staging ) ) {
		u.why = "the game can't write in GameData";
		return;
	}
	HideDir( staging );
	// a folder that's a link to somewhere else isn't written to
	if ( !Inside( dir, root ) || !Inside( staging, root ) ) {
		u.why = "its folder is a link to a place outside GameData";
		return;
	}
	const native_t to = Under( dir, Spelled( dir, name ) );
	if ( !later && Exists( to ) ) {
		u.why = "there's one there already: check again";
		return;
	}
	// what a crash left
	const std::vector<std::string> left = List( staging );
	for ( size_t i = 0; i < left.size(); i++ ) {
		if ( left[i].size() > 5 && !left[i].compare( left[i].size() - 5, 5, ".part" ) && AgeSecs( Under( staging, left[i] ) ) > GET_STALE_SECS )
			Remove( Under( staging, left[i] ) );
	}
	const int64_t room = Free( staging );
	if ( room >= 0 && ( room < GET_SPARE || room - GET_SPARE < u.size ) ) {
		u.why = "there isn't enough room on the disk";
		return;
	}

	// another game downloading the same has its own
	const std::string partName = u.hash + "." + std::to_string( Self() ) + ".part";
	const native_t part = Under( staging, partName );
	u.why = Fetch( u, get, part );
	if ( u.why.empty() && *get.cancel )
		u.why = "cancelled";
	if ( u.why.empty() && later ) {
		u.part = partName;		// AssetPending_Stage's from here
		return;
	}
	if ( u.why.empty() && !Move( part, to ) )
		u.why = Exists( to ) ? "there's one there already: check again" : "it couldn't be put in its folder";
	if ( !u.why.empty() ) {
		Remove( part );
		return;
	}
	u.installed = true;
	u.installedAs = name;
}
