#pragma once

// Object ids in server entities' STATE data (STATE_Write / STATE_Read).
//
// Scripts parse and build STATE packets themselves (Anomaly's utils_stpk: get_stalker_data, set_physic_data...),
// so the STATE layout stays as it was with 16-bit ids: every id field is its low 16 bits, in its old place. The
// high 16 bits go after the STATE data, in the order the fields were written: u16 high x n, then u16 n
// (CSE_Abstract::Spawn_Write, spawn version SPAWN_VERSION_IDS32 and up). Spawn_Read takes them off the end and
// hands them back to the fields in the same order. Data without them (all.spawn, older saves, a STATE packet a
// script made) reads as 16-bit ids. "No object" stays 0xffff with a zero high part.
//
// The high parts travel in one queue per thread: STATE_Write pushes, STATE_Read pops (0 when it is empty), and
// scope_begin/scope_end (or take/scope_end) clear it around the engine's own writes and reads. Outside such a scope
// (a script calling se_obj:STATE_Write / STATE_Read itself, as utils_stpk does) the queue is off: ids are their low
// 16 bits only, exact while [object_ids] limit keeps ids below 65536.
namespace object_id_state
{
	struct queue
	{
		xr_vector<u16> highs;
		u32 next = 0;
		u32 depth = 0; // engine scopes open: the queue is used only inside one
	};

	inline queue& current()
	{
		static thread_local queue q;
		return q;
	}

	inline void clear()
	{
		current().highs.clear();
		current().next = 0;
	}

	inline void scope_begin()
	{
		clear();
		++current().depth;
	}

	inline void scope_end()
	{
		clear();
		if (current().depth)
			--current().depth;
	}

	// after STATE_Write: the high parts and their count, at the end of the STATE data
	inline void append(NET_Packet& P)
	{
		const queue& q = current();
		for (u16 high : q.highs)
			P.w_u16(high);
		R_ASSERT2(q.highs.size() < 0xffff, "too many object ids in one object's STATE");
		P.w_u16(u16(q.highs.size()));
	}

	// the STATE data in [start, end): takes the high parts off its end, returns where the STATE fields end; opens a
	// scope, closed by scope_end
	inline u32 take(const NET_Packet& P, u32 start, u32 end)
	{
		scope_begin();
		queue& q = current();
		R_ASSERT2(end >= start + sizeof(u16) && end <= P.B.count, "STATE data has no object id highs");
		u16 count;
		CopyMemory(&count, P.B.data + end - sizeof(u16), sizeof(u16));
		const u32 fields_end = end - sizeof(u16) - count * sizeof(u16);
		R_ASSERT2(count * sizeof(u16) + sizeof(u16) <= end - start, "STATE data: bad object id highs");
		q.highs.resize(count);
		if (count)
			CopyMemory(&q.highs.front(), P.B.data + fields_end, count * sizeof(u16));
		return fields_end;
	}

	inline void push(xr_object_id id)
	{
		if (current().depth)
			current().highs.push_back(u16(id >> 16));
	}

	inline u16 pop()
	{
		queue& q = current();
		return q.next < q.highs.size() ? q.highs[q.next++] : u16(0);
	}
}

// an id field of STATE data
inline void w_state_id(NET_Packet& P, xr_object_id id)
{
	P.w_u16(u16(id & 0xffff));
	object_id_state::push(id);
}

inline xr_object_id r_state_id(NET_Packet& P)
{
	const u16 low = P.r_u16();
	return (xr_object_id(object_id_state::pop()) << 16) | low;
}

inline void r_state_id(NET_Packet& P, xr_object_id& id) { id = r_state_id(P); }

// xr_vector<id> as save_data/load_data keep it: u32 count, then the ids
template <typename V>
inline void w_state_ids(NET_Packet& P, const V& ids)
{
	P.w_u32(u32(ids.size()));
	for (xr_object_id id : ids)
		w_state_id(P, id);
}

template <typename V>
inline void r_state_ids(NET_Packet& P, V& ids)
{
	ids.resize(P.r_u32());
	for (auto& id : ids)
		id = r_state_id(P);
}
