#include "stdafx.h"
#include "coop_npc.h"
#include "coop_net.h"
#include "coop_puppet.h"
#include "coop_combat.h"
#include "coop_world.h"
#include "coop_heli.h"
#include "Level.h"
#include "ai/stalker/ai_stalker.h"
#include "ai/monsters/basemonster/base_monster.h"
#include "stalker_movement_manager_smart_cover.h"
#include "sight_manager.h"
#include "sound_player.h"
#include "CharacterPhysicsSupport.h"
#include "PHMovementControl.h"
#include "Inventory.h"
#include "inventory_item.h"
#include "WeaponMagazined.h"
#include "ai_space.h"
#include "alife_simulator.h"
#include "alife_object_registry.h"
#include "level_graph.h"
#include "game_level_cross_table.h"
#include "game_graph.h"
#include "xrServer_Objects_ALife_Monsters.h"
#include "../Include/xrRender/KinematicsAnimated.h"

namespace coop
{
	static const u32 SEND_INTERVAL_MS = 100;
	static const u32 HOST_SEND_INTERVAL_MS = 1000; // nobody else here: only the host follows the stream, to know which
	                                               // squads we have online (squad_online_elsewhere)
	static const u32 HELI_ENTITY = u32(-1);  // the helicopters' block among the NPCs' (coop_heli.h)
	static const u32 BRING_RETRY_MS = 3000; // how often an NPC the authority has and we don't is moved to it
	static const u32 MAX_PER_PACKET = 100;
	static const u32 MAX_PARTS = 4;         // bone partitions streamed (stalkers have legs, torso, head)
	static const u32 NO_MOTION = u32(-1);
	static const xr_object_id NO_ITEM = OBJECT_ID_NONE;
	static const float SNAP_DISTANCE = 5.f;
	static const float FOLLOW_RATE = 12.f;
	static const float PUPPET_CAPSULE_SLACK = 0.01f; // a puppet's capsule is moved when it is this far off, m

	struct SNpcState
	{
		Fvector position;
		float heading;     // the model's: XFORM is rotateY(heading)
		SRotation body;    // movement().m_body.current
		SRotation head;    // a stalker's movement().m_head.current
		float health;      // so whoever runs the level next has it as wounded as it is
		bool aims;         // a stalker: how its spine, shoulders and head turn to its target (sight manager)
		bool sight_enabled;
		Fquaternion aim[3]; // spine, shoulder, head
		u32 motions[MAX_PARTS]; // MotionID::val of the strongest blend per partition: the same model everywhere
		float times[MAX_PARTS];  // how far into it, s: a monster plays one motion again and again from its start
		xr_object_id active_item;
		u32 received;      // Device.dwTimeContinual
	};

	struct SNpcPuppet
	{
		bool placed = false;
		Fvector position;
		float heading;
		Fquaternion aim[3];
		u32 replays = 0; // motions (re)started since the last coop_debug line
		u32 drives = 0;  // frames it was driven since then
	};

	static xr_map<xr_object_id, SNpcState> g_states;  // from the authority of our level, by NPC id
	static xr_map<xr_object_id, SNpcPuppet> g_puppets;
	static xr_set<xr_object_id> g_hidden;             // ours, not online in the authority's game
	static xr_map<xr_object_id, u32> g_brought;       // id -> when we last moved it to where the authority has it
	static bool g_puppet_level = false;      // puppet_level() as last seen, to notice it end
	static u32 g_last_send = 0;
	static bool g_remote_sound = false;      // playing a sound the authority sent
	static u32 g_last_stream = 0;            // when the authority's states last came

	// mod_system_coop.ltx [coop_net]
	struct SNetSettings
	{
		u32 npc_fresh_ms = 1000; // a state older than this: the authority no longer has that NPC online (the server
		                         // sends far ones every npc_far_ms of its server.cfg [net], 400 ms)
	};

	static const SNetSettings& net_settings()
	{
		static SNetSettings s;
		static bool loaded = false;
		if (!loaded && pSettings)
		{
			loaded = true;
			s.npc_fresh_ms = READ_IF_EXISTS(pSettings, r_u32, "coop_net", "npc_fresh_ms", s.npc_fresh_ms);
		}
		return s;
	}

	static CALifeSimulator& alife_rw()
	{
		return const_cast<CALifeSimulator&>(ai().alife());
	}

	static bool others_on_our_level()
	{
		const shared_str& level = Level().name();
		for (const auto& [id, peer] : peers())
			if (peer.level == level)
				return true;
		return false;
	}

	// the NPCs a game shows the authority's: stalkers and mutants, not players' stand-ins
	static CCustomMonster* as_npc(CObject* object)
	{
		CCustomMonster* npc = smart_cast<CCustomMonster*>(object);
		return npc && !is_proxy(npc) && (smart_cast<CAI_Stalker*>(npc) || smart_cast<CBaseMonster*>(npc)) ? npc : nullptr;
	}

	static bool fresh(const SNpcState& state)
	{
		return Device.dwTimeContinual - state.received < net_settings().npc_fresh_ms;
	}

	// another player runs our level: its NPCs are puppets here. Known from the level's first update on
	// (where the players are came while we were in the menu), so none of ours ever starts thinking.
	static bool puppet_level()
	{
		return is_connected() && g_pGameLevel && !is_authority(Level().name()) && others_on_our_level();
	}

	bool is_npc_puppet(const CCustomMonster* npc)
	{
		if (is_proxy(npc))
			return true; // a stand-in never thinks
		return npc->g_Alive() && as_npc(const_cast<CCustomMonster*>(npc)) && puppet_level();
	}

	// the other players on our level while we are its authority, as of this frame (update_npc_sync)
	static xr_vector<Fvector> g_others_here;

