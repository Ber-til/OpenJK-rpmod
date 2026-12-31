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

// cl_assetpending.cpp -- assets that take the place of others, put there as the game starts: see cl_assetcore.h
//
// The game keeps its pk3s and RPMod's code open, so what replaces them waits in rpmod/.updates. One set of
// files is one job, named by an id: all of them are put in place, or none.
//
//   <id>.update      what's to be done, written last, so a job is whole or isn't there
//   <id>.<n>.new     its files
//   <id>.<n>.old     what was there, while they're being changed
//   <id>.done        <id>.update renamed: every file is in place, only the .old are left to go
//
// A start cut short anywhere leaves an <id>.update with .old files: they're put back first, then it's all
// done again. Nothing in <id>.update is trusted: names, hashes and RPMod's signatures are checked anew, and
// what's unpacked is compared with the signed pk3 it came from.

#include "cl_assetcore.h"
#include "cl_assetfile.h"

#include <cstdlib>
#include <cstring>
#include <zlib.h>

#define PENDING_HEAD		"openjk-rpmod asset update 1"
#define PENDING_MAX_ITEMS	64
#define PACKAGE_MAX			( 64 * 1024 * 1024 )	// the client's pk3, and what's unpacked from it

using namespace assetfile;

#if defined(ASSETS_TEST_SERVER)
// tests/assets: the game ends at this step, as if the power went
int assetPending_dieAt = 0;
static void Step( void ) {
	static int step;

	if ( ++step == assetPending_dieAt )
		_Exit( 77 );
}
#else
static void Step( void ) {}
#endif

