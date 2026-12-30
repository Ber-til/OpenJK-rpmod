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

// cl_assethttp.cpp -- the asset updater's web requests: asked and waited for on its own thread, handed
// over piece by piece, stopped at once when cancelled. cl_http.cpp is for the short ones of the game.
//
// HTTPS only, certificates checked, and never sent on to plain HTTP. WinHTTP on Windows; on Linux and
// macOS libcurl, looked for as it asks rather than linked. No engine calls: see cl_assetcore.h.

#include "cl_assetcore.h"

#include <cstring>

#define ASSETHTTP_CONNECT_MS	15000
#define ASSETHTTP_STALL_MS		30000	// nothing at all for this long: given up
#define ASSETHTTP_REDIRECTS		5

static bool AssetHttp_Allowed( assetRequest_t &req ) {
	if ( !req.url.compare( 0, 8, "https://" ) || ( req.allowHttp && !req.url.compare( 0, 7, "http://" ) ) )
		return true;
	req.error = "not an https address";
	return false;
}

// a piece that came; false stops it, with the error set
static bool AssetHttp_Take( assetRequest_t &req, const char *data, size_t len ) {
	if ( (int64_t)len > req.limit - req.got ) {
		req.error = "the answer is bigger than it should be";
		return false;
	}
	req.got += (int64_t)len;
	if ( !req.sink( req.user, data, len ) ) {
		if ( req.error.empty() )
			req.error = "couldn't keep what came";
		return false;
	}
	return true;
}

#if defined(_WIN32)

#include <windows.h>
#include <winhttp.h>

bool AssetHttp_Init( void ) {
	return true;
}

// WinHTTP's asynchronous way, waited on here: the only one that can be stopped cleanly halfway
struct assetWait_t {
	HANDLE			done;		// the step asked for ended
	HANDLE			closed;		// the request's handle is gone: nothing more will come
	volatile LONG	failed;		// with this error, 0 when it went well
	DWORD			got;		// bytes read
};

static void CALLBACK AssetHttp_Callback( HINTERNET, DWORD_PTR context, DWORD status, LPVOID info, DWORD infoLen ) {
	assetWait_t *wait = (assetWait_t *)context;

	if ( !wait )
		return;
	switch ( status ) {
	case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
	case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
		SetEvent( wait->done );
		break;
	case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
		wait->got = infoLen;
		SetEvent( wait->done );
		break;
	case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
		wait->failed = (LONG)( (WINHTTP_ASYNC_RESULT *)info )->dwError;
		SetEvent( wait->done );
		break;
	case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
		SetEvent( wait->closed );
		break;
	default:
		break;
	}
}

static std::string AssetHttp_Why( DWORD error ) {
	switch ( error ) {
	case ERROR_WINHTTP_TIMEOUT:				return "no answer in time";
	case ERROR_WINHTTP_NAME_NOT_RESOLVED:	return "its address couldn't be found";
	case ERROR_WINHTTP_CANNOT_CONNECT:		return "couldn't connect";
	case ERROR_WINHTTP_CONNECTION_ERROR:	return "the connection was lost";
	case ERROR_WINHTTP_SECURE_FAILURE:		return "its certificate isn't valid";
	case ERROR_WINHTTP_REDIRECT_FAILED:		return "sent on to an address that isn't allowed";
	default:								return "network error " + std::to_string( (unsigned long long)error );
	}
}

// waits for the step asked for; started is what asking for it returned
static bool AssetHttp_Wait( assetRequest_t &req, assetWait_t &wait, BOOL started ) {
	if ( !started ) {
		req.error = AssetHttp_Why( GetLastError() );
		return false;
	}
	while ( WaitForSingleObject( wait.done, 50 ) != WAIT_OBJECT_0 ) {
		if ( *req.cancel ) {
			req.error = "cancelled";
			return false;
		}
	}
	if ( wait.failed ) {
		req.error = AssetHttp_Why( (DWORD)wait.failed );
		return false;
	}
	return true;
}

static std::wstring AssetHttp_Wide( const std::string &s ) {
	std::wstring out( s.size(), L'\0' );
	const int n = s.empty() ? 0 : MultiByteToWideChar( CP_UTF8, 0, s.data(), (int)s.size(), &out[0], (int)out.size() );

	out.resize( n > 0 ? n : 0 );
	return out;
}