	float distance_to_others(const CCustomMonster* npc)
	{
		float distance = flt_max;
		if (is_connected())
			for (const Fvector& position : g_others_here)
				distance = _min(distance, position.distance_to(npc->Position()));
		return distance;
	}

	float distance_to_players(const Fvector& actor_position, const Fvector& position)
	{
		float distance = actor_position.distance_to(position);
		if (is_connected() && g_pGameLevel)
		{
			const shared_str& level = Level().name();
			for (const auto& [id, peer] : peers())
				if (peer.level == level)
					distance = _min(distance, peer.position.distance_to(position));
		}
		return distance;
	}

	// a motion id from the authority's game is ours only while both run the same world with the same models
	static bool has_motion(IKinematicsAnimated* K, MotionID motion)
	{
		if (motion.slot >= K->LL_MotionsSlotCount())
			return false;
		shared_motions& slot = const_cast<shared_motions&>(K->LL_MotionsSlot(motion.slot));
		return motion.idx < slot.motion_defs()->size();
	}

	static bool fading(const CBlend* blend)
	{
		return blend->blend_state() == CBlend::eFalloff;
	}

	// the blend that plays a motion on a partition, if one does. Something else may have replaced the one we
	// started: its own animation manager while it was no puppet for a moment.
	static CBlend* playing(IKinematicsAnimated* K, u16 part, MotionID motion)
	{
		for (u32 i = 0, n = K->LL_PartBlendsCount(part); i < n; ++i)
		{
			CBlend* blend = K->LL_PartBlend(part, i);
			if (blend && blend->channel == 0 && blend->motionID.val == motion.val && !fading(blend))
				return blend;
		}
		return nullptr;
	}

	static const float MOTION_DRIFT = 0.2f; // s a puppet's motion may be off the authority's before it's set right

	// The puppet's motion where the authority's is, now: it began at authority_time when the state was sent,
	// age seconds ago. A monster plays a motion that stops at its end again from the start, the same motion;
	// and an attack shows when the authority's does.
	static void keep_time(CBlend& blend, float authority_time, float age)
	{
		if (blend.timeTotal <= 0.f)
			return;
		float expected = authority_time + age * blend.speed;
		expected = blend.stop_at_end ? _min(expected, blend.timeTotal) : fmodf(expected, blend.timeTotal);
		float off = _abs(blend.timeCurrent - expected);
		if (!blend.stop_at_end)
			off = _min(off, blend.timeTotal - off); // a loop: the short way round
		if (off <= MOTION_DRIFT)
			return;
		blend.timeCurrent = expected;
		if (expected < blend.timeTotal)
			blend.playing = TRUE;
	}

	void place_puppet_capsule(CCustomMonster* npc, const Fvector& position)
	{
		CCharacterPhysicsSupport* physics = npc->character_physics_support();
		CPHMovementControl* control = physics ? physics->movement() : nullptr;
		if (!control || !control->CharacterExist())
			return;
		Fvector at;
		control->GetCharacterPosition(at);
		if (at.distance_to(position) > PUPPET_CAPSULE_SLACK)
			control->SetPosition(position);
		control->SetVelocity(0.f, 0.f, 0.f);
		if (control->IsCharacterEnabled())
			control->DisableCharacter();
	}

