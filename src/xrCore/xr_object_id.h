#pragma once

// Ids of the game's objects: CObject::ID(), CSE_Abstract::ID, ALife::_OBJECT_ID.
// 32-bit since SPAWN_VERSION 129 / ALIFE_VERSION 7. "No object" stays 65535 (0xffff) as it was with 16-bit ids:
// saves, net packets, Lua scripts (`id ~= 65535`) and the engine's `== u16(-1)` checks keep meaning the same.
// The id generator never hands it out, so ids are 0..65534 and 65536..OBJECT_ID_CAPACITY-1.
typedef u32 xr_object_id;
constexpr xr_object_id OBJECT_ID_NONE = 0xffff;
// what the engine's tables are sized for (CObjectList, the id generator); the ids in use are capped lower in
// system.ltx [object_ids] limit
constexpr u32 OBJECT_ID_CAPACITY = 1u << 20;

// An id kept as u32 (wide) or, in data of older builds, as u16
IC void r_object_id(NET_Packet& P, xr_object_id& id, bool wide)
{
	if (wide)
		P.r_u32(id);
	else
		id = P.r_u16();
}

IC xr_object_id r_object_id(NET_Packet& P, bool wide)
{
	return wide ? P.r_u32() : xr_object_id(P.r_u16());
}
