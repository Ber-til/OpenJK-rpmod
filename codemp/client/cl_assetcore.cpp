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

// cl_assetcore.cpp -- the asset updater's work, away from the game: see cl_assetcore.h
//
// A check finds every pk3 and zip under GameData but the game's own assets0-9.pk3, as the RPMod
// Launcher does, hashes those that changed since the last time, and asks RPMod's updater service what's new.
// The hashes are kept in a file, saved as it goes: a check stopped halfway isn't lost.

#include "cl_assetcore.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <share.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#define ASSETS_SERVICE		"https://rpmod.jediholo.net/ws/UpdaterService/json/v/051/invoke"
#define ASSETS_MAX_ANSWER	( 8 * 1024 * 1024 )
#define ASSETS_MAX_FILES	20000
#define ASSETS_MAX_SIZE		( (int64_t)1 << 40 )	// bigger than this isn't a size
#define ASSETS_MAX_DEPTH	8			// folders in folders
#define ASSETS_CHUNK		( 1024 * 1024 )
#define ASSETS_SAVE_SECS	5			// the hashes saved this often as it goes
#define ASSETS_CACHE_HEAD	"openjk-rpmod asset hashes 1"

/*
===============================================================================

SHA-1 (FIPS 180-4). The service's hashes and signatures are of this, so it's what they're checked with

===============================================================================
*/

static inline uint32_t Rol( uint32_t v, int n ) {
	return ( v << n ) | ( v >> ( 32 - n ) );
}

AssetSha1::AssetSha1() : used( 0 ), total( 0 ) {
	h[0] = 0x67452301;
	h[1] = 0xefcdab89;
	h[2] = 0x98badcfe;
	h[3] = 0x10325476;
	h[4] = 0xc3d2e1f0;
}

void AssetSha1::Block( const uint8_t *p ) {
	uint32_t w[80];
	uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];

	for ( int i = 0; i < 16; i++ )
		w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
	for ( int i = 16; i < 80; i++ )
		w[i] = Rol( w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1 );
	for ( int i = 0; i < 80; i++ ) {
		uint32_t f, k;

		if ( i < 20 ) {
			f = ( b & c ) | ( ~b & d );
			k = 0x5a827999;
		} else if ( i < 40 ) {
			f = b ^ c ^ d;
			k = 0x6ed9eba1;
		} else if ( i < 60 ) {
			f = ( b & c ) | ( b & d ) | ( c & d );
			k = 0x8f1bbcdc;
		} else {
			f = b ^ c ^ d;
			k = 0xca62c1d6;
		}
		const uint32_t t = Rol( a, 5 ) + f + e + k + w[i];
		e = d;
		d = c;
		c = Rol( b, 30 );
		b = a;
		a = t;
	}
	h[0] += a;
	h[1] += b;
	h[2] += c;
	h[3] += d;
	h[4] += e;
}

void AssetSha1::Add( const void *data, size_t len ) {
	const uint8_t *p = (const uint8_t *)data;

	total += len;
	if ( used ) {
		const size_t n = std::min( len, sizeof( buf ) - used );

		memcpy( buf + used, p, n );
		used += n;
		p += n;
		len -= n;
		if ( used < sizeof( buf ) )
			return;
		Block( buf );
		used = 0;
	}
	for ( ; len >= sizeof( buf ); p += sizeof( buf ), len -= sizeof( buf ) )
		Block( p );
	if ( len )
		memcpy( buf, p, len );
	used = len;
}

std::string AssetSha1::Hex() {
	static const char digits[] = "0123456789abcdef";
	const uint64_t bits = total * 8;
	const uint8_t one = 0x80, zero = 0;
	uint8_t len[8];
	std::string out;

	Add( &one, 1 );
	while ( used != 56 )
		Add( &zero, 1 );
	for ( int i = 0; i < 8; i++ )
		len[i] = (uint8_t)( bits >> ( 56 - i * 8 ) );
	Add( len, 8 );
	for ( int i = 0; i < 5; i++ ) {
		for ( int s = 28; s >= 0; s -= 4 )
			out += digits[( h[i] >> s ) & 15];
	}
	return out;
}

/*
===============================================================================

JSON

===============================================================================
*/

const AssetJson *AssetJson::Get( const char *name ) const {
	if ( type == JOBJECT ) {
		for ( size_t i = 0; i < fields.size(); i++ ) {
			if ( fields[i].first == name )
				return &fields[i].second;
		}
	}
	return NULL;
}

std::string AssetJson::Str( const char *name ) const {
	const AssetJson *v = Get( name );

	return v && ( v->type == JSTRING || v->type == JNUMBER ) ? v->text : std::string();
}

