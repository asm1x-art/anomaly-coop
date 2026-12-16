////////////////////////////////////////////////////////////////////////////
//	Module 		: save_file.h
//	Description : the .scop file around the A-Life save stream: format versions, parts, checks (task 8)
////////////////////////////////////////////////////////////////////////////
//
// Two layouts are read; the parts layout is written (unless [save_format] parts = false):
//   legacy: u32 0xffffffff, u32 ALIFE_VERSION, u32 stream size, the stream LZO-compressed in one piece
//   parts:  u32 SAVE_FILE_MAGIC ("XRS2"), u32 SAVE_FILE_VERSION, u32 ALIFE_VERSION, u32 stream size, u32 part count,
//           u32 CRC-32 of the part table; the table: per part u32 stream bytes, u32 packed bytes, u32 CRC-32 of the
//           packed bytes; then the parts, each LZO-compressed on its own. The parts joined are the same stream.
// Parts end on A-Life sections and between objects (an object with its inventory stays in one part); where between
// objects is decided by the object's id (content-defined), so an object that did not change since the last save
// leaves its whole part byte for byte the same. The co-op server keeps a part once however many saves have it
// (coop-server/src/storage.js). CRC-32 is the zlib one (polynomial 0xedb88320), the server checks it too.
// A file of another layout, version or ALIFE_VERSION, or a damaged one, is refused with a reason, never loaded.
#pragma once

namespace save_file
{
	const u32 SAVE_FILE_MAGIC = 0x32535258; // "XRS2"
	const u32 SAVE_FILE_VERSION = 1;

	// a place in the stream a part may end at: after an A-Life section (forced) or after an object with its children
	struct cut
	{
		u32 offset;
		u32 key; // the object's id; ignored when forced
		bool forced;
	};

	enum result
	{
		ok,
		not_a_save,  // neither layout
		old_version, // an ALIFE_VERSION or file version this build does not read (older)
		new_version, // made by a newer build
		damaged,     // sizes, checksums or the compressed data do not fit
	};

	u32 crc32_ieee(const void* data, u32 size, u32 crc = 0);

	// the layout and versions from the file's first bytes, the table checked against the file's size (cheap: save
	// lists); version: the save's ALIFE_VERSION when known
	result check_header(IReader& file, u32* version = nullptr);
	// all of it: header, part checksums, decompression; data (xr_malloc, the caller xr_frees) and size: the stream
	result read(IReader& file, void*& data, u32& size, u32* version = nullptr);
	// the stream into the file, in parts at the cuts ([save_format] in system.ltx)
	void write(IWriter& file, const void* data, u32 size, const xr_vector<cut>& cuts, u32* parts_written = nullptr);
	// a line for the log and the player
	LPCSTR describe(result r, u32 version, string256& text);
}