static bool AssetHttp_Talk( assetRequest_t &req, HINTERNET request, assetWait_t &wait ) {
	static const wchar_t type[] = L"Content-Type: application/json\r\nAccept: application/json\r\n";
	const DWORD len = req.body ? (DWORD)req.body->size() : 0;
	DWORD code = 0, size = sizeof( code );
	wchar_t lengthText[32];
	DWORD lengthSize = sizeof( lengthText );
	int64_t expect = -1;
	std::vector<char> buf( 64 * 1024 );

	if ( !AssetHttp_Wait( req, wait, WinHttpSendRequest( request, req.body ? type : WINHTTP_NO_ADDITIONAL_HEADERS, req.body ? (DWORD)-1 : 0,
			req.body ? (LPVOID)req.body->data() : WINHTTP_NO_REQUEST_DATA, len, len, (DWORD_PTR)&wait ) )
		|| !AssetHttp_Wait( req, wait, WinHttpReceiveResponse( request, NULL ) ) )
		return false;
	WinHttpQueryHeaders( request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX );
	// as text: the number there is of 32 bits
	if ( WinHttpQueryHeaders( request, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX, lengthText, &lengthSize, WINHTTP_NO_HEADER_INDEX ) )
		expect = _wtoi64( lengthText );
	if ( expect > req.limit ) {
		req.error = "the answer is bigger than it should be";
		return false;
	}
	while ( 1 ) {
		wait.got = 0;
		if ( !AssetHttp_Wait( req, wait, WinHttpReadData( request, &buf[0], (DWORD)buf.size(), NULL ) ) )
			return false;
		if ( !wait.got )
			break;
		if ( !AssetHttp_Take( req, &buf[0], wait.got ) )
			return false;
	}
	if ( expect >= 0 && req.got != expect ) {
		req.error = "the connection was lost";
		return false;
	}
	req.status = (int)code;
	return true;
}

bool AssetHttp_Do( assetRequest_t &req ) {
	HINTERNET session = NULL, connect = NULL, request = NULL;
	URL_COMPONENTSW parts;
	const std::wstring url = AssetHttp_Wide( req.url ), agent = AssetHttp_Wide( req.userAgent );
	std::vector<wchar_t> host( url.size() + 1 ), path( url.size() + 1 );
	assetWait_t wait;
	bool ok = false;

	req.status = 0;
	req.got = 0;
	req.error.clear();
	if ( !AssetHttp_Allowed( req ) )
		return false;
	memset( &parts, 0, sizeof( parts ) );
	parts.dwStructSize = sizeof( parts );
	parts.lpszHostName = &host[0];
	parts.dwHostNameLength = (DWORD)host.size();
	parts.lpszUrlPath = &path[0];
	parts.dwUrlPathLength = (DWORD)path.size();
	if ( !WinHttpCrackUrl( url.c_str(), 0, 0, &parts ) ) {
		req.error = "not a web address";
		return false;
	}
	memset( &wait, 0, sizeof( wait ) );
	wait.done = CreateEventW( NULL, FALSE, FALSE, NULL );
	wait.closed = CreateEventW( NULL, TRUE, FALSE, NULL );

	session = WinHttpOpen( agent.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC );
	if ( session ) {
		WinHttpSetTimeouts( session, ASSETHTTP_CONNECT_MS, ASSETHTTP_CONNECT_MS, ASSETHTTP_STALL_MS, ASSETHTTP_STALL_MS );
		connect = WinHttpConnect( session, &host[0], parts.nPort, 0 );
	}
	if ( connect )
		request = WinHttpOpenRequest( connect, req.body ? L"POST" : L"GET", path[0] ? &path[0] : L"/", NULL, WINHTTP_NO_REFERER,
			WINHTTP_DEFAULT_ACCEPT_TYPES, parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0 );
	if ( request && wait.done && wait.closed ) {
		DWORD feature = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
		DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP, most = ASSETHTTP_REDIRECTS;
		DWORD_PTR context = (DWORD_PTR)&wait;

		// a redirect policy that can't be set would leave the default, the same one
		WinHttpSetOption( request, WINHTTP_OPTION_DISABLE_FEATURE, &feature, sizeof( feature ) );
		WinHttpSetOption( request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof( policy ) );
		WinHttpSetOption( request, WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS, &most, sizeof( most ) );
		// the context set here too: with it the closing is told of however little was done before
		if ( WinHttpSetOption( request, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof( context ) )
			&& WinHttpSetStatusCallback( request, AssetHttp_Callback, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES, 0 )
				!= WINHTTP_INVALID_STATUS_CALLBACK ) {
			ok = AssetHttp_Talk( req, request, wait );
			// what the callback writes to is on this stack: not left before it's done with it
			WinHttpCloseHandle( request );
			WaitForSingleObject( wait.closed, INFINITE );
			request = NULL;
		}
	}
	if ( !ok && req.error.empty() )
		req.error = "couldn't start asking";
	if ( request )
		WinHttpCloseHandle( request );
	if ( connect )
		WinHttpCloseHandle( connect );
	if ( session )
		WinHttpCloseHandle( session );
	if ( wait.done )
		CloseHandle( wait.done );
	if ( wait.closed )
		CloseHandle( wait.closed );
	return ok;
}

