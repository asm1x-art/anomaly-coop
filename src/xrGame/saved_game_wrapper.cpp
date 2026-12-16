////////////////////////////////////////////////////////////////////////////
//	Module 		: saved_game_wrapper.cpp
//	Created 	: 21.02.2006
//  Modified 	: 21.02.2006
//	Author		: Dmitriy Iassenev
//	Description : saved game wrapper class
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "saved_game_wrapper.h"
#include "alife_time_manager.h"
#include "alife_object_registry.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "ai_space.h"
#include "game_graph.h"
#include "alife_simulator_header.h"
#include "alife_simulator.h"
#include "alife_spawn_registry.h"
#include "save_file.h"
#include "string_table.h"

extern LPCSTR alife_section;

LPCSTR CSavedGameWrapper::saved_game_full_name(LPCSTR saved_game_name, string_path& result)
{
	string_path temp;
	strconcat(sizeof(temp), temp, saved_game_name,SAVE_EXTENSION);
	FS.update_path(result, "$game_saves$", temp);
	return (result);
}

bool CSavedGameWrapper::saved_game_exist(LPCSTR saved_game_name)
{
	string_path file_name;
	return (!!FS.exist(saved_game_full_name(saved_game_name, file_name)));
}

// the layout and versions only (cheap, for save lists); a save of a newer ALIFE_VERSION is not valid either (it was:
// only older ones were refused). The parts' checksums and the data are checked when it is loaded (save_file::read).
bool CSavedGameWrapper::valid_saved_game(IReader& stream)
{
	return save_file::check_header(stream) == save_file::ok;
}

bool CSavedGameWrapper::valid_saved_game(LPCSTR saved_game_name)
{
	string_path file_name;
	if (!FS.exist(saved_game_full_name(saved_game_name, file_name)))
		return (false);

	IReader* stream = FS.r_open(file_name);
	bool result = valid_saved_game(*stream);
	FS.r_close(stream);
	return (result);
}

// all of the file; false when there is no such file
static bool read_saved_game(LPCSTR saved_game_name, save_file::result& r, u32& version)
{
	string_path file_name;
	IReader* stream = FS.exist(CSavedGameWrapper::saved_game_full_name(saved_game_name, file_name))
		                  ? FS.r_open(file_name)
		                  : nullptr;
	if (!stream)
		return false;
	void* data = nullptr;
	u32 size = 0;
	r = save_file::read(*stream, data, size, &version);
	FS.r_close(stream);
	xr_free(data);
	return true;
}

bool CSavedGameWrapper::readable_saved_game(LPCSTR saved_game_name, string256& why)
{
	save_file::result r = save_file::not_a_save;
	u32 version = 0;
	if (!read_saved_game(saved_game_name, r, version))
	{
		xr_strcpy(why, "no such file");
		return false;
	}
	save_file::describe(r, version, why);
	return r == save_file::ok;
}

LPCSTR CSavedGameWrapper::saved_game_problem(LPCSTR saved_game_name)
{
	static string512 text;
	save_file::result r = save_file::not_a_save;
	u32 version = 0;
	string256 why;
	if (!read_saved_game(saved_game_name, r, version))
	{
		Msg("! Cannot find saved game %s", saved_game_name);
		xr_strcpy(text, *CStringTable().translate("st_save_not_found"));
		return text;
	}
	if (r == save_file::ok)
		return "";
	Msg("! Cannot load saved game %s: %s", saved_game_name, save_file::describe(r, version, why));
	switch (r)
	{
	case save_file::not_a_save: xr_strcpy(text, *CStringTable().translate("st_save_not_a_save")); break;
	case save_file::old_version:
		xr_sprintf(text, *CStringTable().translate("st_save_old_version"), version, ALIFE_VERSION);
		break;
	case save_file::new_version:
		xr_sprintf(text, *CStringTable().translate("st_save_new_version"), version, ALIFE_VERSION);
		break;
	default: xr_strcpy(text, *CStringTable().translate("st_save_damaged")); break;
	}
	return text;
}

static bool spawn_guid_matches(IReader& spawn, const xrGUID& guid)
{
	IReader* header = spawn.open_chunk(0);
	if (!header)
		return false;
	header->r_u32();
	xrGUID spawn_guid{};
	header->r(&spawn_guid, sizeof(spawn_guid));
	header->close();
	return spawn_guid == guid;
}

static IReader* open_pack_with_guid(const xrGUID& guid)
{
	FS_FileSet files;
	FS.file_list(files, "$game_spawn$", FS_ListFiles, "*.spawn");
	for (const auto& file : files)
	{
		if (strchr(file.name.c_str(), '\\'))
			continue;
		IReader* spawn = FS.r_open("$game_spawn$", file.name.c_str());
		if (!spawn)
			continue;
		if (spawn_guid_matches(*spawn, guid))
			return spawn;
		FS.r_close(spawn);
	}
	return nullptr;
}