	bool drive_npc_puppet(CCustomMonster* npc, Fvector& position, float& model_yaw, SRotation& torso)
	{
		if (is_proxy(npc))
			return drive_proxy(npc, position, model_yaw, torso);
		if (!is_npc_puppet(npc))
			return false;

		auto it = g_states.find(npc->ID());
		if (it == g_states.end() || !fresh(it->second))
		{
			// nothing from the authority (yet): it stands as it is, thinking nothing
			if (IKinematicsAnimated* K = smart_cast<IKinematicsAnimated*>(npc->Visual()))
				K->UpdateTracks();
			position = npc->Position();
			const Fmatrix& X = npc->XFORM();
			model_yaw = atan2f(X.k.x, X.k.z);
			torso.yaw = model_yaw;
			torso.pitch = torso.roll = 0.f;
			return true;
		}
		const SNpcState& state = it->second;
		SNpcPuppet& puppet = g_puppets[npc->ID()];
		++puppet.drives;

		if (!puppet.placed || puppet.position.distance_to(state.position) > SNAP_DISTANCE)
		{
			puppet.position = state.position;
			puppet.heading = state.heading;
			for (u32 i = 0; i < 3; ++i)
				puppet.aim[i] = state.aim[i];
			puppet.placed = true;
		}
		const float k = _min(1.f, Device.fTimeDelta * FOLLOW_RATE);
		puppet.position.lerp(puppet.position, state.position, k);
		puppet.heading = angle_lerp(puppet.heading, state.heading, k);

		position = puppet.position;
		model_yaw = puppet.heading;
		torso.yaw = puppet.heading;
		torso.pitch = torso.roll = 0.f;
		npc->XFORM().rotateY(puppet.heading);
		npc->XFORM().translate_over(puppet.position);
		// the character capsule follows, or the player bumps into where it was
		place_puppet_capsule(npc, puppet.position);

		npc->movement().m_body.current = npc->movement().m_body.target = state.body;
		npc->SetfHealth(state.health);
		if (CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(npc))
		{
			stalker->movement().m_head.target = state.head; // its sight manager turns the head there
			if (state.aims)
			{
				// its bone callbacks turn spine, shoulders and head by these, as its own aiming would
				Fmatrix aim[3];
				for (u32 i = 0; i < 3; ++i)
				{
					puppet.aim[i].slerp(puppet.aim[i], state.aim[i], k);
					aim[i].rotation(puppet.aim[i]);
				}
				stalker->sight().coop_set_rotations(aim[0], aim[1], aim[2]);
				stalker->sight().enable(state.sight_enabled);
			}

			// its own trigger finger is off (no object handler): a burst it had started must end here,
			// the authority's shots come as eNpcShot
			if (CWeaponMagazined* weapon = smart_cast<CWeaponMagazined*>(stalker->inventory().ActiveItem()))
				if (weapon->GetState() == CWeapon::eFire || weapon->GetState() == CWeapon::eFire2)
					weapon->FireEnd();

			CInventoryItem* active = stalker->inventory().ActiveItem();
			const xr_object_id active_id = active ? active->object().ID() : NO_ITEM;
			if (active_id != state.active_item)
			{
				CInventoryItem* item = state.active_item != NO_ITEM ?
					smart_cast<CInventoryItem*>(Level().Objects.net_Find(state.active_item)) : nullptr;
				if (!item)
					stalker->inventory().Activate(NO_ACTIVE_SLOT);
				else if (item->object().H_Parent() == stalker)
				{
					// in the authority's game it went from the ruck to its slot first (CObjectActionShow), the one
					// there put into the ruck; here it may still be in the ruck: the same. CurrSlot() alone can't
					// tell: the ruck keeps the slot it had last, and activating that put the slot's item in hands
					if (item->CurrPlace() != eItemPlaceSlot && item->BaseSlot() != NO_ACTIVE_SLOT)
					{
						if (CInventoryItem* slot_item = stalker->inventory().ItemFromSlot(item->BaseSlot()))
							stalker->inventory().Ruck(slot_item);
						stalker->inventory().Slot(item->BaseSlot(), item);
					}
					if (item->CurrPlace() == eItemPlaceSlot)
						stalker->inventory().Activate(item->CurrSlot());
				}
			}
		}

		if (IKinematicsAnimated* K = smart_cast<IKinematicsAnimated*>(npc->Visual()))
		{
			const u16 parts = u16(_min(u32(K->partitions().count()), MAX_PARTS));
			for (u16 part = 0; part < parts; ++part)
			{
				if (state.motions[part] == NO_MOTION)
					continue;
				MotionID motion;
				motion.val = state.motions[part];
				if (!has_motion(K, motion))
					continue;
				CBlend* blend = playing(K, part, motion);
				if (!blend)
				{
					// speed given: through IKinematicsAnimated it defaults to 0 (CKinematicsAnimated's to 1), and a
					// motion at speed 0 stands still on its first frame
					blend = K->PlayCycle(part, motion, TRUE, nullptr, nullptr, 0, 1.f);
					++puppet.replays;
				}
				if (blend)
					keep_time(*blend, state.times[part], float(Device.dwTimeContinual - state.received) / 1000.f);
			}
			// the NPC's own animation manager, which moves its motions on, is off
			K->UpdateTracks();
		}
		return true;
	}

	//------------------------------------------------------------------------------------------------
	// The authority's side

	// The motion a partition plays, for the puppets: channel 0 only (hit reactions, character_hit_animations,
	// go on top in other channels); one fading out loses to one coming in, the one the puppet is to play.
	static CBlend* sent_blend(IKinematicsAnimated* K, u32 part)
	{
		CBlend* strongest = nullptr;
		for (u32 i = 0, n = K->LL_PartBlendsCount(part); i < n; ++i)
		{
			CBlend* blend = K->LL_PartBlend(part, i);
			if (!blend || blend->channel != 0)
				continue;
			if (!strongest || (fading(strongest) && !fading(blend)) ||
			    (fading(strongest) == fading(blend) && blend->blendAmount > strongest->blendAmount))
				strongest = blend;
		}
		return strongest;
	}

	static u32 sent_motion(IKinematicsAnimated* K, u32 part)
	{
		const CBlend* blend = sent_blend(K, part);
		return blend ? blend->motionID.val : NO_MOTION;
	}

	// 16 bits for what needs no more: the model's heading (wraps, read through angle_lerp) and the aim quaternions'
	// components (-1..1, normalised again when read): 26 bytes less per stalker, and fewer words change in a fight
	static void w_angle16(NET_Packet& P, float a)
	{
		P.w_s16(s16(iFloor(angle_normalize_signed(a) / PI * 32767.f + .5f)));
	}

	static float r_angle16(NET_Packet& P)
	{
		return float(P.r_s16()) * PI / 32767.f;
	}

	static void w_unit16(NET_Packet& P, float v)
	{
		P.w_s16(s16(iFloor(clampr(v, -1.f, 1.f) * 32767.f + .5f)));
	}

	static float r_unit16(NET_Packet& P)
	{
		return float(P.r_s16()) / 32767.f;
	}