#else

#include <dlfcn.h>

// the little of libcurl's interface used, its numbers as curl.h has them: they never change
typedef void CURL;
struct curl_slist;

#define CURL_GLOBAL_DEFAULT_			3L
#define CURLOPT_LOW_SPEED_LIMIT_		19
#define CURLOPT_LOW_SPEED_TIME_			20
#define CURLOPT_NOPROGRESS_				43
#define CURLOPT_FOLLOWLOCATION_			52
#define CURLOPT_POSTFIELDSIZE_			60
#define CURLOPT_MAXREDIRS_				68
#define CURLOPT_NOSIGNAL_				99
#define CURLOPT_CONNECTTIMEOUT_MS_		156
#define CURLOPT_PROTOCOLS_				181
#define CURLOPT_REDIR_PROTOCOLS_		182
#define CURLOPT_WRITEDATA_				10001
#define CURLOPT_URL_					10002
#define CURLOPT_POSTFIELDS_				10015
#define CURLOPT_USERAGENT_				10018
#define CURLOPT_HTTPHEADER_				10023
#define CURLOPT_XFERINFODATA_			10057
#define CURLOPT_WRITEFUNCTION_			20011
#define CURLOPT_XFERINFOFUNCTION_		20219
#define CURLINFO_RESPONSE_CODE_			0x200002
#define CURLPROTO_HTTP_					1L
#define CURLPROTO_HTTPS_				2L

static struct {
	void		*lib;
	int			( *global_init )( long flags );
	CURL		*( *easy_init )( void );
	int			( *easy_setopt )( CURL *curl, int option, ... );
	int			( *easy_perform )( CURL *curl );
	int			( *easy_getinfo )( CURL *curl, int info, ... );
	void		( *easy_cleanup )( CURL *curl );
	const char	*( *easy_strerror )( int code );
	struct curl_slist *( *slist_append )( struct curl_slist *list, const char *text );
	void		( *slist_free_all )( struct curl_slist *list );
} curl;

template<typename T> static bool AssetHttp_Find( T &func, const char *name ) {
	*(void **)&func = dlsym( curl.lib, name );
	return func != NULL;
}

bool AssetHttp_Init( void ) {
	static const char *names[] = {
#if defined(__APPLE__)
		"libcurl.4.dylib", "libcurl.dylib", "/usr/lib/libcurl.4.dylib",
#else
		"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl-nss.so.4", "libcurl.so",
#endif
	};

	if ( curl.lib )
		return true;
	for ( size_t i = 0; i < sizeof( names ) / sizeof( names[0] ) && !curl.lib; i++ )
		curl.lib = dlopen( names[i], RTLD_NOW | RTLD_LOCAL );
	if ( !curl.lib )
		return false;
	if ( AssetHttp_Find( curl.global_init, "curl_global_init" ) && AssetHttp_Find( curl.easy_init, "curl_easy_init" )
		&& AssetHttp_Find( curl.easy_setopt, "curl_easy_setopt" ) && AssetHttp_Find( curl.easy_perform, "curl_easy_perform" )
		&& AssetHttp_Find( curl.easy_getinfo, "curl_easy_getinfo" ) && AssetHttp_Find( curl.easy_cleanup, "curl_easy_cleanup" )
		&& AssetHttp_Find( curl.easy_strerror, "curl_easy_strerror" ) && AssetHttp_Find( curl.slist_append, "curl_slist_append" )
		&& AssetHttp_Find( curl.slist_free_all, "curl_slist_free_all" ) && curl.global_init( CURL_GLOBAL_DEFAULT_ ) == 0 )
		return true;
	dlclose( curl.lib );
	memset( &curl, 0, sizeof( curl ) );
	return false;
}

