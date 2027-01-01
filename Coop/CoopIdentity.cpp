#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <algorithm>
#include <exception>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include <vfs/Core/vfs.h>
#include <vfs/Core/vfs_profile.h>

#include "INIReader.h"

// Host and client compare these at join. A mismatch is refused with a clear message, because different exes or
// data would desync at once.
// The data hash covers the files the started game uses, and only them: for each path the copy the game's file system (VFS)
// gives it, from the active configuration's folders and libraries. A mod's folder that is not in the configuration does not
// count, nor which folder or library a file comes from. A merged ini counts with every copy the game merges.
// Compared by content: tables, scripts, maps, tilesets, structures, texts, everything not named here.
// By name and size only: sound, video and pictures (over 3 GB; they are only heard and seen). Tileset pictures by content:
// they carry wall and animation data.
// The player's own folder (saves, settings, logs) counts only where a file there replaces a game file.

#define FNV_OFFSET		14695981039346656037ULL
#define FNV_PRIME		1099511628211ULL

namespace coop
{
	static void HashBytes( UINT64 &uiHash, const void *pData, size_t uiSize )
	{
		const UINT8 *p = (const UINT8 *)pData;

		for ( size_t i = 0; i < uiSize; i++ )
		{
			uiHash ^= p[i];
			uiHash *= FNV_PRIME;
		}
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

	// FNV over 8 bytes at a time: 100 MB and more go through it at each start.
	static void HashContent( UINT64 &uiHash, const UINT8 *pData, size_t uiSize )
	{
		size_t i = 0;

		for ( ; i + 8 <= uiSize; i += 8 )
		{
			UINT64 uiWord;
			memcpy( &uiWord, pData + i, 8 );
			uiHash = ( uiHash ^ uiWord ) * FNV_PRIME;
			uiHash ^= uiHash >> 32;
		}
		HashBytes( uiHash, pData + i, uiSize - i );
	}

	struct DATA_GROUP
	{
		UINT64	uiHash;
		UINT32	uiFiles;
	};

	static std::map<std::string, UINT64>	gDataGroups;

	static std::wstring Extension( const std::wstring &sPath )
	{
		size_t uiDot = sPath.find_last_of( L"./\\" );
		return uiDot == std::wstring::npos || sPath[ uiDot ] != L'.' ? std::wstring() : sPath.substr( uiDot + 1 );
	}

	static BOOLEAN NotUsed( const std::wstring &sPath, const std::wstring &sExt )
	{
		// Libraries lie in the Data folder as files too: what the game uses of them is counted file by file.
		static const std::set<std::wstring> skip = { L"slf", L"exe", L"dll", L"txt", L"md", L"pdf", L"log", L"db", L"bat", L"sh", L"zip", L"7z", L"rar" };
		return skip.count( sExt ) != 0 || sPath.compare( 0, 12, L"shadetables\\" ) == 0;		// (the game writes them itself)
	}

	static BOOLEAN SizeOnly( const std::wstring &sPath, const std::wstring &sExt )
	{
		static const std::set<std::wstring> media = { L"wav", L"ogg", L"mp3", L"smk", L"bik", L"avi", L"gap" };		// gap: the mouth timing of a speech file
		static const std::set<std::wstring> pictures = { L"sti", L"pcx", L"png", L"jpg", L"tga", L"bmp" };
		return media.count( sExt ) != 0 || ( pictures.count( sExt ) != 0 && sPath.compare( 0, 9, L"tilesets\\" ) != 0 );
	}

	// Sizes from the folder's listing: opening some 80,000 files for it takes long.
	static UINT64 RealFileSize( const std::wstring &sReal )
	{
		static std::map< std::wstring, std::map<std::wstring, UINT64> > folders;
		size_t			uiSlash = sReal.find_last_of( L"/\\" );
		std::wstring	sFolder = uiSlash == std::wstring::npos ? std::wstring() : sReal.substr( 0, uiSlash + 1 );
		std::wstring	sName = sReal.substr( sFolder.size() );

		std::transform( sName.begin(), sName.end(), sName.begin(), towlower );
		if ( folders.find( sFolder ) == folders.end() )
		{
			std::map<std::wstring, UINT64>	&sizes = folders[ sFolder ];
			WIN32_FIND_DATAW				findData;
			HANDLE							hFind = FindFirstFileW( ( sFolder + L"*" ).c_str(), &findData );
			if ( hFind != INVALID_HANDLE_VALUE )
			{
				do
				{
					std::wstring s = findData.cFileName;
					std::transform( s.begin(), s.end(), s.begin(), towlower );
					sizes[ s ] = ( (UINT64)findData.nFileSizeHigh << 32 ) | findData.nFileSizeLow;
				}
				while ( FindNextFileW( hFind, &findData ) );
				FindClose( hFind );
			}
		}
		std::map<std::wstring, UINT64>::iterator it = folders[ sFolder ].find( sName );
		return it == folders[ sFolder ].end() ? 0 : it->second;
	}

	static void HashFile( UINT64 &uiHash, vfs::IBaseFile *pFile, BOOLEAN fSizeOnly, UINT64 &uiRead )
	{
		static std::vector<UINT8>	buffer;
		vfs::Path					real;

		if ( fSizeOnly && pFile->_getRealPath( real ) )
		{
			UINT64 uiSize = RealFileSize( real.c_wcs() );
			HashBytes( uiHash, &uiSize, sizeof(uiSize) );
			return;
		}

		vfs::tReadableFile	*pReadable = vfs::tReadableFile::cast( pFile );
		BOOLEAN				fWasOpen = pReadable->isOpenRead();
		vfs::size_t			uiPosition = fWasOpen ? pReadable->getReadPosition() : 0;

		if ( !fWasOpen && !pReadable->openRead() )
			throw std::exception( "cannot be opened" );
		UINT64 uiSize = pReadable->getSize();
		HashBytes( uiHash, &uiSize, sizeof(uiSize) );
		if ( !fSizeOnly && uiSize > 0 )
		{
			buffer.resize( (size_t)uiSize );
			pReadable->setReadPosition( 0 );
			if ( pReadable->read( (vfs::Byte *)buffer.data(), (vfs::size_t)uiSize ) != uiSize )
				throw std::exception( "cannot be read" );
			HashContent( uiHash, buffer.data(), (size_t)uiSize );
			uiRead += uiSize;
		}
		if ( fWasOpen )
			pReadable->setReadPosition( uiPosition );
		else
			pReadable->close();
	}

	static std::string Ascii( const std::wstring &s )
	{
		std::string sOut;
		for ( size_t i = 0; i < s.size(); i++ )
			sOut += s[i] < 128 ? (char)s[i] : '?';
		return sOut;
	}

	// The part of the data a mismatch is reported by: the first folder, of the tables the second too.
	static std::string GroupOf( const std::wstring &sPath )
	{
		size_t uiSlash = sPath.find( L'\\' );
		if ( uiSlash == std::wstring::npos )
			return "main folder";
		if ( sPath.compare( 0, 10, L"tabledata\\" ) == 0 && sPath.find( L'\\', 10 ) != std::wstring::npos )
			uiSlash = sPath.find( L'\\', 10 );
		return Ascii( sPath.substr( 0, uiSlash ) );
	}

	const std::map<std::string, UINT64> &DataGroups()
	{
		DataHash();
		return gDataGroups;
	}

	UINT64 DataHash()
	{
		static BOOLEAN	fDone = FALSE;
		static UINT64	uiHash = FNV_OFFSET;
		DWORD			uiStart = GetTickCount();
		UINT32			uiFiles = 0, uiContent = 0;
		UINT64			uiRead = 0;

		if ( fDone )
			return uiHash;
		fDone = TRUE;

		std::vector<vfs::CVirtualProfile *>	profiles;		// top first
		for ( vfs::CProfileStack::Iterator it = getVFS()->getProfileStack()->begin(); !it.end(); it.next() )
			profiles.push_back( it.value() );

		// path -> the copies the game uses (one, of a merged ini all)
		std::map< std::wstring, std::vector<vfs::IBaseFile *> > used;
		for ( vfs::CVirtualFileSystem::Iterator it = getVFS()->begin(); !it.end(); it.next() )
		{
			vfs::IBaseFile *pTop = it.value();
			if ( pTop == NULL )
				continue;
			vfs::Path		path = pTop->getPath();
			std::wstring	sPath = path.c_wcs();
			std::transform( sPath.begin(), sPath.end(), sPath.begin(), towlower );
			std::replace( sPath.begin(), sPath.end(), L'/', L'\\' );
			std::wstring	sExt = Extension( sPath );
			if ( NotUsed( sPath, sExt ) )
				continue;

			if ( CIniReader::IsMergedFile( path ) )
			{
				std::vector<vfs::IBaseFile *> &copies = used[ sPath ];
				copies.clear();
				for ( size_t i = 0; i < profiles.size(); i++ )
					for ( vfs::CVirtualProfile::Iterator loc = profiles[i]->begin(); !loc.end(); loc.next() )
						if ( loc.value()->fileExists( path ) )
							copies.push_back( loc.value()->getFile( path ) );
				continue;
			}

			BOOLEAN fPlayers = FALSE, fGames = FALSE;		// the top copy is in the player's folder; a game folder has one
			for ( size_t i = 0; i < profiles.size(); i++ )
			{
				vfs::IBaseFile *pFile = profiles[i]->getFile( path );
				if ( pFile == NULL )
					continue;
				if ( !profiles[i]->cWritable )
					fGames = TRUE;
				else if ( pFile == pTop )
					fPlayers = TRUE;
			}
			if ( fPlayers && !fGames && sExt != L"override" )
				continue;
			if ( fPlayers )
				Log( "identity: %s in the player's folder replaces the game's", Ascii( sPath ).c_str() );
			used[ sPath ] = std::vector<vfs::IBaseFile *>( 1, pTop );
		}
		DWORD uiListed = GetTickCount();

		std::map<std::string, DATA_GROUP> groups;
		for ( std::map< std::wstring, std::vector<vfs::IBaseFile *> >::iterator it = used.begin(); it != used.end(); ++it )
		{
			std::string sGroup = GroupOf( it->first );
			if ( groups.find( sGroup ) == groups.end() )
			{
				DATA_GROUP group = { FNV_OFFSET, 0 };
				groups[ sGroup ] = group;
			}
			DATA_GROUP	&group = groups[ sGroup ];
			BOOLEAN		fSizeOnly = SizeOnly( it->first, Extension( it->first ) );

			HashBytes( group.uiHash, it->first.data(), it->first.size() * sizeof(wchar_t) );
			for ( size_t i = 0; i < it->second.size(); i++ )
			{
				try
				{
					HashFile( group.uiHash, it->second[i], fSizeOnly, uiRead );
				}
				catch ( std::exception &ex )
				{
					Log( "identity: %s: %s", Ascii( it->first ).c_str(), ex.what() );
				}
				uiFiles++;
				uiContent += !fSizeOnly;
			}
			group.uiFiles++;
		}

		for ( std::map<std::string, DATA_GROUP>::iterator it = groups.begin(); it != groups.end(); ++it )
		{
			HashBytes( uiHash, it->first.data(), it->first.size() );
			HashBytes( uiHash, &it->second.uiHash, sizeof(it->second.uiHash) );
			gDataGroups[ it->first ] = it->second.uiHash;
			Log( "identity: data %016llx %s (%u files)", it->second.uiHash, it->first.c_str(), it->second.uiFiles );
		}
		Log( "identity: data hash %016llx (%u files, %u of them by content: %u MB; %u ms, %u of them the list)", uiHash, uiFiles, uiContent,
			(UINT32)( uiRead >> 20 ), (UINT32)( GetTickCount() - uiStart ), (UINT32)( uiListed - uiStart ) );
		return uiHash;
	}
}
