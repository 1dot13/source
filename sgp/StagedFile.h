#pragma once

#include "types.h"
#include <vfs/Core/File/vfs_file.h>

// Write a replacement alongside a VFS file. The returned HWFILE is borrowed
// until Commit or destruction. The original slot stays visible in the VFS.
class StagedFile final : private vfs::CFile
{
public:
	StagedFile() : CFile(vfs::Path()) {}
	StagedFile(const StagedFile&) = delete;
	StagedFile& operator=(const StagedFile&) = delete;
	~StagedFile() noexcept override;

	HWFILE Open(const vfs::Path& path);
	bool Commit(StagedFile* companion = nullptr);

private:
	vfs::size_t write(const vfs::Byte* data, vfs::size_t size) override;
	void close() override;
	bool Finish();
	bool Replace();

	vfs::Path destination;
	vfs::Path reservation;
	wchar_t temporary[MAX_PATH] = {};
	bool failed = false;
};
