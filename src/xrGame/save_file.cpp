////////////////////////////////////////////////////////////////////////////
//	Module 		: save_file.cpp
//	Description : the .scop file around the A-Life save stream (save_file.h)
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "save_file.h"
#include "alife_space.h"
#include "../xrCore/rt_lzo1x.h"

namespace save_file
{
	namespace
	{
		const u32 LEGACY_MAGIC = u32(-1);
		const u32 HEADER_SIZE = 6 * sizeof(u32);
		const u32 ENTRY_SIZE = 3 * sizeof(u32);
		const u32 MAX_PARTS = 1u << 20;
		const u32 MAX_STREAM = 1u << 30;

		struct crc_table
		{
			u32 v[256];
			crc_table()
			{
				for (u32 i = 0; i < 256; ++i)
				{
					u32 c = i;
					for (int k = 0; k < 8; ++k)
						c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
					v[i] = c;
				}
			}
		};

		struct settings
		{
			bool parts = true;
			u32 objects_per_part = 16; // on average: a part ends after an object whose id hashes to 0 modulo this
			u32 max_part = 256 * 1024; // stream bytes: a part this big ends at the next object whatever its id
		};

		const settings& config()
		{
			static settings s;
			static bool read = false;
			if (!read && pSettings)
			{
				read = true;
				s.parts = READ_IF_EXISTS(pSettings, r_bool, "save_format", "parts", s.parts);
				s.objects_per_part = _max(1u, READ_IF_EXISTS(pSettings, r_u32, "save_format", "objects_per_part", s.objects_per_part));
				s.max_part = _max(4096u, READ_IF_EXISTS(pSettings, r_u32, "save_format", "max_part_kb", s.max_part / 1024) * 1024);
			}
			return s;
		}

		// an id spread over all 32 bits (ids come in runs), so "modulo n" cuts about every n-th object
		u32 mix(u32 x)
		{
			x ^= x >> 16;
			x *= 0x7feb352du;
			x ^= x >> 15;
			x *= 0x846ca68bu;
			x ^= x >> 16;
			return x;
		}

		bool decompress(void* dst, u32 dst_size, const void* src, u32 src_size)
		{
			lzo_uint out = dst_size;
			const int r = lzo1x_decompress_safe((const lzo_bytep)src, (lzo_uint)src_size, (lzo_bytep)dst, &out, nullptr);
			return r == LZO_E_OK && out == dst_size;
		}

		struct header
		{
			u32 file_version, alife_version, stream_size, parts, table_crc;
		};

		// the first word read already
		result read_header(IReader& file, header& h)
		{
			if (file.elapsed() < int(HEADER_SIZE - sizeof(u32)))
				return damaged;
			h.file_version = file.r_u32();
			h.alife_version = file.r_u32();
			h.stream_size = file.r_u32();
			h.parts = file.r_u32();
			h.table_crc = file.r_u32();
			if (h.file_version > SAVE_FILE_VERSION)
				return new_version;
			if (h.file_version < 1)
				return damaged;
			if (h.alife_version > ALIFE_VERSION)
				return new_version;
			if (h.alife_version < ALIFE_VERSION)
				return old_version;
			if (h.parts == 0 || h.parts > MAX_PARTS || h.stream_size > MAX_STREAM)
				return damaged;
			if (u64(file.elapsed()) < u64(h.parts) * ENTRY_SIZE)
				return damaged;
			if (crc32_ieee(file.pointer(), h.parts * ENTRY_SIZE) != h.table_crc)
				return damaged;
			// the table adds up to the stream and to the rest of the file
			const u32* e = (const u32*)file.pointer();
			u64 stream = 0, packed = 0;
			for (u32 i = 0; i < h.parts; ++i)
			{
				stream += e[i * 3];
				packed += e[i * 3 + 1];
			}
			if (stream != h.stream_size || packed != u64(file.elapsed()) - u64(h.parts) * ENTRY_SIZE)
				return damaged;
			return ok;
		}
	}

	u32 crc32_ieee(const void* data, u32 size, u32 crc)
	{
		static const crc_table table;
		const u8* p = (const u8*)data;
		crc = ~crc;
		while (size--)
			crc = table.v[(crc ^ *p++) & 0xff] ^ (crc >> 8);
		return ~crc;
	}

	result check_header(IReader& file, u32* version)
	{
		file.seek(0);
		if (file.length() < 8)
			return not_a_save;
		const u32 magic = file.r_u32();
		if (magic == LEGACY_MAGIC)
		{
			const u32 v = file.r_u32();
			if (version)
				*version = v;
			if (v > ALIFE_VERSION)
				return new_version;
			if (v < ALIFE_VERSION)
				return old_version;
			return file.elapsed() >= int(sizeof(u32)) ? ok : damaged;
		}
		if (magic != SAVE_FILE_MAGIC)
			return not_a_save;
		header h;
		const result r = read_header(file, h);
		if (version)
			*version = h.alife_version;
		return r;
	}

