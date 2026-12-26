#include "CoopLog.h"

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "types.h"
#include "sgp_logger.h"

#define COOP_LOG_FILE	L"coop.log"

namespace coop
{
	static BOOLEAN			gfLogOpen = FALSE;
	static sgp::Logger_ID	guiLogID = 0;
	static UINT32			guiLogStartTime = 0;
	static UINT32			guiLogLine = 0;

	void LogOpen()
	{
		if ( gfLogOpen )
			return;

		guiLogID = sgp::Logger::instance().createLogger();
		sgp::Logger::instance().connectFile( guiLogID, COOP_LOG_FILE, false, sgp::Logger::FLUSH_ON_ENDL );
		guiLogStartTime = GetTickCount();
		guiLogLine = 0;
		gfLogOpen = TRUE;
	}

	void LogClose()
	{
		if ( !gfLogOpen )
			return;

		sgp::Logger::instance().disconnectFile( guiLogID );
		gfLogOpen = FALSE;
	}

	void Log(const char *pFormat, ...)
	{
		if ( !gfLogOpen )
			return;

		// 8 KB: a strategic entry's apply line (the host's values and this side's) passed 1 KB (merc: ~1.1 KB)
		// and was cut off.
		CHAR8	zText[8192];
		CHAR8	zLine[8300];
		va_list	argptr;

		va_start( argptr, pFormat );
		vsnprintf( zText, sizeof(zText), pFormat, argptr );
		va_end( argptr );

		snprintf( zLine, sizeof(zLine), "%8u %6u %s", (UINT32)( GetTickCount() - guiLogStartTime ), ++guiLogLine, zText );
		SGP_LOG( guiLogID, vfs::String::widen( zLine, strlen( zLine ) ) );
	}
}
