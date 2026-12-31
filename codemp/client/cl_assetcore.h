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

// cl_assetcore.h -- the asset updater's work, done on a thread of its own: finding the game's pk3s,
// hashing them, asking RPMod's updater service. See cl_assetcore.cpp; the game's side is cl_assets.cpp.
//
// Nothing here may include or call the engine (cvars, Com_Printf, the filesystem, the zone): none of
// it is safe off the main thread. What's needed is copied in as a job starts.

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

/*
===============================================================================

SHA-1 (cl_assetcore.cpp)

===============================================================================
*/

class AssetSha1 {
public:
	AssetSha1();
	void		Add( const void *data, size_t len );
	std::string	Hex();			// lowercase; once, at the end

private:
	void		Block( const uint8_t *p );

	uint32_t	h[5];
	uint8_t		buf[64];
	size_t		used;
	uint64_t	total;
};

/*
===============================================================================

JSON (cl_assetcore.cpp): strict, for answers that can't be trusted

===============================================================================
*/

struct AssetJson {
	enum type_t { JNULL, JBOOL, JNUMBER, JSTRING, JARRAY, JOBJECT };

	type_t									type;
	bool									flag;
	std::string								text;	// a string, or a number as it was written
	std::vector<AssetJson>					items;
	std::vector<std::pair<std::string, AssetJson> >	fields;

	AssetJson() : type( JNULL ), flag( false ) {}

	const AssetJson	*Get( const char *name ) const;	// an object's field, NULL when it isn't there
	std::string		Str( const char *name ) const;	// a field's text, "" when it isn't there or isn't text
	bool			Bool( const char *name ) const;
	int64_t			Int( const char *name ) const;	// a number, or a string of digits; -1 when it's neither
};

// false when it isn't JSON, error then says where
bool		AssetJson_Parse( const std::string &text, AssetJson &out, std::string &error );
std::string	AssetJson_Quote( const std::string &text );

/*
===============================================================================

HTTP (cl_assethttp.cpp)

===============================================================================
*/

typedef bool ( *assetSink_t )( void *user, const char *data, size_t len );	// false stops it

struct assetRequest_t {
	std::string					url;
	const std::string			*body;			// POSTed as JSON; NULL for a GET
	std::string					userAgent;
	int64_t						limit;			// more than this many bytes is an error
	assetSink_t					sink;
	void						*user;
	const std::atomic<bool>		*cancel;
	bool						allowHttp;		// the test server only (ASSETS_TEST_SERVER)

	// what came of it
	int							status;			// 0 when no answer came
	int64_t						got;
	std::string					error;

	assetRequest_t() : body( NULL ), limit( 0 ), sink( NULL ), user( NULL ), cancel( NULL ), allowHttp( false ), status( 0 ), got( 0 ) {}
};

// on the main thread, before the first request; false when this computer has no way to ask
bool		AssetHttp_Init( void );
// asks and waits. true when an answer came whole, whatever its status
bool		AssetHttp_Do( assetRequest_t &req );

/*
===============================================================================

A CHECK

===============================================================================
*/

struct assetSettings_t {
	std::string					gameData;		// as the engine has it (the system's own encoding)
	std::string					cacheFile;		// the hashes from before, likewise
	std::string					userAgent;
	bool						unofficial;
	std::vector<std::string>	communities;

	assetSettings_t() : unofficial( false ) {}
};

struct assetUpdate_t {
	std::string		dir;			// under GameData, as the service sent them: not checked, not to be made a path of
	std::string		name;
	std::string		hash;
	std::string		signature;
	std::string		url;
	int64_t			size;			// -1 when it wasn't said
	bool			extract;		// unzipped into its folder too (the game's DLLs)
	bool			have;			// there's one of that name now, an older one
	std::string		path;			// dir and name as the service has them together, "" when it didn't say
	std::string		showPath;		// the same for the screen: no colours, no %
	std::string		showTitle;
	std::string		showPriority;