static size_t AssetHttp_Write( char *data, size_t size, size_t count, void *user ) {
	return AssetHttp_Take( *(assetRequest_t *)user, data, size * count ) ? size * count : 0;
}

// called about once a second even when nothing comes
static int AssetHttp_Progress( void *user, int64_t, int64_t, int64_t, int64_t ) {
	return *( (assetRequest_t *)user )->cancel ? 1 : 0;
}

bool AssetHttp_Do( assetRequest_t &req ) {
	struct curl_slist *list = NULL;
	CURL *c;
	long code = 0;
	int result;
	const long protocols = CURLPROTO_HTTPS_ | ( req.allowHttp ? CURLPROTO_HTTP_ : 0 );

	req.status = 0;
	req.got = 0;
	req.error.clear();
	if ( !AssetHttp_Allowed( req ) )
		return false;
	if ( !curl.lib || !( c = curl.easy_init() ) ) {
		req.error = "couldn't start asking";
		return false;
	}
	// without these two it could be sent on to anything: not asked at all then
	if ( curl.easy_setopt( c, CURLOPT_PROTOCOLS_, protocols ) != 0 || curl.easy_setopt( c, CURLOPT_REDIR_PROTOCOLS_, protocols ) != 0 ) {
		req.error = "this computer's libcurl can't be kept to https";
		curl.easy_cleanup( c );
		return false;
	}
	curl.easy_setopt( c, CURLOPT_URL_, req.url.c_str() );
	curl.easy_setopt( c, CURLOPT_USERAGENT_, req.userAgent.c_str() );
	curl.easy_setopt( c, CURLOPT_FOLLOWLOCATION_, 1L );
	curl.easy_setopt( c, CURLOPT_MAXREDIRS_, (long)ASSETHTTP_REDIRECTS );
	curl.easy_setopt( c, CURLOPT_NOSIGNAL_, 1L );
	curl.easy_setopt( c, CURLOPT_CONNECTTIMEOUT_MS_, (long)ASSETHTTP_CONNECT_MS );
	curl.easy_setopt( c, CURLOPT_LOW_SPEED_LIMIT_, 1L );
	curl.easy_setopt( c, CURLOPT_LOW_SPEED_TIME_, (long)( ASSETHTTP_STALL_MS / 1000 ) );
	curl.easy_setopt( c, CURLOPT_WRITEFUNCTION_, AssetHttp_Write );
	curl.easy_setopt( c, CURLOPT_WRITEDATA_, (void *)&req );
	curl.easy_setopt( c, CURLOPT_NOPROGRESS_, 0L );
	curl.easy_setopt( c, CURLOPT_XFERINFOFUNCTION_, AssetHttp_Progress );
	curl.easy_setopt( c, CURLOPT_XFERINFODATA_, (void *)&req );
	if ( req.body ) {
		curl.easy_setopt( c, CURLOPT_POSTFIELDS_, req.body->c_str() );
		curl.easy_setopt( c, CURLOPT_POSTFIELDSIZE_, (long)req.body->size() );
		list = curl.slist_append( list, "Content-Type: application/json" );
		list = curl.slist_append( list, "Accept: application/json" );
		// no waiting for a "100 Continue" that may never come
		list = curl.slist_append( list, "Expect:" );
		curl.easy_setopt( c, CURLOPT_HTTPHEADER_, list );
	}
	result = curl.easy_perform( c );
	if ( result == 0 && curl.easy_getinfo( c, CURLINFO_RESPONSE_CODE_, &code ) == 0 )
		req.status = (int)code;
	else if ( *req.cancel )
		req.error = "cancelled";
	else if ( req.error.empty() )
		req.error = curl.easy_strerror( result );
	curl.easy_cleanup( c );
	if ( list )
		curl.slist_free_all( list );
	return req.status != 0;
}

#endif
