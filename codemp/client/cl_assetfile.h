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

// cl_assetfile.h -- the few things the asset updater does with files; see cl_assetfile.cpp

#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace assetfile {

#if defined(_WIN32)
typedef std::wstring native_t;
#else
typedef std::string native_t;
#endif

std::string		Lower( std::string s );
native_t		Native( const std::string &s );		// from the engine's own encoding
native_t		Under( const native_t &dir, const std::string &name );
// the name as it's in dir now, in whatever case, or as given
std::string		Spelled( const native_t &dir, const std::string &name );
bool			MakeDir( const native_t &path );	// true too when it's there already
void			HideDir( const native_t &path );
bool			Exists( const native_t &path );
void			Remove( const native_t &path );
bool			Move( const native_t &from, const native_t &to );	// never over one that's there
FILE			*Open( const native_t &path, bool write );
bool			Flush( FILE *f );					// down to the disk
bool			Inside( const native_t &dir, const native_t &root );	// links followed
int64_t			Free( const native_t &dir );		// bytes, -1 when it can't be known
std::vector<std::string> List( const native_t &dir );	// the files in it
int64_t			AgeSecs( const native_t &path );
void			Executable( const native_t &path );
unsigned long long Self( void );					// this game's process
// held by one game at a time, let go of when it ends however it does; NULL when another has it
void			*Lock( const native_t &path );
void			Unlock( void *lock );
// read back from the disk, not hashed as it came: what's installed is what was checked
bool			HashFile( const native_t &path, const std::atomic<bool> *cancel, int64_t &size, std::string &hash );

}