bool AssetJson::Bool( const char *name ) const {
	const AssetJson *v = Get( name );

	if ( !v )
		return false;
	return v->type == JBOOL ? v->flag : ( v->text == "1" || v->text == "true" );
}

int64_t AssetJson::Int( const char *name ) const {
	const std::string s = Str( name );
	int64_t n = 0;

	if ( s.empty() || s.size() > 18 )
		return -1;
	for ( size_t i = 0; i < s.size(); i++ ) {
		if ( s[i] < '0' || s[i] > '9' )
			return -1;
		n = n * 10 + ( s[i] - '0' );
	}
	return n;
}

namespace {

class JsonReader {
public:
	JsonReader( const std::string &text ) : p( text.data() ), start( p ), end( p + text.size() ), nodes( 0 ) {}

	bool Document( AssetJson &out ) {
		if ( !Value( out, 0 ) )
			return false;
		Space();
		return p == end;
	}
	size_t Where() const { return (size_t)( p - start ); }

private:
	enum { MAX_DEPTH = 32, MAX_NODES = 500000 };

	const char	*p, *start, *end;
	int			nodes;

	void Space() {
		while ( p < end && ( *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' ) )
			p++;
	}

	bool Word( const char *word ) {
		const size_t n = strlen( word );

		if ( (size_t)( end - p ) < n || memcmp( p, word, n ) )
			return false;
		p += n;
		return true;
	}

	bool Digits() {
		const char *from = p;

		while ( p < end && *p >= '0' && *p <= '9' )
			p++;
		return p > from;
	}

	bool Number( AssetJson &out ) {
		const char *from = p;

		if ( p < end && *p == '-' )
			p++;
		if ( p < end && *p == '0' )
			p++;
		else if ( !Digits() )
			return false;
		if ( p < end && *p == '.' ) {
			p++;
			if ( !Digits() )
				return false;
		}
		if ( p < end && ( *p == 'e' || *p == 'E' ) ) {
			p++;
			if ( p < end && ( *p == '+' || *p == '-' ) )
				p++;
			if ( !Digits() )
				return false;
		}
		out.type = AssetJson::JNUMBER;
		out.text.assign( from, p );
		return true;
	}

	bool Hex4( uint32_t &v ) {
		v = 0;
		if ( end - p < 4 )
			return false;
		for ( int i = 0; i < 4; i++, p++ ) {
			const char c = *p;

			v <<= 4;
			if ( c >= '0' && c <= '9' )
				v |= c - '0';
			else if ( c >= 'a' && c <= 'f' )
				v |= c - 'a' + 10;
			else if ( c >= 'A' && c <= 'F' )
				v |= c - 'A' + 10;
			else
				return false;
		}
		return true;
	}

	static void Utf8( std::string &s, uint32_t c ) {
		if ( c < 0x80 ) {
			s += (char)c;
		} else if ( c < 0x800 ) {
			s += (char)( 0xc0 | c >> 6 );
			s += (char)( 0x80 | ( c & 63 ) );
		} else if ( c < 0x10000 ) {
			s += (char)( 0xe0 | c >> 12 );
			s += (char)( 0x80 | ( c >> 6 & 63 ) );
			s += (char)( 0x80 | ( c & 63 ) );
		} else {
			s += (char)( 0xf0 | c >> 18 );
			s += (char)( 0x80 | ( c >> 12 & 63 ) );
			s += (char)( 0x80 | ( c >> 6 & 63 ) );
			s += (char)( 0x80 | ( c & 63 ) );
		}
	}

	bool String( std::string &out ) {
		if ( p >= end || *p != '"' )
			return false;
		for ( p++; p < end; ) {
			const char c = *p++;

			if ( c == '"' )
				return true;
			if ( (unsigned char)c < 0x20 )
				return false;
			if ( c != '\\' ) {
				out += c;
				continue;
			}
			if ( p >= end )
				return false;
			switch ( *p++ ) {
			case '"':	out += '"'; break;
			case '\\':	out += '\\'; break;
			case '/':	out += '/'; break;
			case 'b':	out += '\b'; break;
			case 'f':	out += '\f'; break;
			case 'n':	out += '\n'; break;
			case 'r':	out += '\r'; break;
			case 't':	out += '\t'; break;
			case 'u': {
				uint32_t a, b;

				if ( !Hex4( a ) )
					return false;
				if ( a >= 0xd800 && a < 0xdc00 ) {
					if ( !Word( "\\u" ) || !Hex4( b ) || b < 0xdc00 || b > 0xdfff )
						return false;
					a = 0x10000 + ( ( a - 0xd800 ) << 10 ) + ( b - 0xdc00 );
				} else if ( a >= 0xdc00 && a <= 0xdfff ) {
					return false;
				}
				if ( !a )
					return false;		// a 0 would end the text early for whoever reads it as C does
				Utf8( out, a );
				break;
			}
			default:
				return false;
			}
		}
		return false;
	}

	bool Value( AssetJson &out, int depth ) {
		if ( depth > MAX_DEPTH || ++nodes > MAX_NODES )
			return false;
		Space();
		if ( p >= end )
			return false;
		switch ( *p ) {
		case '{':
			out.type = AssetJson::JOBJECT;
			p++;
			Space();
			if ( p < end && *p == '}' ) {
				p++;
				return true;
			}
			while ( 1 ) {
				out.fields.push_back( std::pair<std::string, AssetJson>() );
				Space();
				if ( !String( out.fields.back().first ) )
					return false;
				Space();
				if ( p >= end || *p++ != ':' || !Value( out.fields.back().second, depth + 1 ) )
					return false;
				Space();
				if ( p >= end )
					return false;
				if ( *p == '}' ) {
					p++;
					return true;
				}
				if ( *p++ != ',' )
					return false;
			}
		case '[':
			out.type = AssetJson::JARRAY;
			p++;
			Space();
			if ( p < end && *p == ']' ) {
				p++;
				return true;
			}
			while ( 1 ) {
				out.items.push_back( AssetJson() );
				if ( !Value( out.items.back(), depth + 1 ) )
					return false;
				Space();
				if ( p >= end )
					return false;
				if ( *p == ']' ) {
					p++;
					return true;
				}
				if ( *p++ != ',' )
					return false;
			}
		case '"':
			out.type = AssetJson::JSTRING;
			return String( out.text );
		case 't':
			out.type = AssetJson::JBOOL;
			out.flag = true;
			return Word( "true" );
		case 'f':
			out.type = AssetJson::JBOOL;
			return Word( "false" );
		case 'n':
			return Word( "null" );
		default:
			return Number( out );
		}
	}
};

}

bool AssetJson_Parse( const std::string &text, AssetJson &out, std::string &error ) {
	JsonReader reader( text );

	out = AssetJson();
	if ( reader.Document( out ) )
		return true;
	error = "not JSON at byte " + std::to_string( (unsigned long long)reader.Where() );
	out = AssetJson();
	return false;
}

std::string AssetJson_Quote( const std::string &text ) {
	std::string out = "\"";

	for ( size_t i = 0; i < text.size(); i++ ) {
		const unsigned char c = (unsigned char)text[i];

		if ( c == '"' || c == '\\' ) {
			out += '\\';
			out += (char)c;
		} else if ( c < 0x20 ) {
			char hex[8];

			snprintf( hex, sizeof( hex ), "\\u%04x", c );
			out += hex;
		} else {
			out += (char)c;
		}
	}
	return out + "\"";
}

/*
===============================================================================

FILES

===============================================================================
*/

namespace {

struct localFile_t {
	std::string	path;		// under GameData, with /, UTF-8
	int64_t		size;
	int64_t		mtime;
	std::string	hash;
};

std::string Lower( std::string s ) {
	for ( size_t i = 0; i < s.size(); i++ ) {
		if ( s[i] >= 'A' && s[i] <= 'Z' )
			s[i] += 'a' - 'A';
	}
	return s;
}

bool EndsWith( const std::string &s, const char *end ) {
	const size_t n = strlen( end );

	return s.size() >= n && !s.compare( s.size() - n, n, end );
}

// the files the service is told of: every pk3 and zip but the game's own
bool Wanted( const std::string &name ) {
	const std::string s = Lower( name );

	if ( s.size() == 11 && !s.compare( 0, 6, "assets" ) && s[6] >= '0' && s[6] <= '9' && EndsWith( s, ".pk3" ) )
		return false;
	return EndsWith( s, ".pk3" ) || EndsWith( s, ".zip" );
}

#if defined(_WIN32)

typedef std::wstring native_t;

native_t Wide( const std::string &s, UINT page ) {
	const int n = MultiByteToWideChar( page, 0, s.data(), (int)s.size(), NULL, 0 );
	native_t out( n > 0 ? n : 0, L'\0' );

	if ( n > 0 )
		MultiByteToWideChar( page, 0, s.data(), (int)s.size(), &out[0], n );
	return out;
}

native_t Native( const std::string &engine ) { return Wide( engine, CP_ACP ); }
native_t Under( const native_t &root, const std::string &path ) { return path.empty() ? root : root + L"\\" + Wide( path, CP_UTF8 ); }

// false for a name that has no UTF-8
bool Narrow( const wchar_t *s, std::string &out ) {
	const int n = WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, NULL, 0, NULL, NULL );