CSavedGameWrapper::CSavedGameWrapper(LPCSTR saved_game_name)
{
	string_path file_name;
	saved_game_full_name(saved_game_name, file_name);
	R_ASSERT3(FS.exist(file_name), "There is no saved game ", file_name);

	IReader* stream = FS.r_open(file_name);
	void* source_data = nullptr;
	u32 source_count = 0;
	if (save_file::read(*stream, source_data, source_count) != save_file::ok)
	{
		FS.r_close(stream);
		CALifeTimeManager time_manager(alife_section);
		m_game_time = time_manager.game_time();
		m_actor_health = 1.f;
		m_level_id = _LEVEL_ID(-1);
		m_level_name = "";
		return;
	}
	FS.r_close(stream);

	IReader reader(source_data, source_count);

	{
		CALifeTimeManager time_manager(alife_section);
		time_manager.load(reader);
		m_game_time = time_manager.game_time();
	}

	{
		R_ASSERT2(reader.find_chunk(OBJECT_CHUNK_DATA), "Can't find chunk OBJECT_CHUNK_DATA!");
		u32 count = reader.r_u32();
		VERIFY(count > 0);
		CSE_ALifeDynamicObject* object = CALifeObjectRegistry::get_object(reader);
		VERIFY(object->ID == 0);
		auto* actor = smart_cast<CSE_ALifeCreatureActor*>(object);
		VERIFY(actor);

		m_actor_health = actor->get_health();

		IReader* chunk = reader.open_chunk(SPAWN_CHUNK_DATA);
		R_ASSERT2(chunk, "Spawn version mismatch - REBUILD SPAWN!");

		string_path spawn_file_name;
		xrGUID save_guid{};
		bool level_known = false;
		{
			IReader* sub_chunk = chunk->open_chunk(0);
			if (!sub_chunk)
			{
				chunk->close();
				F_entity_Destroy(object);
				m_level_id = _LEVEL_ID(-1);
				m_level_name = "";
				return;
			}
			sub_chunk->r_stringZ(spawn_file_name, sizeof(spawn_file_name));
			sub_chunk->r(&save_guid, sizeof(save_guid));
			// saves written with level packs carry the level after the spawn GUID
			if (sub_chunk->elapsed() > 0)
			{
				m_level_id = sub_chunk->r_u8();
				sub_chunk->r_stringZ(m_level_name);
				level_known = true;
			}
			sub_chunk->close();
		}

		chunk->close();

		if (level_known)
		{
			F_entity_Destroy(object);
			xr_free(source_data);
			return;
		}

		if (!FS.exist(file_name, "$game_spawn$", spawn_file_name, ".spawn"))
		{
			F_entity_Destroy(object);
			m_level_id = _LEVEL_ID(-1);
			m_level_name = "";
			return;
		}

		IReader* spawn = NULL;
		bool b_destroy_spawn = true;
		if (ai().get_alife() && ai().alife().spawns().get_spawn_name() == spawn_file_name)
		{
			spawn = ai().alife().spawns().get_spawn_file();
			b_destroy_spawn = false;
		}
		else
			spawn = FS.r_open(file_name);

		if (!spawn)
		{
			F_entity_Destroy(object);
			m_level_id = _LEVEL_ID(-1);
			m_level_name = "";
			return;
		}

		// a save made with a level pack's own all.spawn (spawn_packs.h) numbers vertices by that file, not by this one
		if (!spawn_guid_matches(*spawn, save_guid))
		{
			if (b_destroy_spawn)
				FS.r_close(spawn);
			b_destroy_spawn = true;
			spawn = open_pack_with_guid(save_guid);
			if (!spawn)
			{
				F_entity_Destroy(object);
				m_level_id = _LEVEL_ID(-1);
				m_level_name = "";
				return;
			}
		}

		chunk = spawn->open_chunk(4);
		if (!chunk)
		{
			F_entity_Destroy(object);
			if (b_destroy_spawn)
				FS.r_close(spawn);
			m_level_id = _LEVEL_ID(-1);
			m_level_name = "";
			return;
		}

		{
			CGameGraph graph(*chunk);
			if (graph.valid_vertex_id(object->m_tGraphID))
			{
				m_level_id = graph.vertex(object->m_tGraphID)->level_id();
				m_level_name = graph.header().level(m_level_id).name();
			}
			else
			{
				m_level_id = _LEVEL_ID(-1);
				m_level_name = "";
			}
		}

		chunk->close();
		if (b_destroy_spawn)
			FS.r_close(spawn);
		F_entity_Destroy(object);
	}

	xr_free(source_data);
}