	// an NPC's state, its block in M_NPC_STATES: where it is first (the server sends the NPCs near a player more often)
	static void write_state(NET_Packet& P, CCustomMonster* npc)
	{
		P.w_vec3(npc->Position());
		const Fmatrix& X = npc->XFORM();
		w_angle16(P, atan2f(X.k.x, X.k.z));
		const SRotation& body = npc->movement().m_body.current;
		P.w_float(body.yaw);
		P.w_float(body.pitch);
		CAI_Stalker* stalker = smart_cast<CAI_Stalker*>(npc);
		const SRotation& head = stalker ? stalker->movement().m_head.current : body;
		P.w_float(head.yaw);
		P.w_float(head.pitch);
		P.w_float(npc->GetfHealth());
		P.w_u8(stalker ? 1 : 0);
		if (stalker)
		{
			P.w_u8(stalker->sight().enabled() ? 1 : 0);
			const Fmatrix* aim[] = {&stalker->sight().current_spine_rotation(),
			                        &stalker->sight().current_shoulder_rotation(),
			                        &stalker->sight().current_head_rotation()};
			for (const Fmatrix* m : aim)
			{
				Fquaternion q;
				q.set(*m);
				w_unit16(P, q.x);
				w_unit16(P, q.y);
				w_unit16(P, q.z);
				w_unit16(P, q.w);
			}
		}

		IKinematicsAnimated* K = smart_cast<IKinematicsAnimated*>(npc->Visual());
		const u32 parts = K ? _min(u32(K->partitions().count()), MAX_PARTS) : 0;
		P.w_u8(u8(parts));
		for (u32 part = 0; part < parts; ++part)
		{
			const CBlend* blend = sent_blend(K, part);
			P.w_u32(blend ? blend->motionID.val : NO_MOTION);
			P.w_float(blend ? blend->timeCurrent : 0.f);
		}

		CInventoryItem* active = stalker ? stalker->inventory().ActiveItem() : nullptr;
		P.w_u32(active ? active->object().ID() : NO_ITEM);
	}

	static void send_states(u32 interval)
	{
		if (Device.dwTimeContinual - g_last_send < interval)
			return;
		g_last_send = Device.dwTimeContinual;

		xr_vector<CCustomMonster*> npcs;
		for (u32 i = 0, n = Level().Objects.o_count(); i < n; ++i)
		{
			CCustomMonster* npc = as_npc(Level().Objects.o_get_by_iterator(i));
			if (npc && npc->g_Alive() && !npc->getDestroy())
				npcs.push_back(npc);
		}

		// the level's helicopters (coop_heli.h), a block of their own after the NPCs'; nothing at all to say: nothing
		// is sent
		NET_Packet helis;
		helis.write_start();
		if (!write_heli_states(helis) && npcs.empty())
			return;

		// one snapshot, in as many parts as it takes; the server takes it as the level's NPCs once all are in
		static u16 snapshot = 0;
		++snapshot;
		const u32 blocks = u32(npcs.size()) + 1;
		const u32 parts = (blocks + MAX_PER_PACKET - 1) / MAX_PER_PACKET;
		for (u32 part = 0; part < parts; ++part)
		{
			const u32 first = part * MAX_PER_PACKET;
			const u32 count = _min(MAX_PER_PACKET, blocks - first);
			NET_Packet P;
			P.w_begin(M_NPC_STATES);
			P.w_stringZ(Level().name());
			P.w_u16(snapshot);
			P.w_u8(u8(part));
			P.w_u8(u8(parts));
			P.w_u16(u16(count));
			for (u32 i = first; i < first + count; ++i)
			{
				P.w_u32(i < npcs.size() ? npcs[i]->ID() : HELI_ENTITY);
				const u32 at = P.w_tell();
				P.w_u16(0);
				if (i < npcs.size())
					write_state(P, npcs[i]);
				else
					P.w(helis.B.data, helis.B.count);
				const u16 size = u16(P.w_tell() - at - sizeof(u16));
				P.w_seek(at, &size, sizeof(size));
			}
			send(P);
		}
	}

	void on_npc_shot(const CWeapon& weapon)
	{
		const CAI_Stalker* stalker = smart_cast<const CAI_Stalker*>(weapon.H_Parent());
		if (!stalker || !is_connected() || !g_pGameLevel || !is_authority(Level().name()))
			return;
		NET_Packet P;
		P.w_begin(M_ACTOR_ACTION);
		P.w_u8(eNpcShot);
		P.w_u32(stalker->ID());
		send(P);
	}

	//------------------------------------------------------------------------------------------------
	// Everybody else's side

	static void read_state(NET_Packet& P, SNpcState& state)
	{
		P.r_vec3(state.position);
		state.heading = r_angle16(P);
		state.body.yaw = P.r_float();
		state.body.pitch = P.r_float();
		state.body.roll = 0.f;
		state.head.yaw = P.r_float();
		state.head.pitch = P.r_float();
		state.head.roll = 0.f;
		state.health = P.r_float();
		state.aims = !!P.r_u8();
		if (state.aims)
		{
			state.sight_enabled = !!P.r_u8();
			for (Fquaternion& q : state.aim)
			{
				q.x = r_unit16(P);
				q.y = r_unit16(P);
				q.z = r_unit16(P);
				q.w = r_unit16(P);
				q.normalize();
			}
		}
		const u8 parts = P.r_u8();
		for (u32 part = 0; part < MAX_PARTS; ++part)
		{
			state.motions[part] = part < parts ? P.r_u32() : NO_MOTION;
			state.times[part] = part < parts ? P.r_float() : 0.f;
		}
		state.active_item = P.r_u32();
		state.received = Device.dwTimeContinual;
	}

	//------------------------------------------------------------------------------------------------
	// One offline world: the host's side of the squads

	// squads a player's game has online, by the squad: where a member of it was last seen in the stream
	struct SStreamedSquad
	{
		u32 seen; // Device.dwTimeContinual
		shared_str level;
		Fvector position;
	};
	static xr_map<xr_object_id, SStreamedSquad> g_streamed;
	static const u32 STREAM_GONE_MS = 3000;

	// an offline creature's health as another game has it; not a dead one's (deaths come as deaths)
	static bool take_health(CSE_ALifeCreatureAbstract* creature, float health)
	{
		if (!creature || creature->m_bOnline || !creature->g_Alive() || creature->get_killer_id() != u16(-1) ||
		    !(health > 0.f))
			return false;
		creature->set_health(_min(health, 1.f));
		return true;
	}