namespace {

struct item_t {
	std::string	dir, name;
	std::string	hash;
	std::string	old;		// the hash of what's there now, "-" for nothing
	std::string	signature;	// "-" for one unpacked from the signed one before it
	int64_t		size;
	bool		unpack;
};

struct job_t {
	std::string			id;
	std::vector<item_t>	items;
};

// rpmod/.updates, or "" when it isn't there or isn't inside GameData
native_t Staging( const native_t &root ) {
	const native_t dir = Under( Under( root, Spelled( root, "rpmod" ) ), ASSETS_STAGING );

	return Exists( dir ) && Inside( dir, root ) ? dir : native_t();
}

native_t FileOf( const native_t &staging, const job_t &job, size_t n, const char *what ) {
	return Under( staging, job.id + "." + std::to_string( (unsigned long long)n ) + what );
}

native_t Target( const native_t &root, const item_t &item ) {
	const native_t dir = Under( root, Spelled( root, item.dir ) );

	return Under( dir, Spelled( dir, item.name ) );
}

bool DoMove( const native_t &from, const native_t &to ) {
	Step();
	return Move( from, to );
}

void DoRemove( const native_t &path ) {
	Step();
	Remove( path );
}

std::string HashOf( const native_t &path, const std::atomic<bool> *cancel = NULL ) {
	std::string hash;
	int64_t size;

	if ( !Exists( path ) )
		return "-";
	return HashFile( path, cancel, size, hash ) ? hash : "?";
}

/*
===============================================================================

THE CLIENT'S PK3, UNPACKED. Only the files RPMod's client is made of, by name: anything else in it and it's
left to the Launcher

===============================================================================
*/

struct unpacked_t {
	std::string	name, data;
};

bool ClientFile( const std::string &name ) {
	static const char *const names[] = { "cgamex86.dll", "uix86.dll", "cgamex86_64.dll", "uix86_64.dll", "cgamei386.so", "uii386.so",
		"cgamex86_64.so", "uix86_64.so", "description.txt", "RPMod-Updater.sh" };

	for ( size_t i = 0; i < sizeof( names ) / sizeof( names[0] ); i++ ) {
		if ( name == names[i] )
			return true;
	}
	return false;
}

uint32_t Num( const std::string &s, size_t at, int bytes ) {
	uint32_t v = 0;

	for ( int i = bytes - 1; i >= 0; i-- )
		v = v << 8 | (uint8_t)s[at + i];
	return v;
}

bool Inflate( const std::string &in, size_t at, size_t len, std::string &out ) {
	z_stream z;
	int result;

	memset( &z, 0, sizeof( z ) );
	if ( inflateInit2( &z, -MAX_WBITS ) != Z_OK )
		return false;
	z.next_in = (Bytef *)( in.data() + at );
	z.avail_in = (uInt)len;
	z.next_out = (Bytef *)&out[0];
	z.avail_out = (uInt)out.size();
	result = inflate( &z, Z_FINISH );
	inflateEnd( &z );
	return result == Z_STREAM_END && z.total_out == out.size();
}

bool Unpack( const native_t &pk3, std::vector<unpacked_t> &out, std::string &why ) {
	std::string zip;
	char buf[65536];
	size_t n;
	FILE *f = Open( pk3, false );

	why = "what's in it isn't what the game can unpack: get it with the RPMod Launcher";
	if ( !f )
		return false;
	while ( ( n = fread( buf, 1, sizeof( buf ), f ) ) > 0 && zip.size() <= PACKAGE_MAX )
		zip.append( buf, n );
	fclose( f );
	if ( zip.size() < 22 || zip.size() > PACKAGE_MAX )
		return false;

	// the list at its end
	size_t end = zip.size() - 22, total = 0;
	while ( Num( zip, end, 4 ) != 0x06054b50 ) {
		if ( !end || zip.size() - end > 66000 )
			return false;
		end--;
	}
	const uint32_t count = Num( zip, end + 10, 2 );
	size_t at = Num( zip, end + 16, 4 );
	if ( !count || count > 32 )
		return false;
	for ( uint32_t i = 0; i < count; i++ ) {
		if ( at > end || end - at < 46 || Num( zip, at, 4 ) != 0x02014b50 )
			return false;
		const uint32_t flags = Num( zip, at + 8, 2 ), method = Num( zip, at + 10, 2 ), crc = Num( zip, at + 16, 4 ), packed = Num( zip, at + 20, 4 ),
			size = Num( zip, at + 24, 4 ), nameLen = Num( zip, at + 28, 2 ), local = Num( zip, at + 42, 4 );
		const size_t next = at + 46 + nameLen + Num( zip, at + 30, 2 ) + Num( zip, at + 32, 2 );
		unpacked_t u;

		if ( next > end )
			return false;
		u.name = zip.substr( at + 46, nameLen );
		at = next;
		for ( size_t k = 0; k < out.size(); k++ ) {
			if ( out[k].name == u.name )
				return false;
		}
		total += size;
		if ( !ClientFile( u.name ) || ( flags & 1 ) || total > PACKAGE_MAX || local > end || end - local < 30 || Num( zip, local, 4 ) != 0x04034b50 )
			return false;
		const size_t data = (size_t)local + 30 + Num( zip, local + 26, 2 ) + Num( zip, local + 28, 2 );
		if ( data > end || end - data < packed )
			return false;
		if ( method == 0 && packed == size ) {
			u.data = zip.substr( data, size );
		} else if ( method == 8 && size ) {
			u.data.resize( size );
			if ( !Inflate( zip, data, packed, u.data ) )
				return false;
		} else {
			return false;
		}
		if ( crc32( crc32( 0, NULL, 0 ), (const Bytef *)u.data.data(), (uInt)u.data.size() ) != crc )
			return false;
		out.push_back( u );
	}
	why.clear();
	return true;
}

std::string Sha( const std::string &data ) {
	AssetSha1 sha;

	sha.Add( data.data(), data.size() );
	return sha.Hex();
}

bool WriteFile( const native_t &path, const std::string &data ) {
	FILE *f = Open( path, true );
	bool ok;

	if ( !f )
		return false;
	ok = fwrite( data.data(), 1, data.size(), f ) == data.size() && Flush( f );
	return fclose( f ) == 0 && ok;
}

/*
===============================================================================

WHAT'S TO BE DONE, written and read: a line of size, unpack, hash, old hash, signature, folder and name for each
file, tabs between

===============================================================================
*/

std::string Text( const job_t &job ) {
	std::string s = PENDING_HEAD "\n";

	for ( size_t i = 0; i < job.items.size(); i++ ) {
		const item_t &it = job.items[i];

		s += std::to_string( (long long)it.size ) + "\t" + ( it.unpack ? "1" : "0" ) + "\t" + it.hash + "\t" + it.old + "\t" + it.signature
			+ "\t" + it.dir + "\t" + it.name + "\n";
	}
	return s + "end\n";
}

bool IsHash( const std::string &s ) {
	return s.size() == 40 && s.find_first_not_of( "0123456789abcdef" ) == std::string::npos;
}

// nothing in it is a path that hasn't been through AssetGet_Place or ClientFile
bool Read( const native_t &path, job_t &job ) {
	std::string text;
	char buf[4096];
	size_t n, at;
	FILE *f = Open( path, false );
	bool unpacking = false;

	if ( !f )
		return false;
	while ( ( n = fread( buf, 1, sizeof( buf ), f ) ) > 0 && text.size() < 256 * 1024 )
		text.append( buf, n );
	fclose( f );
	at = strlen( PENDING_HEAD "\n" );
	if ( text.compare( 0, at, PENDING_HEAD "\n" ) )
		return false;
	while ( 1 ) {
		const size_t end = text.find( '\n', at );
		std::vector<std::string> part( 1 );
		item_t it;

		if ( end == std::string::npos )
			return false;
		for ( size_t i = at; i < end; i++ ) {
			if ( text[i] == '\t' )
				part.push_back( "" );
			else
				part.back() += text[i];
		}
		at = end + 1;
		if ( part.size() == 1 && part[0] == "end" )
			return !job.items.empty();
		if ( part.size() != 7 || job.items.size() >= PENDING_MAX_ITEMS )
			return false;
		it.size = atoll( part[0].c_str() );
		it.unpack = part[1] == "1";
		it.hash = part[2];
		it.old = part[3];
		it.signature = part[4];
		it.dir = part[5];
		it.name = part[6];
		if ( !IsHash( it.hash ) || ( it.old != "-" && !IsHash( it.old ) ) )
			return false;
		if ( it.signature == "-" ) {
			if ( !unpacking || it.unpack || it.dir != "rpmod" || !ClientFile( it.name ) )
				return false;
		} else {
			assetUpdate_t u;
			std::string dir, name, why;

			u.dir = it.dir;
			u.name = it.name;
			if ( it.size <= 0 || !AssetGet_Place( u, dir, name, why ) || dir != it.dir || ( it.unpack && dir != "rpmod" ) )
				return false;
			unpacking = it.unpack;
		}
		job.items.push_back( it );
	}
}

// the ids of the jobs in there, by what's after the id
std::vector<std::string> Ids( const native_t &staging, const std::string &ext ) {
	const std::vector<std::string> files = List( staging );
	std::vector<std::string> out;

	for ( size_t i = 0; i < files.size(); i++ ) {
		if ( files[i].size() == 40 + ext.size() && !files[i].compare( 40, ext.size(), ext ) && IsHash( files[i].substr( 0, 40 ) ) )
			out.push_back( files[i].substr( 0, 40 ) );
	}
	return out;
}

/*
===============================================================================

DOING IT

===============================================================================
*/

std::string Named( const job_t &job ) {
	std::string s;

	for ( size_t i = 0; i < job.items.size(); i++ ) {
		if ( job.items[i].signature != "-" )
			s += ( s.empty() ? "" : ", " ) + job.items[i].dir + "/" + job.items[i].name;
	}
	return s;
}

// what was there put back, after a start cut short or a change that couldn't be finished. changed when one of
// the files is neither what was there nor the new one: someone else's since. false when it couldn't be
bool PutBack( const native_t &root, const native_t &staging, const job_t &job, bool &changed ) {
	bool ok = true;

	for ( size_t i = job.items.size(); i-- > 0; ) {
		const item_t &it = job.items[i];
		const native_t now = Target( root, it ), fresh = FileOf( staging, job, i, ".new" ), old = FileOf( staging, job, i, ".old" );

		if ( Exists( old ) ) {
			if ( Exists( now ) ) {
				if ( HashOf( now ) != it.hash ) {
					changed = true;
					DoRemove( old );
					continue;
				}
				if ( Exists( fresh ) )
					DoRemove( now );
				else if ( !DoMove( now, fresh ) )
					ok = false;
			}
			if ( !DoMove( old, now ) )
				ok = false;
		} else if ( !Exists( fresh ) && it.old == "-" && HashOf( now ) == it.hash ) {
			if ( !DoMove( now, fresh ) )
				ok = false;
		}
	}
	return ok;
}

// given up, once everything's back
void Drop( const native_t &staging, const job_t &job ) {
	for ( size_t i = 0; i < job.items.size(); i++ )
		DoRemove( FileOf( staging, job, i, ".new" ) );
	DoRemove( Under( staging, job.id + ".update" ) );
}

// every file is in place
void Finish( const native_t &staging, const job_t &job ) {
	bool left = false;

	for ( size_t i = 0; i < job.items.size(); i++ ) {
		DoRemove( FileOf( staging, job, i, ".old" ) );
		DoRemove( FileOf( staging, job, i, ".new" ) );
		left = left || Exists( FileOf( staging, job, i, ".old" ) );
	}
	if ( !left )
		DoRemove( Under( staging, job.id + ".done" ) );
}

// whether the files kept are still what RPMod signed; "" when they are
std::string Verify( const native_t &staging, const job_t &job ) {
	std::vector<unpacked_t> inside;

	for ( size_t i = 0; i < job.items.size(); i++ ) {
		const item_t &it = job.items[i];
		const native_t fresh = FileOf( staging, job, i, ".new" );
		std::string hash, why;
		int64_t size = 0;

		if ( !Exists( fresh ) || !HashFile( fresh, NULL, size, hash ) || size != it.size || hash != it.hash )
			return "what was downloaded has changed on the disk";
		if ( it.signature != "-" ) {
			inside.clear();
			if ( !AssetGet_Signed( hash, it.signature ) )
				return "it isn't signed by RPMod";
			if ( it.unpack && !Unpack( fresh, inside, why ) )
				return why;
			// every file in it is one of the job's, the next ones
			if ( it.unpack ) {
				for ( size_t k = 0; k < inside.size(); k++ ) {
					if ( i + 1 + k >= job.items.size() || job.items[i + 1 + k].signature != "-" || job.items[i + 1 + k].name != inside[k].name )
						return "what was downloaded has changed on the disk";
				}
			}
			continue;
		}
		bool found = false;
		for ( size_t k = 0; k < inside.size(); k++ )
			found = found || ( inside[k].name == it.name && Sha( inside[k].data ) == hash );
		if ( !found )
			return "what was downloaded has changed on the disk";
	}
	return "";
}

void Apply( const native_t &root, const native_t &staging, const job_t &job, std::vector<std::string> &said ) {
	const std::string named = Named( job );
	bool changed = false, stuck = false;
	std::vector<bool> already( job.items.size() );
	std::string why;

	if ( !PutBack( root, staging, job, changed ) ) {
		said.push_back( "^3Assets: " + named + " couldn't be put back as it was: a file is in use. It's tried again at the next start" );
		return;
	}
	for ( size_t i = 0; i < job.items.size() && !changed; i++ ) {
		const item_t &it = job.items[i];
		const std::string now = HashOf( Target( root, it ) );

		already[i] = now == it.hash;
		if ( now == "?" )
			stuck = true;
		else if ( now != "-" && now != it.old && !already[i] )
			changed = true;
	}
	if ( stuck ) {
		said.push_back( "^3Assets: " + named + " waits for the next start: a file is in use (another game, or the RPMod Launcher?)" );
		return;
	}
	why = changed ? "it was changed since, by the RPMod Launcher or by hand" : Verify( staging, job );
	for ( size_t i = 0; i < job.items.size() && why.empty(); i++ ) {
		const native_t dir = Under( root, Spelled( root, job.items[i].dir ) );

		MakeDir( dir );
		if ( !Inside( dir, root ) )
			why = "its folder is a link to a place outside GameData";
	}
	if ( !why.empty() ) {
		Drop( staging, job );
		said.push_back( "^3Assets: the update of " + named + " was dropped: " + why + ". update_check looks again" );
		return;
	}

	bool ok = true;
	for ( size_t i = 0; i < job.items.size() && ok; i++ ) {
		const native_t now = Target( root, job.items[i] );

		if ( already[i] )
			continue;
		if ( Exists( now ) )
			ok = DoMove( now, FileOf( staging, job, i, ".old" ) );
		ok = ok && DoMove( FileOf( staging, job, i, ".new" ), now );
	}
	// from here on it's done, whatever happens
	ok = ok && DoMove( Under( staging, job.id + ".update" ), Under( staging, job.id + ".done" ) );
	if ( !ok ) {
		PutBack( root, staging, job, changed );
		said.push_back( "^3Assets: " + named + " waits for the next start: a file is in use (another game, or the RPMod Launcher?)" );
		return;
	}
	Finish( staging, job );
	said.push_back( "Assets: updated " + named );
}

}

