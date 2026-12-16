#pragma once

// Object id ownership. The server leases whole id generator blocks (256 ids each) to clients,
// and a client creates new objects only with ids from its own blocks, so two clients can never
// give the same id to different objects, even when their worlds have drifted apart.

class xrServer;
class NET_Packet;

namespace coop
{
	// xrServer::PerformIDgen asks here first for a brand new id; OBJECT_ID_NONE means "use the normal generator"
	xr_object_id allocate_id(xrServer& server);

	void on_id_block_granted(NET_Packet& P);
	void update_id_blocks(); // per frame: keeps a reserve of free ids by asking for more blocks
	void want_new_character_ids(); // a new character's first entry: a bigger reserve ([coop_ids] new_character_ids)
	void reset_id_blocks();  // on disconnect
	void print_id_status();
	// The world's journal spawns these ids when it is replayed: none of them is handed out before that. After a
	// world reload (a lone death) our blocks look free where our own earlier things are still to be replayed.
	void hold_for_journal(xr_object_id id);
	void release_journal_hold();
}