	static void note_streamed(const shared_str& level, xr_object_id id, NET_Packet& P)
	{
		SNpcState state;
		read_state(P, state);
		CSE_ALifeMonsterAbstract* npc = smart_cast<CSE_ALifeMonsterAbstract*>(ai().alife().objects().object(id, true));
		if (npc && npc->m_group_id != u16(-1))
			g_streamed[npc->m_group_id] = {Device.dwTimeContinual, level, state.position};
		// as wounded as it is there: the host's world (its saves, a player who comes in) and the squads' health it
		// tells the others (coop_squads.script) have it so
		take_health(npc, state.health);
	}

	bool set_offline_health(xr_object_id id, float health)
	{
		if (!ai().get_alife() || is_host())
			return false;
		return take_health(smart_cast<CSE_ALifeCreatureAbstract*>(ai().alife().objects().object(id, true)), health);
	}

	bool squad_online_elsewhere(xr_object_id squad_id)
	{
		auto it = g_streamed.find(squad_id);
		return it != g_streamed.end() && Device.dwTimeContinual - it->second.seen < STREAM_GONE_MS;
	}

	bool moves_offline_squad(const CSE_ALifeDynamicObject* squad)
	{
		if (squad->m_bOnline || !is_connected())
			return true;
		if (is_host())
			return !squad_online_elsewhere(squad->ID);
		return !host_runs_world();
	}

	// gone from the stream (offline in that game now): the host goes on with it from the game vertex of that level
	// nearest to where it was last seen
	static void take_on_squad(xr_object_id squad_id, const SStreamedSquad& seen)
	{
		CALifeSimulator& alife = const_cast<CALifeSimulator&>(ai().alife());
		CSE_ALifeOnlineOfflineGroup* squad = smart_cast<CSE_ALifeOnlineOfflineGroup*>(ai().alife().objects().object(squad_id, true));
		if (!squad || squad->m_bOnline)
			return;
		const CGameGraph& graph = ai().game_graph();
		GameGraph::_GRAPH_ID best = GameGraph::_GRAPH_ID(-1);
		float best_distance = flt_max;
		for (GameGraph::_GRAPH_ID gvid = 0; gvid < graph.header().vertex_count(); ++gvid)
		{
			const CGameGraph::CVertex* vertex = graph.vertex(gvid);
			if (graph.header().level(vertex->level_id()).name() != seen.level)
				continue;
			const float distance = vertex->level_point().distance_to_sqr(seen.position);
			if (distance < best_distance)
			{
				best = gvid;
				best_distance = distance;
			}
		}
		if (best == GameGraph::_GRAPH_ID(-1))
			return;
		const CGameGraph::CVertex* vertex = graph.vertex(best);
		alife.teleport_object(squad_id, best, vertex->level_vertex_id(), vertex->level_point());
		for (const auto& member : squad->squad_members())
			alife.teleport_object(member.first, best, vertex->level_vertex_id(), vertex->level_point());
		if (debug_mode)
			Msg("[coop dbg] squad %s gone from the %s stream: the host goes on with it (game vertex %u)",
			    squad->name_replace(), seen.level.c_str(), best);
	}

	void update_host_squads()
	{
		if (!is_host() || !world_ready())
			return;
		for (auto it = g_streamed.begin(); it != g_streamed.end();)
		{
			if (Device.dwTimeContinual - it->second.seen < STREAM_GONE_MS)
			{
				++it;
				continue;
			}
			take_on_squad(it->first, it->second);
			it = g_streamed.erase(it);
		}
	}

	//------------------------------------------------------------------------------------------------

	static u32 g_early_states = 0; // came while the host's world loads (a restarted host: players stream on)

	// The NPCs' blocks as the server passed them on (M_NPC_REPL, coop-server/src/replication.js): each a full one, the
	// words changed since the one before, the same again, or gone. Kept per level, across level loads (the server
	// goes on from what it sent us), dropped with the connection.
	enum ENpcRecord : u8
	{
		eNpcFull,
		eNpcDelta,
		eNpcSame,
		eNpcGone,
	};

	struct SNpcBlock
	{
		u8 seq = 0; // up by one with every full and delta record: a delta is on top of seq - 1, a same one is seq
		xr_vector<u8> data;
	};

	static xr_map<shared_str, xr_map<u32, SNpcBlock>> g_blocks;
	static u32 g_repl_records = 0, g_repl_stale = 0; // coop_debug: records taken, records on a block we don't have

	// one record into blocks; the block as the authority has it now, or null (gone, or on a block we don't have: it
	// waits for the next full one); false: the message is broken, the rest of it is left
	static bool take_record(NET_Packet& P, xr_map<u32, SNpcBlock>& blocks, u32 id, u8 kind, u8 seq, SNpcBlock*& block)
	{
		block = nullptr;
		auto it = blocks.find(id);
		switch (kind)
		{
		case eNpcFull:
		{
			const u16 size = P.r_u16();
			if (size > P.r_elapsed())
				return false;
			SNpcBlock& b = blocks[id];
			b.seq = seq;
			b.data.resize(size);
			if (size)
				P.r(b.data.data(), size);
			block = &b;
			return true;
		}
		case eNpcDelta:
		{
			const u16 size = P.r_u16();
			const u32 words = (u32(size) + 3) / 4;
			u8 mask[512];
			const u32 mask_size = (words + 7) / 8;
			if (mask_size > sizeof(mask) || mask_size > P.r_elapsed())
				return false;
			P.r(mask, mask_size);
			const bool ours = it != blocks.end() && it->second.data.size() == size && it->second.seq == u8(seq - 1);
			for (u32 w = 0; w < words; ++w)
			{
				if (!(mask[w / 8] & (1 << (w % 8))))
					continue;
				const u32 len = _min(u32(4), u32(size) - w * 4);
				if (len > P.r_elapsed())
					return false;
				if (ours)
					P.r(it->second.data.data() + w * 4, len);
				else
					P.r_advance(len);
			}
			if (!ours)
			{
				++g_repl_stale;
				return true;
			}
			it->second.seq = seq;
			block = &it->second;
			return true;
		}
		case eNpcSame:
			if (it == blocks.end() || it->second.seq != seq)
				++g_repl_stale;
			else
				block = &it->second;
			return true;
		case eNpcGone:
			if (it != blocks.end())
				blocks.erase(it);
			return true;
		}
		return false;
	}

