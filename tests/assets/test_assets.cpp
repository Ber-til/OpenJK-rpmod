// test_assets.cpp -- the asset updater's own code tried outside the game, against mock_server.py
//
//   c++ -std=c++11 -pthread -DASSETS_TEST_SERVER='"http://127.0.0.1:8123/ok"' -DASSETS_TEST_KEY='"..."' -Icodemp/client
//       tests/assets/test_assets.cpp codemp/client/cl_assetcore.cpp codemp/client/cl_assethttp.cpp codemp/client/cl_assetget.cpp
//       codemp/client/cl_assetfile.cpp codemp/client/cl_assetpending.cpp -ldl -lz
//   cl /EHsc /DASSETS_TEST_SERVER=\"http://127.0.0.1:8123/ok\" ... winhttp.lib
//
// test_assets unit                       SHA-1, JSON, text and HTTPS only
// test_assets http <server>              every case of the mock server
// test_assets check <GameData> <cache> [cancel after ms]   one whole check
// test_assets get <GameData> <cache> <name or all> [cancel after ms]   a check, then the download of what it found
// test_assets apply <GameData> [die at step]   what the game does as it starts
// test_assets running <GameData>        what loadpk3 does while the game runs
// test_assets signed <file>              lines of "hash signature folder/name" that must all be right

#include "cl_assetcore.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

static int failed;

static void Check( bool ok, const char *what ) {
	printf( "%s  %s\n", ok ? "ok  " : "FAIL", what );
	if ( !ok )
		failed++;
}

static std::string Sha( const std::string &s, size_t step ) {
	AssetSha1 sha;

	for ( size_t i = 0; i < s.size(); i += step )
		sha.Add( s.data() + i, s.size() - i < step ? s.size() - i : step );
	return sha.Hex();
}

static bool Bad( const std::string &text ) {
	AssetJson j;
	std::string error;

	return !AssetJson_Parse( text, j, error ) && !error.empty();
}

static bool Append( void *user, const char *data, size_t len ) {
	( (std::string *)user )->append( data, len );
	return true;
}

static assetRequest_t Ask( const std::string &url, std::string &answer, std::atomic<bool> &cancel, bool http ) {
	static const std::string body = "{\"a\":1}";
	assetRequest_t req;

	req.url = url;
	req.body = &body;
	req.userAgent = "openjk-rpmod/test";
	req.limit = 8 * 1024 * 1024;
	req.sink = Append;
	req.user = &answer;
	req.cancel = &cancel;
	req.allowHttp = http;
	AssetHttp_Do( req );
	return req;
}

