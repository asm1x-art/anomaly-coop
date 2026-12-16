////////////////////////////////////////////////////////////////////////////
//	Module 		: alife_storage_manager.cpp
//	Created 	: 25.12.2002
//  Modified 	: 12.05.2004
//	Author		: Dmitriy Iassenev
//	Description : ALife Simulator storage manager
////////////////////////////////////////////////////////////////////////////

#include "stdafx.h"
#include "../xrCore/load_timer.h"
#include "alife_storage_manager.h"
#include "alife_simulator_header.h"
#include "alife_time_manager.h"
#include "alife_spawn_registry.h"
#include "alife_object_registry.h"
#include "alife_graph_registry.h"
#include "alife_group_registry.h"
#include "alife_registry_container.h"
#include "xrserver.h"
#include "level.h"
#include "../xrEngine/x_ray.h"
#include "saved_game_wrapper.h"
#include "string_table.h"
#include "../xrEngine/igame_persistent.h"
#include "autosave_manager.h"
#include "save_file.h"
//Alundaio
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
#include "pch_script.h"
#include "../../xrServerEntities/script_engine.h"
#include "coop/coop_save.h"
#endif
//-Alundaio

extern XRCORE_API string_path g_bug_report_file;

using namespace ALife;
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
 //Alundaio
#endif

extern string_path g_last_saved_game;

CALifeStorageManager::~CALifeStorageManager()
{
	*g_last_saved_game = 0;
}

void CALifeStorageManager::save(LPCSTR save_name_no_check, bool update_name)
{
	PROF_EVENT();
	LPCSTR game_saves_path = FS.get_path("$game_saves$")->m_Path;

	string_path save_name;
	strncpy_s(save_name, sizeof(save_name), save_name_no_check,
	          sizeof(save_name) - 5 - xr_strlen(SAVE_EXTENSION) - xr_strlen(game_saves_path));

	xr_strcpy(g_last_saved_game, save_name);

	string_path save;
	xr_strcpy(save, m_save_name);
	if (save_name)
	{
		strconcat(sizeof(m_save_name), m_save_name, save_name, SAVE_EXTENSION);
	}
	else
	{
		if (!xr_strlen(m_save_name))
		{
			Log("There is no file name specified!");
			return;
		}
	}

	//Alundaio: To get the savegame fname to make our own custom save states
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
	::luabind::functor<void> funct1;
	if (ai().script_engine().functor("alife_storage_manager.CALifeStorageManager_before_save", funct1))
		funct1((LPCSTR)m_save_name);
#endif
	//-Alundaio

	// the stream as before; the file around it (layout, parts, checksums) is save_file.h's
	CTimer timer;
	timer.Start();
	CMemoryWriter stream;
	xr_vector<save_file::cut> cuts;
	header().save(stream);
	time_manager().save(stream);
	cuts.push_back({stream.tell(), 0, true});
	spawns().save(stream);
	cuts.push_back({stream.tell(), 0, true});
	objects().save(stream, &cuts);
	cuts.push_back({stream.tell(), 0, true});
	registry().save(stream);
	const float stream_ms = timer.GetElapsed_sec() * 1000.f;

	string_path temp;
	FS.update_path(temp, "$game_saves$", m_save_name);
	IWriter* writer = FS.w_open(temp);
	u32 parts = 0;
	save_file::write(*writer, stream.pointer(), stream.size(), cuts, &parts);
	const u32 file_size = u32(writer->tell());
	FS.w_close(writer);
	Msg("* Game %s is successfully saved to file '%s' (%u bytes in %u part(s) from %u; %.0f ms: stream %.0f, file %.0f)",
		m_save_name, temp, file_size, parts, stream.size(), timer.GetElapsed_sec() * 1000.f, stream_ms,
		timer.GetElapsed_sec() * 1000.f - stream_ms);

	//Alundaio: To get the savegame fname to make our own custom save states
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
	::luabind::functor<void> funct2;
	if (ai().script_engine().functor("alife_storage_manager.CALifeStorageManager_save", funct2))
		funct2((LPCSTR)m_save_name);
#endif
	//-Alundaio
	coop::on_game_saved(m_save_name);

	if (!update_name)
		xr_strcpy(m_save_name, save);
}