	void on_npc_repl(NET_Packet& P)
	{
		shared_str level;
		P.r_stringZ(level);
		const bool host = is_host();
		if (host && !world_ready())
		{
			// no A-Life yet to look the squads up in; the server goes on from what it sent: keep the blocks
			if (!g_early_states++ && debug_mode)
				Msg("[coop dbg] NPC states before our world is up: kept, not looked at until it is");
		}
		else if (host && g_early_states)
		{
			if (debug_mode)
				Msg("[coop dbg] world up: %u NPC state message(s) came while it loaded", g_early_states);
			g_early_states = 0;
		}
		// the level's authority runs its NPCs here; we may have been it a moment ago
		const bool ours = !host && g_pGameLevel && level == Level().name() && !is_authority(level);
		const bool look = ours || (host && world_ready());
		if (ours)
			g_last_stream = Device.dwTimeContinual;

		xr_map<u32, SNpcBlock>& blocks = g_blocks[level];
		for (u16 count = P.r_u16(); count; --count)
		{
			if (P.r_elapsed() < 6)
				break;
			const u32 id = P.r_u32();
			const u8 kind = P.r_u8();
			const u8 seq = P.r_u8();
			SNpcBlock* block;
			if (!take_record(P, blocks, id, kind, seq, block))
			{
				Msg("! [coop] a broken NPC message for %s: the rest of it is left", level.c_str());
				break;
			}
			++g_repl_records;
			if (kind == eNpcGone && ours && id != HELI_ENTITY)
				g_states.erase(xr_object_id(id)); // not online in the authority's game any more
			if (!block || !look)
				continue;
			NET_Packet S;
			S.construct(block->data.data(), u32(block->data.size()));
			S.r_pos = 0;
			if (id == HELI_ENTITY)
			{
				if (ours)
					read_heli_states(S);
			}
			else if (host)
				note_streamed(level, xr_object_id(id), S);
			else
				read_state(S, g_states[xr_object_id(id)]);
		}

		static u32 last = 0;
		if (debug_mode && Device.dwTimeContinual - last >= 5000)
		{
			last = Device.dwTimeContinual;
			Msg("[coop dbg] NPC replication: %u records in 5 s, %u on a block we don't have (they wait for a full one)",
			    g_repl_records, g_repl_stale);
			g_repl_records = g_repl_stale = 0;
		}
	}

	static void set_hidden(CCustomMonster* npc, bool hidden)
	{
		if (hidden == !!g_hidden.count(npc->ID()))
			return;
		if (hidden)
			g_hidden.insert(npc->ID());
		else
			g_hidden.erase(npc->ID());
		npc->setVisible(!hidden);
		npc->setEnabled(!hidden); // bullets pass
	}

	// The authority has it online and we don't: it is somewhere else in our A-Life (squads move apart
	// offline in each game). Its squad goes where the authority has it; our A-Life brings it online.
	static void bring_online(xr_object_id id, const SNpcState& state)
	{
		u32& last = g_brought[id];
		if (last && Device.dwTimeContinual - last < BRING_RETRY_MS)
			return;
		last = Device.dwTimeContinual;

		CSE_ALifeDynamicObject* object = ai().alife().objects().object(id, true);
		CSE_ALifeMonsterAbstract* monster = smart_cast<CSE_ALifeMonsterAbstract*>(object);
		if (!monster || object->m_bOnline || !monster->g_Alive())
			return; // not a creature we have, or dead here (a death not heard of?)

		u32 level_vertex = ai().level_graph().vertex_id(state.position);
		if (!ai().level_graph().valid_vertex_id(level_vertex))
			level_vertex = ai().level_graph().vertex(u32(-1), state.position); // off the AI grid: the nearest
		const GameGraph::_GRAPH_ID game_vertex = ai().cross_table().vertex(level_vertex).game_vertex_id();

		CSE_ALifeOnlineOfflineGroup* squad = monster->m_group_id != OBJECT_ID_NONE ?
			smart_cast<CSE_ALifeOnlineOfflineGroup*>(ai().alife().objects().object(monster->m_group_id, true)) : nullptr;
		if (squad)
		{
			if (squad->m_bOnline)
				return; // the squad is here, this member not (yet)
			alife_rw().teleport_object(squad->ID, game_vertex, level_vertex, state.position);
			for (const auto& member : squad->squad_members())
				alife_rw().teleport_object(member.first, game_vertex, level_vertex, state.position);
		}
		else
			alife_rw().teleport_object(id, game_vertex, level_vertex, state.position);
		Msg("[coop] %s (id=%u) is online for the level's authority: moved here", object->name_replace(), id);
	}

	static void mirror_authority()
	{
		static u32 last = 0; // a walk over every object on the level: not every frame
		if (Device.dwTimeContinual - last < SEND_INTERVAL_MS)
			return;
		last = Device.dwTimeContinual;
		const bool stream = Device.dwTimeContinual - g_last_stream < net_settings().npc_fresh_ms;
		for (u32 i = 0, n = Level().Objects.o_count(); i < n; ++i)
		{
			CCustomMonster* npc = as_npc(Level().Objects.o_get_by_iterator(i));
			if (!npc)
				continue;
			if (!npc->g_Alive())
			{
				set_hidden(npc, false); // the authority sends no state of the dead: a body is seen where it fell
				continue;
			}
			auto it = g_states.find(npc->ID());
			// ours and not online for the authority: not in its world right now
			set_hidden(npc, stream && (it == g_states.end() || !fresh(it->second)));
		}

		for (const auto& [id, state] : g_states)
			if (fresh(state) && !Level().Objects.net_Find(id))
				bring_online(id, state);
	}