static void Unit() {
	AssetJson j;
	std::string error, answer;
	std::atomic<bool> cancel( false );

	Check( Sha( "", 1 ) == "da39a3ee5e6b4b0d3255bfef95601890afd80709", "SHA-1 of nothing" );
	Check( Sha( "abc", 1 ) == "a9993e364706816aba3e25717850c26c9cd0d89d", "SHA-1 of abc" );
	Check( Sha( "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 7 ) == "84983e441c3bd26ebaae4aa1f95129e5e54670f1", "SHA-1 of two blocks" );
	Check( Sha( std::string( 1000000, 'a' ), 4093 ) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f", "SHA-1 of a million a" );

	Check( AssetJson_Parse( " {\"a\":[1,-2.5e3,true,null],\"b\":\"x\\u00e9\\ud83d\\ude00\\n\",\"n\":\"123\",\"m\":77} ", j, error ), "JSON read" );
	Check( j.Str( "b" ) == "x\xc3\xa9\xf0\x9f\x98\x80\n" && j.Int( "n" ) == 123 && j.Int( "m" ) == 77 && j.Int( "b" ) == -1 && j.Get( "a" )->items.size() == 4,
		"JSON values" );
	Check( Bad( "" ) && Bad( "[1,]" ) && Bad( "[1" ) && Bad( "{\"a\" 1}" ) && Bad( "[1] x" ) && Bad( "\"\\ud800\"" ) && Bad( "\"\\u0000\"" )
		&& Bad( "\"a\nb\"" ) && Bad( "[01]" ) && Bad( "nul" ) && Bad( std::string( 100000, '[' ) ) && Bad( "{\"a\":1,}" ), "bad JSON refused" );
	Check( AssetJson_Quote( "a\"\\\n" ) == "\"a\\\"\\\\\\u000a\"", "JSON quoting" );
	Check( Asset_ShowText( "^1a%s\nb\xc3\xa9^^11^", 50 ) == "as?b?1", "text for the screen" );
	Check( Ask( "http://127.0.0.1:1/", answer, cancel, false ).error == "not an https address", "plain HTTP refused" );
	Check( Ask( "file:///etc/passwd", answer, cancel, true ).error == "not an https address", "file: refused" );
}

static void Http( const std::string &server ) {
	static const struct { const char *name; int status; } cases[] = {
		{ "ok", 200 }, { "nolength", 200 }, { "none", 200 }, { "400", 400 }, { "404", 404 }, { "500", 500 }, { "malformed", 200 },
		{ "truncated", 0 }, { "huge", 0 }, { "hugenolength", 0 },
	};
	std::atomic<bool> cancel( false );
	std::string answer;

	for ( size_t i = 0; i < sizeof( cases ) / sizeof( cases[0] ); i++ ) {
		answer.clear();
		const assetRequest_t req = Ask( server + "/" + cases[i].name + "/GetGameUpdates", answer, cancel, true );
		printf( "      %i, %lld bytes, \"%s\"\n", req.status, (long long)req.got, req.error.c_str() );
		Check( req.status == cases[i].status && ( req.status != 0 ) == req.error.empty() && answer.size() <= 8 * 1024 * 1024, cases[i].name );
	}
	answer.clear();
	const assetRequest_t redirect = Ask( server + "/redirectfile/GetGameUpdates", answer, cancel, true );
	printf( "      %i \"%s\"\n", redirect.status, redirect.error.c_str() );
	Check( redirect.status != 200 && answer.find( "root:" ) == std::string::npos, "sent on to file: refused" );
	Check( !Ask( "http://127.0.0.1:1/", answer, cancel, true ).error.empty(), "nobody there" );

	std::thread stop( [&cancel]() { std::this_thread::sleep_for( std::chrono::milliseconds( 700 ) ); cancel = true; } );
	const std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
	const assetRequest_t slow = Ask( server + "/slow/GetGameUpdates", answer, cancel, true );
	const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>( std::chrono::steady_clock::now() - from ).count();
	stop.join();
	printf( "      stopped after %lld ms\n", ms );
	Check( slow.error == "cancelled" && ms < 2500, "cancelled while waiting" );
}

static int WholeCheck( const char *gameData, const char *cache, int cancelMs ) {
	assetSettings_t set;
	assetStatus_t status;
	std::vector<assetUpdate_t> updates;
	const std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();

	set.gameData = gameData;
	set.cacheFile = cache;
	set.userAgent = "openjk-rpmod/test";
	set.communities.push_back( "jedi" );
	assetJob_t *job = AssetJob_Start( set );
	while ( !AssetJob_Finished( job ) ) {
		std::this_thread::sleep_for( std::chrono::milliseconds( 5 ) );
		if ( cancelMs > 0 && std::chrono::steady_clock::now() - from > std::chrono::milliseconds( cancelMs ) )
			AssetJob_Cancel( job );
	}
	AssetJob_End( job, status, updates );
	printf( "state %i, files %i, read %lld of %lld, unreadable %i, \"%s\", %lld ms\n", status.state, status.files, (long long)status.bytesDone,
		(long long)status.bytes, status.unreadable, status.error.c_str(),
		(long long)std::chrono::duration_cast<std::chrono::milliseconds>( std::chrono::steady_clock::now() - from ).count() );
	for ( size_t i = 0; i < updates.size(); i++ )
		printf( "%s|%s|%s|%lld|%s%s\n", updates[i].showPriority.c_str(), updates[i].have ? "update" : "new", updates[i].showPath.c_str(),
			(long long)updates[i].size, updates[i].showTitle.c_str(), updates[i].extract ? "|extract" : "" );
	return 0;
}

static int Get( const char *gameData, const char *cache, const char *only, int cancelMs ) {
	assetSettings_t set;
	assetStatus_t status;
	std::vector<assetUpdate_t> updates, want;

	set.gameData = gameData;
	set.cacheFile = cache;
	set.userAgent = "openjk-rpmod/test";
	set.unofficial = true;
	set.communities.push_back( "jedi" );
	AssetJob_End( AssetJob_Start( set ), status, updates );
	for ( size_t i = 0; i < updates.size(); i++ ) {
		if ( !strcmp( only, "all" ) || updates[i].name == only )
			want.push_back( updates[i] );
	}
	// as cl_assets.cpp does with RPMod's own
	for ( size_t i = 0; i < want.size(); i++ )
		want[i].together = want[i].dir == "rpmod" && !AssetGet_LauncherOnly( want[i] );
	assetJob_t *job = AssetJob_StartDownload( set, want );
	const std::chrono::steady_clock::time_point from = std::chrono::steady_clock::now();
	while ( !AssetJob_Finished( job ) ) {
		std::this_thread::sleep_for( std::chrono::milliseconds( 5 ) );
		if ( cancelMs > 0 && std::chrono::steady_clock::now() - from > std::chrono::milliseconds( cancelMs ) )
			AssetJob_Cancel( job );
	}
	AssetJob_End( job, status, want );
	printf( "state %i, %i of %i, %lld of %lld bytes\n", status.state, status.filesDone, status.files, (long long)status.bytesDone, (long long)status.bytes );
	for ( size_t i = 0; i < want.size(); i++ )
		printf( "%s  %-28s %s\n", want[i].installed ? "INSTALLED" : want[i].staged ? "STAGED   " : "not      ", want[i].showPath.c_str(), want[i].why.c_str() );
	return 0;
}

#if defined(ASSETS_TEST_SERVER)
extern int assetPending_dieAt;
#endif

static int Apply( const char *gameData, int dieAt, bool running ) {
	std::vector<std::string> said;

#if defined(ASSETS_TEST_SERVER)
	assetPending_dieAt = dieAt;
#else
	(void)dieAt;
#endif
	AssetPending_Apply( gameData, said, running );
	for ( size_t i = 0; i < said.size(); i++ )
		printf( "%s\n", said[i].c_str() );
	return 0;
}

static void Signed( const char *file ) {
	FILE *f = fopen( file, "r" );
	static char hash[64], sig[1024], dir[64], name[256];
	int good = 0, all = 0, placed = 0;

	while ( f && fscanf( f, "%63s %1023s %63[^/]/%255[^\n]", hash, sig, dir, name ) == 4 ) {
		std::string wrong = hash, d, n, why;
		assetUpdate_t u;

		all++;
		good += AssetGet_Signed( hash, sig );
		wrong[0] = wrong[0] == '0' ? '1' : '0';
		good -= AssetGet_Signed( wrong, sig );
		u.dir = strcmp( dir, "-" ) ? dir : "";
		u.name = name;
		if ( AssetGet_Place( u, d, n, why ) )
			placed++;
		else
			printf( "      %s/%s: %s\n", dir, name, why.c_str() );
	}
	if ( f )
		fclose( f );
	printf( "      %i signed right of %i, %i have a place\n", good, all, placed );
	Check( all && good == all, "every signature right, and wrong for another hash" );
}

int main( int argc, char **argv ) {
	if ( !AssetHttp_Init() ) {
		printf( "no libcurl\n" );
		return 1;
	}
	if ( argc >= 2 && !strcmp( argv[1], "unit" ) )
		Unit();
	else if ( argc >= 3 && !strcmp( argv[1], "http" ) )
		Http( argv[2] );
	else if ( argc >= 4 && !strcmp( argv[1], "check" ) )
		return WholeCheck( argv[2], argv[3], argc > 4 ? atoi( argv[4] ) : 0 );
	else if ( argc >= 5 && !strcmp( argv[1], "get" ) )
		return Get( argv[2], argv[3], argv[4], argc > 5 ? atoi( argv[5] ) : 0 );
	else if ( argc >= 3 && !strcmp( argv[1], "apply" ) )
		return Apply( argv[2], argc > 3 ? atoi( argv[3] ) : 0, false );
	if ( argc > 2 && !strcmp( argv[1], "running" ) )
		return Apply( argv[2], 0, true );
	else if ( argc >= 3 && !strcmp( argv[1], "signed" ) )
		Signed( argv[2] );
	else
		printf( "unit | http <server> | check <GameData> <cache> [cancel ms]\n" );
	printf( "%i failed\n", failed );
	return failed != 0;
}
