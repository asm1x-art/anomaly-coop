#pragma once

// World state replication between co-op clients.
// Every client runs a full local A-Life; changes are mirrored by object id,
// so all clients must start from the same world (same save).

class CSE_ALifeCreatureAbstract;
class CSE_ALifeInventoryItem;
class CSE_ALifeDynamicObject;
class CSE_Abstract;
class CEntity;
class NET_Packet;
class IReader;

namespace coop
{
	// called from CSE_ALifeCreatureAbstract::on_death, online and offline deaths alike
	void on_creature_death(CSE_ALifeCreatureAbstract* victim, CSE_Abstract* killer);
	// another game's death of a creature offline here is being applied: its body stays (coop_sync.script)
	bool is_dying_remotely(xr_object_id id);
	// per frame: a body of a death we sent lies still, the others are told where (eBodyRest)
	void update_bodies();
	void update_releases(); // per frame: releases waiting for their object to be made on our side
	void apply_body_rest(NET_Packet& P); // M_ACTOR_ACTION eBodyRest
	// A vehicle destroyed in our game (CCar::Die, CHelicopter::DieHelicopter): the others' copy goes too. Not
	// a creature, so it goes as an M_ENTITY_DEATH without a body place; is_dying_remotely is true for it
	// until its death here.
	void on_vehicle_death(CEntity* vehicle);
	// Our things as they are now (condition, upgrades, ammo, addons, uses left): moves carry only where an item went,
	// so the others' copies (our shadow in their worlds, the master's save) kept the state it was shared with.
	void send_inventory_states(); // all we carry: with our progress, at every save and on the way out
	void apply_object_state(NET_Packet& P); // M_OBJECT_STATE
	void write_item_state(NET_Packet& P, CSE_ALifeDynamicObject* object); // as M_OBJECT_STATE carries it
	// An item no player holds, as our game has it (a body's loot this game decided, coop_items.script): to the others,
	// who take it whether the item is online there or not. False for one only we have, or none.
	bool send_world_item_state(xr_object_id id);
	// The modular scope on a weapon with a scope and no index for it (CWeapon::net_Spawn): the one kept with it (se var
	// "scope", coop_items.script), else one of 1..count-1 by its id and section: the same in every game, every load.
	u8 weapon_scope(xr_object_id id, LPCSTR section, u32 count);
	// The things of a save our character went back to (M_SNAPSHOT_THINGS: u16 count, u16 size and the state of each),
	// once the world is loaded and its journal replayed: one on us gets its state back; one somewhere else in the
	// world now (with a player, on the ground, in a box) stays there, never twice; one the world doesn't have any more
	// (used up, eaten) is made again, on us. After the things, where we took things from since that save (M_TAKEN):
	// one of those on us, not in the save, goes back to its holder (a box, a body, a trader) if the world still has
	// it, or onto the ground where it lay or its holder stood. What has no such entry (made, given) stays with us.
	// made: the ones made again, returned: the ones gone back, for the others once the level runs.
	void restore_things(IReader& things, xr_vector<xr_object_id>& made, xr_vector<xr_object_id>& returned);
	// a thing's place as the world has it now (on a holder, on the ground) to the others (M_ITEM_PARENT)
	void send_item_place(xr_object_id id);
	// called from CALifeGraphRegistry::attach / detach, which every A-Life parent change goes through
	void on_item_attached(CSE_Abstract& parent, CSE_ALifeInventoryItem* item);
	void on_item_detached(CSE_Abstract& parent, CSE_ALifeInventoryItem* item, u16 game_vertex_id);
	// called from CALifeSimulatorBase::release for the released object itself, not for its children
	void on_object_released(CSE_Abstract* object);
	// a release of something already gone here, to the others (and the server's journal)
	void send_release(xr_object_id id, LPCSTR section);
	// called from CALifeSimulatorBase::register_object, which every new A-Life object goes through
	void on_object_registered(CSE_ALifeDynamicObject* object);

	// a level is running: world changes can be applied and sent (not while loading or tearing down)
	bool world_ready();
	// A load of a save on the level that runs (CGamePersistent eQuickLoad: a world gone back to a save) removes the
	// level's objects with bReady still true: the actor's whole inventory gets detached, and was sent as dropped on
	// the ground. Between on and off nothing is sent; world_ready() is false.
	void set_removing_objects(bool on);
	// CALifeSwitchManager::remove_online: an object going offline here. Its server destroys it (Perform_destroy
	// rejects each thing it holds: "to the ground") and puts its things back on it offline ("back to the holder").
	// Sent, a game where it is still online dropped its things for real at the first and skipped the second: an NPC
	// going offline in one game lost its weapon and PDA in another. Between begin and end no thing's move is sent.
	void begin_switch_offline();
	void end_switch_offline();

	// sends an object to the others as a whole, as when our actor takes something new
	void share_object(CSE_ALifeDynamicObject* object);
	// made here this session and not the others' yet (shared once our actor takes it, or share_local)
	bool is_local_object(xr_object_id id);
	// Lua: one of ours goes to the others now (a box's loot the world gave us, coop_physics.script); false when it is
	// gone or theirs already
	bool share_local(xr_object_id id);
	// Lua: a shared object's state as our A-Life has it now goes to the others (M_OBJECT_STATE), for the copies offline
	// there: data a script sets after the spawn went (a helicopter's, utils_stpk.set_heli_data). False: none, or ours only
	bool send_object_state(xr_object_id id);
	// an item our actor carries goes to another player (trading): false when it can't
	bool give_item(xr_object_id id, u32 peer);

	// for Lua wrappers around Anomaly's world logic
	void begin_shared_spawns();
	void end_shared_spawns();

	// A player coming in gets the world's last save and the changes made since (the journal, M_JOURNAL): they are
	// replayed while the save loads, nothing online yet (coop_save.cpp on_world_loaded). Replaying what the save
	// already has changes nothing: an item where it should be stays, the dead don't die again.
	void replay_journal();
	// a message of the journal as it comes with the world: the ids it spawns are held until the replay (coop_ids.h)
	void note_journal_message(const u8* data, u32 size);

	// from other clients
	void apply_entity_death(NET_Packet& P);
	void apply_item_parent(NET_Packet& P);
	void apply_object_release(NET_Packet& P);
	void apply_object_spawn(NET_Packet& P);
}