	static void show_all()
	{
		for (xr_object_id id : g_hidden)
			if (CObject* object = g_pGameLevel ? Level().Objects.net_Find(id) : nullptr)
			{
				object->setVisible(TRUE);
				object->setEnabled(TRUE);
			}
		g_hidden.clear();
	}

	// coop_debug 1: once a second, the NPC nearest to our actor as this game has it - a puppet or ours,
	// how old the authority's last state of it is, the motions it sends or sent, how many motions the puppet
	// (re)started meanwhile and the blends on its model (part:motion, a coming in / f fading out, amount)
	static void debug_nearest_npc()
	{
		static u32 last = 0;
		if (!debug_mode || !g_actor || Device.dwTimeContinual - last < 1000)
			return;
		last = Device.dwTimeContinual;
		CCustomMonster* nearest = nullptr;
		float best = 30.f;
		for (u32 i = 0, n = Level().Objects.o_count(); i < n; ++i)
		{
			CCustomMonster* npc = as_npc(Level().Objects.o_get_by_iterator(i));
			const float distance = npc && npc->g_Alive() ? npc->Position().distance_to(g_actor->Position()) : best;
			if (distance < best)
			{
				best = distance;
				nearest = npc;
			}
		}
		IKinematicsAnimated* K = nearest ? smart_cast<IKinematicsAnimated*>(nearest->Visual()) : nullptr;
		if (!K)
			return;
		const bool puppet = is_npc_puppet(nearest);
		u32 motions[MAX_PARTS];
		xr_string blends;
		for (u32 part = 0; part < MAX_PARTS; ++part)
		{
			motions[part] = part < K->partitions().count() ? sent_motion(K, part) : NO_MOTION;
			for (u32 i = 0, n = part < K->partitions().count() ? K->LL_PartBlendsCount(part) : 0; i < n; ++i)
				if (const CBlend* blend = K->LL_PartBlend(part, i))
				{
					string128 one;
					xr_sprintf(one, "%u:%x/c%u%s%.2f t%.2f/%.2f x%.2f%s ", part, blend->motionID.val, blend->channel,
					           fading(blend) ? "f" : "a", blend->blendAmount, blend->timeCurrent, blend->timeTotal,
					           blend->speed, blend->playing ? "" : " stopped");
					blends += one;
				}
		}
		int age = -1;
		auto state = g_states.find(nearest->ID());
		if (puppet && state != g_states.end())
		{
			age = int(Device.dwTimeContinual - state->second.received);
			for (u32 part = 0; part < MAX_PARTS; ++part)
				motions[part] = state->second.motions[part];
		}
		auto it = g_puppets.find(nearest->ID());
		const u32 replays = it != g_puppets.end() ? it->second.replays : 0;
		const u32 drives = it != g_puppets.end() ? it->second.drives : 0;
		if (it != g_puppets.end())
			it->second.replays = it->second.drives = 0;
		Msg("[coop npc] %s (id=%u, %.0f m) %s, %.0f fps, %u driven, state %d ms old, motions %x %x %x %x, %u restarted | %s",
		    nearest->cName().c_str(), nearest->ID(), best, puppet ? "puppet" : "ours", 1.f / _max(Device.fTimeDelta, EPS_S),
		    drives, age, motions[0], motions[1], motions[2], motions[3], replays, blends.c_str());
	}

	void update_npc_sync()
	{
		g_others_here.clear();
		if (world_ready())
			debug_nearest_npc();
		const bool puppets = puppet_level();
		if (g_puppet_level && !puppets)
		{
			// our NPCs think for themselves again
			show_all();
			g_states.clear();
			g_puppets.clear();
		}
		g_puppet_level = puppets;

		if (!world_ready() || !is_connected())
			return;
		if (puppets)
			mirror_authority();
		else if (is_authority(Level().name()) && others_on_our_level())
		{
			for (const auto& [id, peer] : peers())
				if (peer.level == Level().name())
					g_others_here.push_back(peer.position);
			send_states(SEND_INTERVAL_MS);
		}
		else if (is_authority(Level().name()) && host_runs_world())
			send_states(HOST_SEND_INTERVAL_MS);
	}

	void play_npc_shot(xr_object_id npc_id)
	{
		CAI_Stalker* stalker = g_pGameLevel ? smart_cast<CAI_Stalker*>(Level().Objects.net_Find(npc_id)) : nullptr;
		if (!stalker || !is_npc_puppet(stalker))
			return;
		if (CWeaponMagazined* weapon = smart_cast<CWeaponMagazined*>(stalker->inventory().ActiveItem()))
			weapon->coop_shot_fx();
	}

	void on_hit_motion(CEntityAlive& npc, const Fvector& dir, const Fvector& bone_position, u16 bone)
	{
		if (!is_connected() || !g_pGameLevel || !as_npc(&npc) || !is_authority(Level().name()) || !others_on_our_level())
			return;
		NET_Packet P;
		P.w_begin(M_ACTOR_ACTION);
		P.w_u8(eNpcHit);
		P.w_u32(npc.ID());
		P.w_vec3(dir);
		P.w_vec3(bone_position);
		P.w_u16(bone);
		send(P);
	}