	// what became of downloading it
	bool			installed;
	std::string		installedAs;	// its name in its folder
	bool			staged;			// checked and kept: put in place as the game next starts
	std::string		part;			// downloaded and checked, its name in ASSETS_STAGING, not staged yet
	std::string		why;			// it wasn't: why

	bool			together;		// staged with the others that have this, as one: all of them or none

	assetUpdate_t() : size( -1 ), extract( false ), have( false ), installed( false ), staged( false ), together( false ) {}
};

typedef enum {
	ASSETS_IDLE,
	ASSETS_SCANNING,
	ASSETS_CHECKING,
	ASSETS_DOWNLOADING,
	ASSETS_VERIFYING,
	ASSETS_READY,
	ASSETS_CANCELLED,
	ASSETS_ERROR
} assetState_t;

struct assetStatus_t {
	assetState_t	state;
	int				files, filesDone;
	int64_t			bytes, bytesDone;	// what has to be read: files hashed before aren't in it
	int				unreadable;			// files that couldn't be read, left out
	std::string		error;
	std::string		current;			// the one being downloaded, for the screen

	assetStatus_t() : state( ASSETS_IDLE ), files( 0 ), filesDone( 0 ), bytes( 0 ), bytesDone( 0 ), unreadable( 0 ) {}
};

struct assetJob_t;

assetJob_t		*AssetJob_Start( const assetSettings_t &settings );	// NULL when no thread could be started
// these downloaded, checked and put in their folders, one after another. Only new ones: what the game has
// already isn't touched
assetJob_t		*AssetJob_StartDownload( const assetSettings_t &settings, const std::vector<assetUpdate_t> &wanted );
void			AssetJob_Cancel( assetJob_t *job );
assetStatus_t	AssetJob_Status( assetJob_t *job );
bool			AssetJob_Finished( assetJob_t *job );
// waits for the thread, takes what it found and frees the job
void			AssetJob_End( assetJob_t *job, assetStatus_t &status, std::vector<assetUpdate_t> &updates );

/*
===============================================================================

ONE DOWNLOAD (cl_assetget.cpp)

===============================================================================
*/

// where an asset goes, worked out from what the service sent, none of it trusted. false when it may not be
// put anywhere, why then says why
bool		AssetGet_Place( const assetUpdate_t &u, std::string &dir, std::string &name, std::string &why );
// whether signature (base64) is RPMod's own, of a file with this SHA-1
bool		AssetGet_Signed( const std::string &hash, const std::string &signature );

struct assetGet_t {
	const std::string			*gameData;
	const std::string			*userAgent;
	const std::atomic<bool>		*cancel;
	void						( *progress )( void *user, int64_t bytes );		// so many more came
	void						( *verifying )( void *user );
	void						*user;
};
bool		AssetGet_LauncherOnly( const assetUpdate_t &u );	// unpacked where the game can't
bool		AssetGet_Later( const assetUpdate_t &u );			// has to wait for the next start
// downloads, checks and installs it: u.installed; u.part when it has to wait; or u.why
void		AssetGet_Do( assetUpdate_t &u, const assetGet_t &get );

/*
===============================================================================

AT THE NEXT START (cl_assetpending.cpp)

===============================================================================
*/

#define ASSETS_STAGING		".updates"		// in rpmod

// keeps these, downloaded and checked, to be put in place together as the game next starts. false when it
// can't, why then says why and nothing of them is left
bool		AssetPending_Stage( const std::string &gameData, const std::vector<assetUpdate_t *> &items, const std::atomic<bool> *cancel, std::string &why );
// the hashes of those kept
std::vector<std::string> AssetPending_Hashes( const std::string &gameData );
// as the game starts, before any pk3 is open: puts in place what's kept, or what was there back when it was
// cut short. What it did, a line each for the console. running: while the game runs (loadpk3), which can swap a
// pk3 but not RPMod's own files, its code among them
void		AssetPending_Apply( const std::string &gameData, std::vector<std::string> &said, bool running = false );

// text from the service made fit for the console and the screen
std::string		Asset_ShowText( const std::string &text, size_t max );