	if ( n <= 1 )
		return false;
	out.resize( n );
	WideCharToMultiByte( CP_UTF8, WC_ERR_INVALID_CHARS, s, -1, &out[0], n, NULL, NULL );
	out.resize( n - 1 );
	return true;
}

// pk3s the game has open can be read, and it can open them while they're read here
FILE *Open( const native_t &path, const char *mode ) {
	return _wfsopen( path.c_str(), mode[0] == 'r' ? L"rb" : L"wb", mode[0] == 'r' ? _SH_DENYNO : _SH_DENYWR );
}

bool Replace( const native_t &from, const native_t &to ) {
	return MoveFileExW( from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING ) != 0;
}

void Remove( const native_t &path ) { DeleteFileW( path.c_str() ); }
native_t Temp( const native_t &path ) { return path + L"." + std::to_wstring( (unsigned long long)GetCurrentProcessId() ) + L".tmp"; }

int64_t Join64( DWORD high, DWORD low ) { return (int64_t)( (uint64_t)high << 32 | low ); }

bool Stat( const native_t &path, int64_t &size, int64_t &mtime ) {
	WIN32_FILE_ATTRIBUTE_DATA d;

	if ( !GetFileAttributesExW( path.c_str(), GetFileExInfoStandard, &d ) )
		return false;
	size = Join64( d.nFileSizeHigh, d.nFileSizeLow );
	mtime = Join64( d.ftLastWriteTime.dwHighDateTime, d.ftLastWriteTime.dwLowDateTime );
	return true;
}

// a folder that's a link: true the first time its target's come to, so links in a circle end
bool FirstVisit( const native_t &dir, std::set<std::string> &seen ) {
	BY_HANDLE_FILE_INFORMATION info;
	HANDLE h = CreateFileW( dir.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS, NULL );
	bool ok;

	if ( h == INVALID_HANDLE_VALUE )
		return false;
	ok = GetFileInformationByHandle( h, &info ) != 0;
	CloseHandle( h );
	return ok && seen.insert( std::to_string( (unsigned long long)info.dwVolumeSerialNumber ) + ":"
		+ std::to_string( (unsigned long long)Join64( info.nFileIndexHigh, info.nFileIndexLow ) ) ).second;
}

void Walk( const native_t &root, const std::string &dir, int depth, std::set<std::string> &seen, std::vector<localFile_t> &out,
	const std::atomic<bool> &cancel ) {
	WIN32_FIND_DATAW d;
	HANDLE h = FindFirstFileW( ( Under( root, dir ) + L"\\*" ).c_str(), &d );

	if ( h == INVALID_HANDLE_VALUE )
		return;
	do {
		std::string name;

		if ( !wcscmp( d.cFileName, L"." ) || !wcscmp( d.cFileName, L".." ) || !Narrow( d.cFileName, name ) )
			continue;
		const std::string path = dir.empty() ? name : dir + "/" + name;

		if ( d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) {
			if ( depth < ASSETS_MAX_DEPTH
				&& ( !( d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ) || FirstVisit( Under( root, path ), seen ) ) )
				Walk( root, path, depth + 1, seen, out, cancel );
		} else if ( Wanted( name ) ) {
			localFile_t f;

			f.path = path;
			// asked of the file, not the folder's list: that one is out of date for a link
			if ( Stat( Under( root, path ), f.size, f.mtime ) )
				out.push_back( f );
		}
	} while ( !cancel && out.size() < ASSETS_MAX_FILES && FindNextFileW( h, &d ) );
	FindClose( h );
}

void CalmThread( void ) { SetThreadPriority( GetCurrentThread(), THREAD_PRIORITY_LOWEST ); }

#else

typedef std::string native_t;

native_t Native( const std::string &engine ) { return engine; }
native_t Under( const native_t &root, const std::string &path ) { return path.empty() ? root : root + "/" + path; }
FILE *Open( const native_t &path, const char *mode ) { return fopen( path.c_str(), mode ); }
bool Replace( const native_t &from, const native_t &to ) { return rename( from.c_str(), to.c_str() ) == 0; }
void Remove( const native_t &path ) { unlink( path.c_str() ); }
native_t Temp( const native_t &path ) { return path + "." + std::to_string( (long long)getpid() ) + ".tmp"; }

bool Stat( const native_t &path, int64_t &size, int64_t &mtime ) {
	struct stat st;

	if ( stat( path.c_str(), &st ) || !S_ISREG( st.st_mode ) )
		return false;
	size = (int64_t)st.st_size;
	mtime = (int64_t)st.st_mtime;
	return true;
}

bool ValidUtf8( const std::string &s ) {
	for ( size_t i = 0; i < s.size(); ) {
		const unsigned char c = (unsigned char)s[i++];
		int more = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : c >= 0xe0 && c < 0xf0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : -1;

		if ( more < 0 )
			return false;
		for ( ; more; more--, i++ ) {
			if ( i >= s.size() || ( (unsigned char)s[i] & 0xc0 ) != 0x80 )
				return false;
		}
	}
	return true;
}

void Walk( const native_t &root, const std::string &dir, int depth, std::set<std::string> &seen, std::vector<localFile_t> &out,
	const std::atomic<bool> &cancel ) {
	struct stat st;
	DIR *d;
	const native_t here = Under( root, dir );

	// each folder once, so links in a circle end
	if ( stat( here.c_str(), &st )
		|| !seen.insert( std::to_string( (unsigned long long)st.st_dev ) + ":" + std::to_string( (unsigned long long)st.st_ino ) ).second )
		return;
	if ( !( d = opendir( here.c_str() ) ) )
		return;
	while ( struct dirent *e = readdir( d ) ) {
		const std::string name = e->d_name;

		if ( cancel || out.size() >= ASSETS_MAX_FILES )
			break;
		if ( name == "." || name == ".." || !ValidUtf8( name ) )
			continue;
		const std::string path = dir.empty() ? name : dir + "/" + name;

		if ( stat( Under( root, path ).c_str(), &st ) )
			continue;
		if ( S_ISDIR( st.st_mode ) ) {
			if ( depth < ASSETS_MAX_DEPTH )
				Walk( root, path, depth + 1, seen, out, cancel );
		} else if ( S_ISREG( st.st_mode ) && Wanted( name ) ) {
			localFile_t f;

			f.path = path;
			f.size = (int64_t)st.st_size;
			f.mtime = (int64_t)st.st_mtime;
			out.push_back( f );
		}
	}
	closedir( d );
}

void CalmThread( void ) {}

#endif

bool ByPath( const localFile_t &a, const localFile_t &b ) { return a.path < b.path; }

/*
===============================================================================

THE HASHES KEPT: a line each, size, time, hash and path, tabs between

===============================================================================
*/

struct known_t {
	int64_t		size, mtime;
	std::string	hash;
};
typedef std::map<std::string, known_t> cache_t;

bool IsHash( const std::string &s ) {
	return s.size() == 40 && s.find_first_not_of( "0123456789abcdef" ) == std::string::npos;
}

void LoadCache( const native_t &file, const std::string &root, cache_t &cache ) {
	FILE *f = Open( file, "rb" );
	std::string text;
	char buf[4096];
	size_t n;

	if ( !f )
		return;
	while ( ( n = fread( buf, 1, sizeof( buf ), f ) ) > 0 && text.size() < ASSETS_MAX_ANSWER )
		text.append( buf, n );
	fclose( f );

	// one of another GameData, or of another version, isn't used
	const std::string head = std::string( ASSETS_CACHE_HEAD ) + "\t" + root + "\n";
	if ( text.compare( 0, head.size(), head ) )
		return;
	for ( size_t at = head.size(); at < text.size(); ) {
		size_t end = text.find( '\n', at );

		if ( end == std::string::npos )
			break;		// cut short: not to be trusted
		const std::string line = text.substr( at, end - at );
		const size_t a = line.find( '\t' ), b = a == std::string::npos ? a : line.find( '\t', a + 1 ),
			c = b == std::string::npos ? b : line.find( '\t', b + 1 );

		at = end + 1;
		if ( c == std::string::npos )
			continue;
		known_t k;
		long long size, mtime;

		if ( sscanf( line.c_str(), "%lld\t%lld", &size, &mtime ) != 2 )
			continue;
		k.size = size;
		k.mtime = mtime;
		k.hash = line.substr( b + 1, c - b - 1 );
		if ( IsHash( k.hash ) )
			cache[line.substr( c + 1 )] = k;
	}
}

// written beside it first, then put in its place: never half a file
void SaveCache( const native_t &file, const std::string &root, const cache_t &cache ) {
	const native_t temp = Temp( file );
	FILE *f = Open( temp, "wb" );
	bool ok;

	if ( !f )
		return;
	ok = fprintf( f, "%s\t%s\n", ASSETS_CACHE_HEAD, root.c_str() ) > 0;
	for ( cache_t::const_iterator it = cache.begin(); it != cache.end() && ok; ++it ) {
		if ( it->first.find_first_of( "\t\n" ) == std::string::npos )
			ok = fprintf( f, "%lld\t%lld\t%s\t%s\n", (long long)it->second.size, (long long)it->second.mtime, it->second.hash.c_str(), it->first.c_str() ) > 0;
	}
	ok = fclose( f ) == 0 && ok;
	if ( !ok || !Replace( temp, file ) )
		Remove( temp );
}

bool Collect( void *user, const char *data, size_t len ) {
	( (std::string *)user )->append( data, len );
	return true;
}

}

std::string Asset_ShowText( const std::string &text, size_t max ) {
	std::string out;

	for ( size_t i = 0; i < text.size() && out.size() < max; i++ ) {
		const unsigned char c = (unsigned char)text[i];

		if ( c == '^' || c == '%' ) {
			// a colour's number goes with it
			if ( c == '^' && i + 1 < text.size() && text[i + 1] >= '0' && text[i + 1] <= '9' )
				i++;
			continue;
		}
		if ( c >= 0x20 && c < 0x7f )
			out += (char)c;
		else if ( c < 0x80 || ( c & 0xc0 ) != 0x80 )
			out += '?';		// one for each letter the fonts haven't got
	}
	return out;
}

/*
===============================================================================

THE JOB

===============================================================================
*/

struct assetJob_t {
	assetSettings_t				set;
	std::thread					thread;
	std::atomic<bool>			cancel, finished;
	std::mutex					lock;		// around status
	assetStatus_t				status;
	std::vector<assetUpdate_t>	updates;	// the thread's until it's finished
	bool						download;	// updates are to be downloaded, not looked for

