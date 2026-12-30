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

// cl_assetfile.cpp -- the few things the asset updater does with files, on Windows and elsewhere. No engine
// calls, see cl_assetcore.h. Every name given here is plain ASCII but GameData itself.

#include "cl_assetcore.h"
#include "cl_assetfile.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#include <share.h>
#else
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

namespace assetfile {

std::string Lower( std::string s ) {
	for ( size_t i = 0; i < s.size(); i++ ) {
		if ( s[i] >= 'A' && s[i] <= 'Z' )
			s[i] += 'a' - 'A';
	}
	return s;
}

#if defined(_WIN32)

native_t Native( const std::string &s ) {
	const int n = MultiByteToWideChar( CP_ACP, 0, s.data(), (int)s.size(), NULL, 0 );
	native_t out( n > 0 ? n : 0, L'\0' );

	if ( n > 0 )
		MultiByteToWideChar( CP_ACP, 0, s.data(), (int)s.size(), &out[0], n );
	return out;
}

native_t Under( const native_t &dir, const std::string &name ) { return dir + L"\\" + Native( name ); }

bool MakeDir( const native_t &path ) { return CreateDirectoryW( path.c_str(), NULL ) || GetLastError() == ERROR_ALREADY_EXISTS; }
void HideDir( const native_t &path ) { SetFileAttributesW( path.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_DIRECTORY ); }
bool Exists( const native_t &path ) { return GetFileAttributesW( path.c_str() ) != INVALID_FILE_ATTRIBUTES; }
void Remove( const native_t &path ) { DeleteFileW( path.c_str() ); }
FILE *Open( const native_t &path, bool write ) { return _wfsopen( path.c_str(), write ? L"wb" : L"rb", write ? _SH_DENYRW : _SH_DENYWR ); }
bool Flush( FILE *f ) { return fflush( f ) == 0 && FlushFileBuffers( (HANDLE)_get_osfhandle( _fileno( f ) ) ) != 0; }
unsigned long long Self( void ) { return GetCurrentProcessId(); }

// where it really is, links followed; "" when it isn't there
native_t Real( const native_t &dir ) {
	HANDLE h = CreateFileW( dir.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL );
	native_t out;

	if ( h == INVALID_HANDLE_VALUE )
		return out;
	const DWORD n = GetFinalPathNameByHandleW( h, NULL, 0, FILE_NAME_NORMALIZED );
	if ( n ) {
		out.resize( n );
		out.resize( GetFinalPathNameByHandleW( h, &out[0], n, FILE_NAME_NORMALIZED ) );
	}
	CloseHandle( h );
	return out;
}

bool Inside( const native_t &dir, const native_t &root ) {
	native_t d = Real( dir ), r = Real( root );

	if ( d.empty() || r.empty() )
		return false;
	if ( r[r.size() - 1] != L'\\' )
		r += L'\\';
	return d.size() > r.size() && CompareStringOrdinal( d.c_str(), (int)r.size(), r.c_str(), (int)r.size(), TRUE ) == CSTR_EQUAL;
}

int64_t Free( const native_t &dir ) {
	ULARGE_INTEGER n;

	return GetDiskFreeSpaceExW( dir.c_str(), &n, NULL, NULL ) ? (int64_t)std::min( n.QuadPart, (ULONGLONG)INT64_MAX ) : -1;
}

// never over one that's there
bool Move( const native_t &from, const native_t &to ) { return MoveFileExW( from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH ) != 0; }

// Windows takes any case for the same name
std::string Spelled( const native_t &, const std::string &name ) { return name; }

std::vector<std::string> List( const native_t &dir ) {
	WIN32_FIND_DATAW d;
	std::vector<std::string> out;
	HANDLE h = FindFirstFileW( ( dir + L"\\*" ).c_str(), &d );

	if ( h == INVALID_HANDLE_VALUE )
		return out;
	do {
		std::string name;

		for ( const wchar_t *c = d.cFileName; *c && *c < 0x80; c++ )
			name += (char)*c;
		if ( !( d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ) && name.size() == wcslen( d.cFileName ) )
			out.push_back( name );
	} while ( FindNextFileW( h, &d ) );
	FindClose( h );
	return out;
}

int64_t AgeSecs( const native_t &path ) {
	WIN32_FILE_ATTRIBUTE_DATA d;
	FILETIME now;

	if ( !GetFileAttributesExW( path.c_str(), GetFileExInfoStandard, &d ) )
		return 0;
	GetSystemTimeAsFileTime( &now );
	return ( (int64_t)( (uint64_t)now.dwHighDateTime << 32 | now.dwLowDateTime )
		- (int64_t)( (uint64_t)d.ftLastWriteTime.dwHighDateTime << 32 | d.ftLastWriteTime.dwLowDateTime ) ) / 10000000;
}

void Executable( const native_t & ) {}

void *Lock( const native_t &path ) {
	HANDLE h = CreateFileW( path.c_str(), GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL );

	return h == INVALID_HANDLE_VALUE ? NULL : h;
}

void Unlock( void *lock ) { CloseHandle( (HANDLE)lock ); }

#else

native_t Native( const std::string &s ) { return s; }
native_t Under( const native_t &dir, const std::string &name ) { return dir + "/" + name; }

bool MakeDir( const native_t &path ) { return !mkdir( path.c_str(), 0777 ) || errno == EEXIST; }
void HideDir( const native_t & ) {}
bool Exists( const native_t &path ) { struct stat st; return !lstat( path.c_str(), &st ); }
void Remove( const native_t &path ) { unlink( path.c_str() ); }
bool Flush( FILE *f ) { return fflush( f ) == 0 && fsync( fileno( f ) ) == 0; }
unsigned long long Self( void ) { return (unsigned long long)getpid(); }

FILE *Open( const native_t &path, bool write ) {
	const int fd = write ? open( path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0666 ) : open( path.c_str(), O_RDONLY | O_NOFOLLOW );

	return fd < 0 ? NULL : fdopen( fd, write ? "wb" : "rb" );
}

native_t Real( const native_t &dir ) {
	char *p = realpath( dir.c_str(), NULL );
	native_t out = p ? p : "";

	free( p );
	return out;
}

bool Inside( const native_t &dir, const native_t &root ) {
	native_t d = Real( dir ), r = Real( root );

	if ( d.empty() || r.empty() )
		return false;
	if ( r[r.size() - 1] != '/' )
		r += '/';
	return d.size() > r.size() && !d.compare( 0, r.size(), r );
}

int64_t Free( const native_t &dir ) {
	struct statvfs st;

	return statvfs( dir.c_str(), &st ) ? -1 : (int64_t)st.f_bavail * (int64_t)st.f_frsize;
}

// never over one that's there: rename would, a second name for it doesn't
static void SyncFolder( const native_t &path ) {
	const int fd = open( path.substr( 0, path.rfind( '/' ) ).c_str(), O_RDONLY );

	if ( fd >= 0 ) {
		fsync( fd );
		close( fd );
	}
}

bool Move( const native_t &from, const native_t &to ) {
	if ( !link( from.c_str(), to.c_str() ) ) {
		unlink( from.c_str() );
		SyncFolder( to );
		return true;
	}
	// a disk without second names (FAT, exFAT)
	return errno != EEXIST && !Exists( to ) && !rename( from.c_str(), to.c_str() );
}

// the name as it's there now, in whatever case: a second one beside it would be another file
std::string Spelled( const native_t &dir, const std::string &name ) {
	std::string out = name;
	DIR *d = opendir( dir.c_str() );

	if ( !d )
		return out;
	while ( struct dirent *e = readdir( d ) ) {
		if ( e->d_name == name ) {
			out = name;
			break;
		}
		if ( Lower( e->d_name ) == Lower( name ) )
			out = e->d_name;
	}
	closedir( d );
	return out;
}

std::vector<std::string> List( const native_t &dir ) {
	std::vector<std::string> out;
	DIR *d = opendir( dir.c_str() );

	if ( !d )
		return out;
	while ( struct dirent *e = readdir( d ) ) {
		struct stat st;

		if ( !lstat( Under( dir, e->d_name ).c_str(), &st ) && S_ISREG( st.st_mode ) )
			out.push_back( e->d_name );
	}
	closedir( d );
	return out;
}

int64_t AgeSecs( const native_t &path ) {
	struct stat st;

	return lstat( path.c_str(), &st ) ? 0 : (int64_t)( time( NULL ) - st.st_mtime );
}

void Executable( const native_t &path ) { chmod( path.c_str(), 0755 ); }

void *Lock( const native_t &path ) {
	const int fd = open( path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0666 );

	if ( fd < 0 )
		return NULL;
	if ( flock( fd, LOCK_EX | LOCK_NB ) ) {
		close( fd );
		return NULL;
	}
	return new int( fd );
}

void Unlock( void *lock ) {
	close( *(int *)lock );		// and with it the lock
	delete (int *)lock;
}

#endif

// read back from the disk, not hashed as it came: what's installed is what was checked
bool HashFile( const native_t &path, const std::atomic<bool> *cancel, int64_t &size, std::string &hash ) {
	std::vector<char> buf( 1024 * 1024 );
	FILE *f = Open( path, false );
	AssetSha1 sha;
	size_t n;

	if ( !f )
		return false;
	size = 0;
	while ( !( cancel && *cancel ) && ( n = fread( &buf[0], 1, buf.size(), f ) ) > 0 ) {
		sha.Add( &buf[0], n );
		size += (int64_t)n;
	}
	const bool ok = !ferror( f ) && !( cancel && *cancel );
	fclose( f );
	hash = sha.Hex();
	return ok;
}

}