	void play_npc_hit(NET_Packet& P)
	{
		const xr_object_id id = P.r_u32();
		Fvector dir, bone_position;
		P.r_vec3(dir);
		P.r_vec3(bone_position);
		const u16 bone = P.r_u16();
		CCustomMonster* npc = g_pGameLevel ? smart_cast<CCustomMonster*>(Level().Objects.net_Find(id)) : nullptr;
		if (npc && is_npc_puppet(npc))
			if (CCharacterPhysicsSupport* physics = npc->character_physics_support())
				physics->play_hit_motion(dir, bone_position, bone);
	}

	// the level's NPCs as another game runs them: what they say comes from there, dying ones too
	static bool mirrored(const CObject* object)
	{
		return as_npc(const_cast<CObject*>(object)) && puppet_level();
	}

	bool mute_npc_sound(const CObject* object)
	{
		return !g_remote_sound && object && mirrored(object);
	}

	void on_npc_sound(CObject* object, u32 type, u32 index, u32 delay)
	{
		if (g_remote_sound || !is_connected() || !g_pGameLevel || !as_npc(object) || !is_authority(Level().name()) ||
		    !others_on_our_level())
			return;
		NET_Packet P;
		P.w_begin(M_ACTOR_ACTION);
		P.w_u8(eNpcSound);
		P.w_u32(object->ID());
		P.w_u32(type);
		P.w_u16(u16(index));
		P.w_u32(delay);
		send(P);
	}

	void play_npc_sound(NET_Packet& P)
	{
		const xr_object_id id = P.r_u32();
		const u32 type = P.r_u32();
		const u16 index = P.r_u16();
		const u32 delay = P.r_u32();
		CCustomMonster* npc = g_pGameLevel ? smart_cast<CCustomMonster*>(Level().Objects.net_Find(id)) : nullptr;
		if (!npc || !mirrored(npc))
			return;
		g_remote_sound = true;
		npc->sound().play(type, delay, delay, 0, 0, index);
		g_remote_sound = false;
	}

	// a reload: drawing and holstering a puppet does itself, as its active item follows the stream
	void on_npc_weapon_state(const CWeapon& weapon, u32 state)
	{
		CObject* holder = const_cast<CObject*>(weapon.H_Parent());
		if (state != CWeapon::eReload || !holder || !is_connected() || !g_pGameLevel || !as_npc(holder) ||
		    !is_authority(Level().name()) || !others_on_our_level())
			return;
		NET_Packet P;
		P.w_begin(M_ACTOR_ACTION);
		P.w_u8(eNpcWeaponState);
		P.w_u32(holder->ID());
		P.w_u8(u8(state));
		send(P);
	}

	void play_npc_weapon_state(NET_Packet& P)
	{
		const xr_object_id id = P.r_u32();
		const u8 state = P.r_u8();
		CAI_Stalker* stalker = g_pGameLevel ? smart_cast<CAI_Stalker*>(Level().Objects.net_Find(id)) : nullptr;
		if (!stalker || !is_npc_puppet(stalker))
			return;
		if (CWeaponMagazined* weapon = smart_cast<CWeaponMagazined*>(stalker->inventory().ActiveItem()))
			weapon->coop_state_sound(state);
	}

	//------------------------------------------------------------------------------------------------
	// Crows (CAI_Crow is no CCustomMonster, not in M_NPC_STATES): the level's authority's flight, from its coop_crows
	// events (where each crow is and where it faces, every send_ms), in the others' games

	struct SCrowTarget
	{
		Fvector position, direction, velocity;
		u32 received = 0;
		Fvector at;         // where it is shown
		bool placed = false;
	};
	static xr_map<xr_object_id, SCrowTarget> g_crows;
	static const u32 CROW_STALE_MS = 1500;   // no news for so long: it flies on by itself
	static const float CROW_SNAP_DISTANCE = 20.f;
	static const float CROW_AHEAD_S = 0.5f;  // a position is carried on by its speed at most so long

	void follow_crow(xr_object_id id, const Fvector& position, const Fvector& direction)
	{
		SCrowTarget& c = g_crows[id];
		const u32 now = Device.dwTimeContinual;
		if (c.received && now > c.received && now - c.received < CROW_STALE_MS)
			c.velocity.sub(position, c.position).div(float(now - c.received) / 1000.f);
		else
			c.velocity.set(0.f, 0.f, 0.f);
		c.position = position;
		c.direction = direction;
		c.received = now;
	}

	bool drive_crow(xr_object_id id, float dt, Fvector& position, Fvector& hpb)
	{
		if (!is_connected() || !g_pGameLevel || is_authority(Level().name()))
			return false;
		auto it = g_crows.find(id);
		if (it == g_crows.end())
			return false;
		SCrowTarget& c = it->second;
		const u32 age = Device.dwTimeContinual - c.received;
		if (age > CROW_STALE_MS)
			return false;
		Fvector target;
		target.mad(c.position, c.velocity, _min(float(age) / 1000.f, CROW_AHEAD_S));
		if (!c.placed || c.at.distance_to(target) > CROW_SNAP_DISTANCE)
		{
			c.at = target;
			c.placed = true;
		}
		c.at.lerp(c.at, target, _min(1.f, dt * FOLLOW_RATE));
		position = c.at;
		float h, p;
		c.direction.getHP(h, p);
		hpb.set(h, p, 0.f);
		return true;
	}

	void clear_npc_sync()
	{
		// the server goes on from the blocks it sent us while we are connected, a level load or not
		if (!is_connected())
			g_blocks.clear();
		clear_heli_sync();
		show_all();
		g_states.clear();
		g_puppets.clear();
		g_brought.clear();
		g_crows.clear();
		g_puppet_level = false;
	}
}