	assetJob_t() : cancel( false ), finished( false ), download( false ) {}

	void State( assetState_t state, const std::string &error = std::string() ) {
		std::lock_guard<std::mutex> hold( lock );

		status.state = state;
		status.error = error;
	}

	bool HashFile( const native_t &path, std::vector<char> &buf, std::string &hash ) {
		FILE *f = Open( path, "rb" );
		AssetSha1 sha;
		bool ok;

		if ( !f )
			return false;
		setvbuf( f, NULL, _IONBF, 0 );
		while ( !cancel ) {
			const size_t n = fread( &buf[0], 1, buf.size(), f );

			if ( !n )
				break;
			sha.Add( &buf[0], n );
			std::lock_guard<std::mutex> hold( lock );
			status.bytesDone += n;
		}
		ok = !ferror( f ) && !cancel;
		fclose( f );
		if ( ok )
			hash = sha.Hex();
		return ok;
	}

	// every file with its hash; false when stopped
	bool Scan( std::vector<localFile_t> &files ) {
		const native_t root = Native( set.gameData ), cacheFile = Native( set.cacheFile );
		std::set<std::string> seen;
		std::vector<localFile_t> found;
		std::vector<char> buf( ASSETS_CHUNK );
		cache_t old, now;
		std::chrono::steady_clock::time_point saved = std::chrono::steady_clock::now();
		bool changed = false;

		Walk( root, "", 0, seen, found, cancel );
		if ( cancel )
			return false;
		std::sort( found.begin(), found.end(), ByPath );
		LoadCache( cacheFile, set.gameData, old );
		now = old;
		{
			std::lock_guard<std::mutex> hold( lock );

			status.files = (int)found.size();
			for ( size_t i = 0; i < found.size(); i++ ) {
				const cache_t::const_iterator k = old.find( found[i].path );

				if ( k != old.end() && k->second.size == found[i].size && k->second.mtime == found[i].mtime )
					found[i].hash = k->second.hash;
				else
					status.bytes += found[i].size;
			}
		}
		for ( size_t i = 0; i < found.size(); i++ ) {
			localFile_t &f = found[i];

			if ( f.hash.empty() ) {
				int64_t size, mtime;

				// one written to as it was read isn't kept: its hash is of neither
				if ( HashFile( Under( root, f.path ), buf, f.hash ) && Stat( Under( root, f.path ), size, mtime ) && size == f.size && mtime == f.mtime ) {
					known_t k;

					k.size = f.size;
					k.mtime = f.mtime;
					k.hash = f.hash;
					now[f.path] = k;
					changed = true;
				} else {
					f.hash.clear();
				}
				if ( changed && ( cancel || std::chrono::steady_clock::now() - saved > std::chrono::seconds( ASSETS_SAVE_SECS ) ) ) {
					SaveCache( cacheFile, set.gameData, now );
					saved = std::chrono::steady_clock::now();
				}
			}
			if ( cancel )
				return false;
			if ( !f.hash.empty() )
				files.push_back( f );
			std::lock_guard<std::mutex> hold( lock );
			status.filesDone++;
			if ( f.hash.empty() )
				status.unreadable++;
		}
		// the whole of it's known now: files gone since are left out
		cache_t kept;
		for ( size_t i = 0; i < files.size(); i++ )
			kept[files[i].path] = now[files[i].path];
		if ( changed || kept.size() != old.size() )
			SaveCache( cacheFile, set.gameData, kept );
		return true;
	}