void AssetPending_Apply( const std::string &gameData, std::vector<std::string> &said, bool running ) {
	const native_t root = Native( gameData ), staging = Staging( root );
	std::vector<std::string> done, ids;
	void *lock;

	if ( staging.empty() )
		return;
	done = Ids( staging, ".done" );
	ids = Ids( staging, ".update" );
	if ( done.empty() && ids.empty() )
		return;
	lock = Lock( Under( staging, "lock" ) );
	if ( !lock ) {
		said.push_back( "^3Assets: another game is putting updates in place: these wait for the next start" );
		return;
	}
	for ( size_t i = 0; i < done.size(); i++ ) {
		job_t job;

		job.id = done[i];
		if ( Read( Under( staging, job.id + ".done" ), job ) )
			Finish( staging, job );
	}
	for ( size_t i = 0; i < ids.size(); i++ ) {
		job_t job;

		job.id = ids[i];
		if ( Read( Under( staging, job.id + ".update" ), job ) ) {
			bool own = false;

			for ( size_t k = 0; k < job.items.size(); k++ )
				own = own || job.items[k].dir == "rpmod";
			if ( running && own )
				said.push_back( "Assets: RPMod's own files (" + Named( job ) + ") wait until you start the game again" );
			else
				Apply( root, staging, job, said );
		} else
			said.push_back( "^3Assets: rpmod/" ASSETS_STAGING "/" + job.id + ".update can't be read: left as it is" );
	}
	Unlock( lock );
}