void CALifeStorageManager::load(void* buffer, const u32& buffer_size, LPCSTR file_name)
{
	//Alundaio: So we can get the fname to make our own custom save states
#ifdef ENGINE_LUA_ALIFE_STORAGE_MANAGER_CALLBACKS
	::luabind::functor<void> funct;
	if (ai().script_engine().functor("alife_storage_manager.CALifeStorageManager_load", funct))
		funct(file_name);
#endif
	//-Alundaio
	coop::on_save_loading(file_name);

	IReader source(buffer, buffer_size);
	header().load(source);
	time_manager().load(source);
	{
		LOAD_TIMER("alife: spawns (all.spawn + overlays)");
		spawns().load(source, file_name);
	}
	{
		LOAD_TIMER("alife: graph on_load");
		graph().on_load();
	}
	{
		LOAD_TIMER("alife: objects from the save");
		objects().load(source);
	}
	coop::on_world_objects_loaded();
	spawns().remap_legacy(objects().objects());

	VERIFY(can_register_objects());
	can_register_objects(false);
	CALifeObjectRegistry::OBJECT_REGISTRY::iterator B = objects().objects().begin();
	CALifeObjectRegistry::OBJECT_REGISTRY::iterator E = objects().objects().end();
	CALifeObjectRegistry::OBJECT_REGISTRY::iterator I;
	load_timer* t_reg = xr_new<load_timer>("alife: register objects + registries");
	for (I = B; I != E; ++I)
	{
		ALife::_OBJECT_ID id = (*I).second->ID;
		(*I).second->ID = server().PerformIDgen(id);
		VERIFY(id == (*I).second->ID);
		register_object((*I).second, false);
	}

	registry().load(source);

	can_register_objects(true);

	xr_delete(t_reg);
	{
		LOAD_TIMER("alife: on_register (scripts)");
		for (I = B; I != E; ++I)
			(*I).second->on_register();
	}

	if (!g_pGameLevel)
		return;

	Level().autosave_manager().on_game_loaded();
}

bool CALifeStorageManager::load(LPCSTR save_name_no_check)
{
	LPCSTR game_saves_path = FS.get_path("$game_saves$")->m_Path;

	string_path save_name;
	strncpy_s(save_name, sizeof(save_name), save_name_no_check,
	          sizeof(save_name) - 5 - xr_strlen(SAVE_EXTENSION) - xr_strlen(game_saves_path));

	CTimer timer;
	timer.Start();

	string_path save;
	xr_strcpy(save, m_save_name);
	if (!save_name)
	{
		if (!xr_strlen(m_save_name))
			R_ASSERT2(false, "There is no file name specified!");
	}
	else
	{
		strconcat(sizeof(m_save_name), m_save_name, save_name, SAVE_EXTENSION);
	}
	string_path file_name;
	FS.update_path(file_name, "$game_saves$", m_save_name);

	xr_strcpy(g_last_saved_game, save_name);
	xr_strcpy(g_bug_report_file, file_name);

	IReader* stream;
	stream = FS.r_open(file_name);
	if (!stream)
	{
		Msg("* Cannot find saved game %s", file_name);
		xr_strcpy(m_save_name, save);
		return (false);
	}

	// the whole file is checked (layout, versions, checksums, decompression) before the world goes: a save this
	// build cannot read ends the game with the reason, it is never half loaded
	void* source_data = nullptr;
	u32 source_count = 0;
	u32 save_version = 0;
	save_file::result read_result;
	{
		LOAD_TIMER("alife: read + decompress the save");
		read_result = save_file::read(*stream, source_data, source_count, &save_version);
	}
	FS.r_close(stream);
	string256 why;
	CHECK_OR_EXIT(read_result == save_file::ok,
	              make_string("%s\nCannot load the saved game: %s", file_name, save_file::describe(read_result, save_version, why)));
	/*
		string512					temp;
		strconcat					(sizeof(temp),temp,CStringTable().translate("st_loading_saved_game").c_str()," \"",save_name,SAVE_EXTENSION,"\"");
		g_pGamePersistent->LoadTitle(temp);
	*/
	g_pGamePersistent->LoadTitle();

	{
		LOAD_TIMER("alife: unload + reload");
		unload();
		reload(m_section);
	}

	load(source_data, source_count, file_name);
	xr_free(source_data);

	{
		LOAD_TIMER("alife: groups + coop after load");
		groups().on_after_game_load();
		coop::on_world_loaded();
	}

	VERIFY(graph().actor());

	Msg("* Game %s is successfully loaded from file '%s' (%.3fs)", save_name, file_name, timer.GetElapsed_sec());

	return (true);
}

void CALifeStorageManager::save(NET_Packet& net_packet)
{
	PROF_EVENT();
	prepare_objects_for_save();

	shared_str game_name;
	net_packet.r_stringZ(game_name);
	save(*game_name, !!net_packet.r_u8());
}

void CALifeStorageManager::prepare_objects_for_save()
{
	PROF_EVENT();
	Level().ClientSend();
	Level().ClientSave();
}