	std::string Request( const std::vector<localFile_t> &files ) const {
		std::string s = "{\"clientAssets\":[";

		for ( size_t i = 0; i < files.size(); i++ ) {
			const std::string &path = files[i].path;
			const size_t slash = path.rfind( '/' );
			const std::string dir = slash == std::string::npos ? "" : path.substr( 0, slash );

			s += std::string( i ? "," : "" ) + "{\"fileDir\":" + AssetJson_Quote( dir )
				+ ",\"fileName\":" + AssetJson_Quote( slash == std::string::npos ? path : path.substr( slash + 1 ) )
				+ ",\"filePath\":" + AssetJson_Quote( path )
				+ ",\"fileSize\":" + std::to_string( (long long)files[i].size )
				+ ",\"fileHash\":\"" + files[i].hash + "\"}";
		}
		s += std::string( "],\"updaterOptions\":{\"includeUnofficialUpdates\":" ) + ( set.unofficial ? "true" : "false" )
			+ ",\"includeCommunityUpdates\":" + ( set.communities.empty() ? "false" : "true" ) + ",\"communityNames\":[";
		for ( size_t i = 0; i < set.communities.size(); i++ )
			s += ( i ? "," : "" ) + AssetJson_Quote( set.communities[i] );
#if defined(_WIN32)
		s += "],\"platform\":\"Windows\"}}";
#elif defined(__APPLE__)
		s += "],\"platform\":\"Mac\"}}";
#else
		s += "],\"platform\":\"Linux\"}}";
#endif
		return s;
	}