std::vector<std::string> AssetPending_Hashes( const std::string &gameData ) {
	const native_t staging = Staging( Native( gameData ) );
	std::vector<std::string> out;

	if ( staging.empty() )
		return out;
	const std::vector<std::string> ids = Ids( staging, ".update" );
	for ( size_t i = 0; i < ids.size(); i++ ) {
		job_t job;

		if ( !Read( Under( staging, ids[i] + ".update" ), job ) )
			continue;
		for ( size_t k = 0; k < job.items.size(); k++ )
			out.push_back( job.items[k].hash );
	}
	return out;
}

/*
===============================================================================

KEEPING IT for then

===============================================================================
*/

namespace {

// what other jobs have for the same files makes way for this one. false when one of them is halfway
bool MakeWay( const native_t &staging, const job_t &job ) {
	const std::vector<std::string> ids = Ids( staging, ".update" );

	for ( size_t i = 0; i < ids.size(); i++ ) {
		job_t other;
		bool same = false, halfway = false;

		other.id = ids[i];
		if ( !Read( Under( staging, other.id + ".update" ), other ) )
			continue;
		for ( size_t a = 0; a < other.items.size(); a++ ) {
			halfway = halfway || Exists( FileOf( staging, other, a, ".old" ) );
			for ( size_t b = 0; b < job.items.size(); b++ )
				same = same || ( Lower( other.items[a].dir ) == Lower( job.items[b].dir ) && Lower( other.items[a].name ) == Lower( job.items[b].name ) );
		}
		if ( !same )
			continue;
		if ( halfway )
			return false;
		// the job itself first: files without one are nobody's
		Remove( Under( staging, other.id + ".update" ) );
		for ( size_t a = 0; a < other.items.size(); a++ )
			Remove( FileOf( staging, other, a, ".new" ) );
	}
	return true;
}

// "" when it's kept
std::string Keep( const native_t &root, const native_t &staging, const std::vector<assetUpdate_t *> &assets, const std::atomic<bool> *cancel, job_t &job ) {
	std::vector<native_t> from;
	std::vector<std::string> data;
	std::string all, why;

	for ( size_t i = 0; i < assets.size(); i++ ) {
		const assetUpdate_t &u = *assets[i];
		std::vector<unpacked_t> inside;
		item_t it;

		if ( u.part.empty() )
			return u.why.empty() ? "cancelled" : "it goes together with " + u.showPath + ", which couldn't be downloaded";
		if ( !AssetGet_Place( u, it.dir, it.name, why ) )
			return why;
		it.hash = u.hash;
		it.signature = u.signature;
		it.size = u.size;
		it.unpack = u.extract;
		it.old = HashOf( Target( root, it ), cancel );
		job.items.push_back( it );
		from.push_back( Under( staging, u.part ) );
		data.push_back( "" );
		if ( u.extract && !Unpack( from.back(), inside, why ) )
			return why;
		for ( size_t k = 0; k < inside.size(); k++ ) {
			it.name = inside[k].name;
			it.hash = Sha( inside[k].data );
			it.signature = "-";
			it.size = (int64_t)inside[k].data.size();
			it.unpack = false;
			it.old = HashOf( Target( root, it ), cancel );
			job.items.push_back( it );
			from.push_back( native_t() );
			data.push_back( inside[k].data );
		}
	}
	for ( size_t i = 0; i < job.items.size(); i++ ) {
		all += job.items[i].hash;
		if ( job.items[i].old == "?" )
			return cancel && *cancel ? "cancelled" : "what's there now couldn't be read";
	}
	if ( job.items.size() > PENDING_MAX_ITEMS )
		return "there are too many files in it";
	job.id = Sha( all );
	if ( !MakeWay( staging, job ) )
		return "an update of it is halfway: restart the game first";

	for ( size_t i = 0; i < job.items.size(); i++ ) {
		const native_t to = FileOf( staging, job, i, ".new" );

		Remove( to );
		if ( from[i].empty() ? !WriteFile( to, data[i] ) : !Move( from[i], to ) )
			return "it couldn't be written to the disk";
		if ( from[i].empty() )
			Executable( to );
	}
	const native_t temp = Under( staging, job.id + ".tmp" );
	Remove( temp );
	if ( !WriteFile( temp, Text( job ) ) || !Move( temp, Under( staging, job.id + ".update" ) ) ) {
		Remove( temp );
		return "it couldn't be written to the disk";
	}
	return "";
}

}

bool AssetPending_Stage( const std::string &gameData, const std::vector<assetUpdate_t *> &items, const std::atomic<bool> *cancel, std::string &why ) {
	const native_t root = Native( gameData ), staging = Staging( root );
	void *lock = staging.empty() ? NULL : Lock( Under( staging, "lock" ) );
	job_t job;

	if ( lock )
		why = Keep( root, staging, items, cancel, job );
	else
		why = "another game is putting updates in place: try again";
	if ( !why.empty() && lock && !job.id.empty() && !Exists( Under( staging, job.id + ".update" ) ) ) {
		for ( size_t i = 0; i < job.items.size(); i++ )
			Remove( FileOf( staging, job, i, ".new" ) );
	}
	for ( size_t i = 0; i < items.size(); i++ ) {
		if ( !items[i]->part.empty() && !staging.empty() )
			Remove( Under( staging, items[i]->part ) );		// moved already when it's kept
		items[i]->part.clear();
		items[i]->staged = why.empty();
	}
	if ( lock )
		Unlock( lock );
	return why.empty();
}
