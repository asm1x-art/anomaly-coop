#pragma once

// Puppets: the other players on our level, drawn as their characters. A puppet is not a game object:
// no server entity, no physics, nothing the AI sees or bullets hit, only a model on the level with the
// outfit's look, the motions the player's own actor plays, and the item in hands.
// What each player looks like and does travels with its M_ACTOR_STATE (SLook, coop_net.h).

class NET_Packet;
class CWeapon;

namespace coop
{
	struct SLook;

	// M_ACTOR_ACTION: what a player's character, or an NPC its game runs, does. The server passes them to the games on
	// the sender's level only, but for the world's kinds (eBodyRest, ePropRest, eGlassBreak, eHeliBreak: WORLD_ACTIONS in
	// coop-server/src/replication.js, by number): a new kind that changes the world goes on that list too
	enum EActorAction : u8
	{
		eShot,        // u8 shot flags (coop_puppet.cpp)
		eWeaponState, // u8 the weapon's new state (CWeapon/CHUDState), for its sounds
		eNpcShot,     // u32 NPC id: the authority's NPC fired (coop_npc.cpp)
		eBullets,     // a shot's bullets, from the player or the authority's NPC (coop_combat.cpp)
		eNpcHit,      // the authority's NPC flinched from a hit (coop_npc.cpp)
		eNpcSound,    // the authority's NPC said something or growled (coop_npc.cpp)
		eNpcWeaponState, // the authority's NPC reloads (coop_npc.cpp)
		eProjectile,  // a thrown grenade or a rocket in flight (coop_projectiles.cpp)
		eExplosion,   // something blew up (coop_projectiles.cpp)
		eBodyRest,    // u32 id, vec3, u16 game vertex, u32 level vertex: a body of a death we sent lies still (coop_world.cpp)
		ePropRest,    // u8 the world's, u32 id, stringZ section, its place and elements: a thing lies still (coop_props.cpp)
		eGlassBreak,  // u32 id, stringZ section: a pane broke (coop_props.cpp)
		eHeliShot,    // u32 helicopter id, u8 kind, its data: the authority's helicopter fired (coop_heli.cpp)
		eHeliBreak,   // u32 helicopter id, vec3: the authority's broke into pieces there, the world's (coop_heli.cpp)
	};

	// names of the actor motions a puppet can play (as SActorMotions makes them); the same list on every
	// client, so a motion travels as its index
	const xr_vector<shared_str>& puppet_motion_names();

	void write_look(NET_Packet& P); // our actor, after the rest of M_ACTOR_STATE
	// our player lies wounded (coop_death.script): the others see it lying, NPCs leave it be
	void set_downed(bool downed);
	bool is_downed(u32 peer); // a player lying wounded; peer may be my_id()
	// our player climbs onto a ledge (climb_rules.script): the actor has no such motion, so others see it climb as up a
	// ladder instead
	void set_climbing(bool climbing);
	void read_look(NET_Packet& P, SLook& look);

	// what our actor does, for the others' puppets of it (M_ACTOR_ACTION); weapon hooks
	void on_actor_shot(const CWeapon& weapon, bool launcher);
	void on_actor_weapon_state(const CWeapon& weapon, u32 state);
	void on_peer_action(u32 sender, NET_Packet& P);

	void update_puppets(); // per frame
	void clear_puppets();  // disconnect, level unload
}