	// false when it failed, error then says why
	bool Ask( const std::vector<localFile_t> &files, std::string &error ) {
		const std::string body = Request( files );
		std::string answer;
		assetRequest_t req;
		AssetJson json;
		std::set<std::string> have;

#if defined(ASSETS_TEST_SERVER)
		req.url = ASSETS_TEST_SERVER "/GetGameUpdates";
		req.allowHttp = true;
#else
		req.url = ASSETS_SERVICE "/GetGameUpdates";
#endif
		req.body = &body;
		req.userAgent = set.userAgent;
		req.limit = ASSETS_MAX_ANSWER;
		req.sink = Collect;
		req.user = &answer;
		req.cancel = &cancel;
		if ( !AssetHttp_Do( req ) ) {
			error = req.error;
			return false;
		}
		const bool isJson = AssetJson_Parse( answer, json, error );

		if ( req.status != 200 ) {
			const std::string why = isJson ? Asset_ShowText( json.Str( "message" ), 120 ) : std::string();

			error = "RPMod's updater service answered " + std::to_string( req.status ) + ( why.empty() ? "" : ": " + why );
			return false;
		}
		if ( !isJson || json.type != AssetJson::JARRAY ) {
			error = "RPMod's updater service sent something that isn't a list of updates";
			return false;
		}
		const std::vector<std::string> kept = AssetPending_Hashes( set.gameData );
		for ( size_t i = 0; i < files.size(); i++ )
			have.insert( Lower( files[i].path ) );
		for ( size_t i = 0; i < json.items.size(); i++ ) {
			const AssetJson &item = json.items[i];
			const AssetJson *asset = item.Get( "Asset" );
			assetUpdate_t u;

			if ( !asset || asset->type != AssetJson::JOBJECT )
				continue;
			u.dir = asset->Str( "fileDir" );
			u.name = asset->Str( "fileName" );
			if ( u.name.empty() )
				continue;
			const std::string path = u.dir.empty() ? u.name : u.dir + "/" + u.name;

			u.hash = Lower( asset->Str( "fileHash" ) );
			u.signature = asset->Str( "fileSignature" );
			u.url = asset->Str( "downloadDirectUrl" );
			u.path = asset->Str( "filePath" );
			u.size = asset->Int( "fileSize" );
			if ( u.size > ASSETS_MAX_SIZE )
				u.size = -1;
			u.extract = item.Bool( "extract" );
			u.have = have.count( Lower( path ) ) > 0;
			u.staged = std::find( kept.begin(), kept.end(), u.hash ) != kept.end();
			u.showPath = Asset_ShowText( path, 96 );
			u.showTitle = Asset_ShowText( item.Str( "description" ).empty() ? asset->Str( "displayName" ) : item.Str( "description" ), 96 );
			u.showPriority = Asset_ShowText( item.Str( "priority" ), 16 );
			updates.push_back( u );
		}
		return true;
	}

