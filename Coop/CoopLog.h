#ifndef __COOP_LOG_H
#define __COOP_LOG_H

// Co-op log: coop.log in the profile folder, one per game instance, rewritten each run.
// Each line starts with the milliseconds since the log was opened and a line number.

namespace coop
{
	void LogOpen();
	void LogClose();
	void Log(const char *pFormat, ...);
}

#endif
