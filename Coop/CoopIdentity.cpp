#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <algorithm>
#include <utility>
#include <vector>

// Host and client compare these at join. A mismatch is refused with a clear message, because different exes or
// data would desync at once. The data hash uses file names and sizes only (reading 3 GB at each start is too slow);
// the desync check catches what this misses.

#define FNV_OFFSET		14695981039346656037ULL
#define FNV_PRIME		1099511628211ULL

namespace coop
{
	typedef std::pair<std::wstring, UINT64> FILE_ENTRY;		// lower-case path below the game folder, size

	static void HashBytes( UINT64 &uiHash, const void *pData, size_t uiSize )
	{
		const UINT8 *p = (const UINT8 *)pData;

		for ( size_t i = 0; i < uiSize; i++ )
		{
			uiHash ^= p[i];
			uiHash *= FNV_PRIME;
		}
	}

	static std::wstring ExeFolder()
	{
		wchar_t	zPath[MAX_PATH];
		DWORD	uiLength = GetModuleFileNameW( NULL, zPath, MAX_PATH );
		std::wstring sPath( zPath, uiLength );

		return sPath.substr( 0, sPath.find_last_of( L"\\/" ) + 1 );
	}

	static void ListFiles( const std::wstring &sBase, const std::wstring &sRelative, std::vector<FILE_ENTRY> &files )
	{
		WIN32_FIND_DATAW	findData;
		HANDLE				hFind = FindFirstFileW( ( sBase + sRelative + L"*" ).c_str(), &findData );

		if ( hFind == INVALID_HANDLE_VALUE )
			return;

		do
		{
			std::wstring sName = findData.cFileName;

			if ( sName == L"." || sName == L".." )
				continue;

			if ( findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY )
			{
				ListFiles( sBase, sRelative + sName + L"\\", files );
			}
			else
			{
				std::wstring sPath = sRelative + sName;
				std::transform( sPath.begin(), sPath.end(), sPath.begin(), towlower );
				files.push_back( FILE_ENTRY( sPath, ( (UINT64)findData.nFileSizeHigh << 32 ) | findData.nFileSizeLow ) );
			}
		}
		while ( FindNextFileW( hFind, &findData ) );

		FindClose( hFind );
	}

	UINT64 ExeHash()
	{
		static BOOLEAN	fDone = FALSE;
		static UINT64	uiHash = FNV_OFFSET;
		wchar_t			zPath[MAX_PATH];
		UINT8			buffer[65536];
		DWORD			uiRead;
		HANDLE			hFile;

		if ( fDone )
			return uiHash;
		fDone = TRUE;

		GetModuleFileNameW( NULL, zPath, MAX_PATH );
		hFile = CreateFileW( zPath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL );
		if ( hFile == INVALID_HANDLE_VALUE )
		{
			Log( "identity: cannot read the exe" );
			return uiHash;
		}
		while ( ReadFile( hFile, buffer, sizeof(buffer), &uiRead, NULL ) && uiRead > 0 )
			HashBytes( uiHash, buffer, uiRead );
		CloseHandle( hFile );

		Log( "identity: exe hash %016llx", uiHash );
		return uiHash;
	}

	UINT64 DataHash()
	{
		static BOOLEAN		fDone = FALSE;
		static UINT64		uiHash = FNV_OFFSET;
		std::vector<FILE_ENTRY>	files;
		std::wstring		sBase = ExeFolder();
		WIN32_FIND_DATAW	findData;
		HANDLE				hFind;
		DWORD				uiStart = GetTickCount();

		if ( fDone )
			return uiHash;
		fDone = TRUE;

		// Every top-level folder whose name starts with "Data" (Data, Data-1.13, Data-UB, mod folders).
		hFind = FindFirstFileW( ( sBase + L"Data*" ).c_str(), &findData );
		if ( hFind != INVALID_HANDLE_VALUE )
		{
			do
			{
				if ( findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY )
					ListFiles( sBase, std::wstring( findData.cFileName ) + L"\\", files );
			}
			while ( FindNextFileW( hFind, &findData ) );
			FindClose( hFind );
		}

		std::sort( files.begin(), files.end() );
		for ( size_t i = 0; i < files.size(); i++ )
		{
			HashBytes( uiHash, files[i].first.data(), files[i].first.size() * sizeof(wchar_t) );
			HashBytes( uiHash, &files[i].second, sizeof(files[i].second) );
		}

		Log( "identity: data hash %016llx (%u files, %u ms)", uiHash, (UINT32)files.size(), (UINT32)( GetTickCount() - uiStart ) );
		return uiHash;
	}
}