	static void Progress( void *user, int64_t bytes ) {
		assetJob_t *job = (assetJob_t *)user;
		std::lock_guard<std::mutex> hold( job->lock );

		job->status.bytesDone += bytes;
	}

	static void Verifying( void *user ) {
		( (assetJob_t *)user )->State( ASSETS_VERIFYING );
	}

	// one that fails doesn't stop the others
	void Download() {
		assetGet_t get;

		get.gameData = &set.gameData;
		get.userAgent = &set.userAgent;
		get.cancel = &cancel;
		get.progress = Progress;
		get.verifying = Verifying;
		get.user = this;
		for ( size_t i = 0; i < updates.size() && !cancel; i++ ) {
			int64_t before;
			{
				std::lock_guard<std::mutex> hold( lock );

				status.state = ASSETS_DOWNLOADING;
				status.current = updates[i].showPath;
				before = status.bytesDone;
			}
			AssetGet_Do( updates[i], get );
			if ( !updates[i].part.empty() && !updates[i].together )
				Stage( std::vector<assetUpdate_t *>( 1, &updates[i] ) );
			std::lock_guard<std::mutex> hold( lock );
			status.filesDone++;
			// all of it counted as done, also one that failed halfway
			status.bytesDone = before + std::max( (int64_t)0, updates[i].size );
		}
		// those that go together: every one of them, or none
		std::vector<assetUpdate_t *> group;
		size_t came = 0;
		for ( size_t i = 0; i < updates.size(); i++ ) {
			if ( updates[i].together ) {
				group.push_back( &updates[i] );
				came += updates[i].part.empty() ? 0 : 1;
			}
		}
		if ( came )
			Stage( group );
		State( cancel ? ASSETS_CANCELLED : ASSETS_READY );
	}