	result read(IReader& file, void*& data, u32& size, u32* version)
	{
		data = nullptr;
		size = 0;
		const result r = check_header(file, version);
		if (r != ok)
			return r;
		file.seek(0);
		if (file.r_u32() == LEGACY_MAGIC)
		{
			file.r_u32();
			const u32 stream_size = file.r_u32();
			if (stream_size == 0 || stream_size > MAX_STREAM)
				return damaged;
			void* out = xr_malloc(stream_size);
			if (!decompress(out, stream_size, file.pointer(), file.elapsed()))
			{
				xr_free(out);
				return damaged;
			}
			data = out;
			size = stream_size;
			return ok;
		}
		header h;
		read_header(file, h); // checked above
		const u32* table = (const u32*)file.pointer();
		const u8* packed = (const u8*)file.pointer() + h.parts * ENTRY_SIZE;
		u8* out = (u8*)xr_malloc(_max(h.stream_size, 1u));
		u32 at = 0;
		for (u32 i = 0; i < h.parts; ++i)
		{
			const u32 stream_bytes = table[i * 3], packed_bytes = table[i * 3 + 1], crc = table[i * 3 + 2];
			if (crc32_ieee(packed, packed_bytes) != crc ||
				!decompress(out + at, stream_bytes, packed, packed_bytes))
			{
				xr_free(out);
				return damaged;
			}
			at += stream_bytes;
			packed += packed_bytes;
		}
		data = out;
		size = h.stream_size;
		return ok;
	}

	void write(IWriter& file, const void* data, u32 size, const xr_vector<cut>& cuts, u32* parts_written)
	{
		const settings& s = config();
		if (!s.parts)
		{
			u32 packed = rtc_csize(size);
			void* buffer = xr_malloc(packed);
			packed = rtc_compress(buffer, packed, data, size);
			file.w_u32(LEGACY_MAGIC);
			file.w_u32(ALIFE_VERSION);
			file.w_u32(size);
			file.w(buffer, packed);
			xr_free(buffer);
			if (parts_written)
				*parts_written = 1;
			return;
		}

		// where the parts end
		xr_vector<u32> ends;
		u32 start = 0;
		for (const cut& c : cuts)
		{
			if (c.offset <= start || c.offset >= size)
				continue;
			if (c.forced || c.offset - start >= s.max_part || mix(c.key) % s.objects_per_part == 0)
			{
				ends.push_back(c.offset);
				start = c.offset;
			}
		}
		ends.push_back(size);

		// each part on its own, into one buffer
		xr_vector<u32> table;
		table.reserve(ends.size() * 3);
		u8* packed = (u8*)xr_malloc(rtc_csize(_max(size, 1u)) + u32(ends.size()) * 32);
		u32 packed_size = 0;
		start = 0;
		for (u32 end : ends)
		{
			const u32 n = rtc_compress(packed + packed_size, rtc_csize(_max(end - start, 1u)), (const u8*)data + start, end - start);
			table.push_back(end - start);
			table.push_back(n);
			table.push_back(crc32_ieee(packed + packed_size, n));
			packed_size += n;
			start = end;
		}

		file.w_u32(SAVE_FILE_MAGIC);
		file.w_u32(SAVE_FILE_VERSION);
		file.w_u32(ALIFE_VERSION);
		file.w_u32(size);
		file.w_u32(u32(ends.size()));
		file.w_u32(crc32_ieee(table.data(), u32(table.size() * sizeof(u32))));
		file.w(table.data(), u32(table.size() * sizeof(u32)));
		file.w(packed, packed_size);
		xr_free(packed);
		if (parts_written)
			*parts_written = u32(ends.size());
	}

	LPCSTR describe(result r, u32 version, string256& text)
	{
		switch (r)
		{
		case ok: xr_strcpy(text, "ok"); break;
		case not_a_save: xr_strcpy(text, "not a saved game"); break;
		case old_version: xr_sprintf(text, "saved by an older game version (save format %u, this game reads %u)", version, ALIFE_VERSION); break;
		case new_version: xr_sprintf(text, "saved by a newer game version (save format %u, this game reads %u)", version, ALIFE_VERSION); break;
		default: xr_strcpy(text, "the saved game is damaged (sizes, checksums or packed data do not fit)"); break;
		}
		return text;
	}
}