	void Stage( const std::vector<assetUpdate_t *> &items ) {
		std::string why;

		State( ASSETS_VERIFYING );
		if ( AssetPending_Stage( set.gameData, items, &cancel, why ) )
			return;
		for ( size_t i = 0; i < items.size(); i++ ) {
			if ( items[i]->why.empty() )
				items[i]->why = why;
		}
	}

	void Run() {
		std::vector<localFile_t> files;
		std::string error;

		CalmThread();
		if ( download ) {
			Download();
			return;
		}
		State( ASSETS_SCANNING );
		if ( Scan( files ) ) {
			State( ASSETS_CHECKING );
			if ( Ask( files, error ) )
				State( ASSETS_READY );
			else
				State( ASSETS_ERROR, error );
		}
		if ( cancel ) {
			updates.clear();
			State( ASSETS_CANCELLED );
		}
	}
};

static void AssetJob_Thread( assetJob_t *job ) {
	// out of memory mustn't take the game down with it
	try {
		job->Run();
	} catch ( const std::exception & ) {
		if ( !job->download )
			job->updates.clear();
		job->State( ASSETS_ERROR, "ran out of memory" );
	}
	job->finished = true;
}

static assetJob_t *AssetJob_Go( assetJob_t *job ) {
	try {
		job->thread = std::thread( AssetJob_Thread, job );
	} catch ( const std::exception & ) {
		delete job;
		return NULL;
	}
	return job;
}

assetJob_t *AssetJob_Start( const assetSettings_t &settings ) {
	assetJob_t *job = new assetJob_t;

	job->set = settings;
	job->status.state = ASSETS_SCANNING;
	return AssetJob_Go( job );
}

assetJob_t *AssetJob_StartDownload( const assetSettings_t &settings, const std::vector<assetUpdate_t> &wanted ) {
	assetJob_t *job = new assetJob_t;

	job->set = settings;
	job->download = true;
	job->updates = wanted;
	job->status.state = ASSETS_DOWNLOADING;
	job->status.files = (int)wanted.size();
	for ( size_t i = 0; i < wanted.size(); i++ )
		job->status.bytes += std::max( (int64_t)0, wanted[i].size );
	return AssetJob_Go( job );
}

void AssetJob_Cancel( assetJob_t *job ) {
	job->cancel = true;
}

assetStatus_t AssetJob_Status( assetJob_t *job ) {
	std::lock_guard<std::mutex> hold( job->lock );

	return job->status;
}

bool AssetJob_Finished( assetJob_t *job ) {
	return job->finished;
}

void AssetJob_End( assetJob_t *job, assetStatus_t &status, std::vector<assetUpdate_t> &updates ) {
	job->thread.join();
	status = job->status;
	updates.swap( job->updates );
	delete job;
}
