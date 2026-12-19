#include "stdafx.h"
#include "coop_net.h"
#include "coop_map.h"
#include "coop_world.h"
#include "coop_ids.h"
#include "coop_shadow.h"
#include "coop_save.h"
#include "coop_progress.h"
#include "coop_logs.h"
#include "coop_facts.h"
#include "coop_puppet.h"
#include "coop_npc.h"
#include "coop_combat.h"
#include "coop_projectiles.h"
#include "coop_props.h"
#include "coop_time.h"
#include "../../xrCore/profiler.h"
#include "ai_space.h"
#include "script_engine.h"
#include "Level.h"
#include "Actor.h"
#include "../xrEngine/XR_IOConsole.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <deque>
#include <functional>
#include <chrono>

#pragma comment(lib, "ws2_32.lib")

namespace coop
{
	const u32 PING_INTERVAL_MS = 1000;

	// the stamp a ping carries and its pong brings back: real time, read on both threads, running through loading
	static u32 ping_stamp()
	{
		using namespace std::chrono;
		return u32(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
	}
	const u32 LOG_FLUSH_INTERVAL_MS = 5000; // the log is kept in memory and written out on exit or "flush"
	const u32 ACTOR_STATE_INTERVAL_MS = 100;
	const u32 ACK_INTERVAL_MS = 100; // how often the server hears how much of what it sent we have handled (M_ACK)

	enum EState
	{
		eIdle,
		eConnecting,
		eConnected,
		eFailed,
	};

	// Socket reads happen on a worker thread, everything else on the main thread.
	class CClient : public pureFrame
	{
	public:
		~CClient() { close(); }

		bool start(LPCSTR host, u16 port, LPCSTR name);
		void stop();
		void status() const;
		bool busy() const { return m_state != eIdle; }
		bool welcomed() const { return m_welcomed; }
		u32 id() const { return m_client_id; }
		u32 master() const { return m_master_id; }
		u32 rtt() const { return m_rtt.load(); }
		const xr_string& refusal() const { return m_refusal; }
		const xr_string& name() const { return m_name; }
		const xr_string& server_host() const { return m_host; }
		u16 server_port() const { return m_port; }
		const peers_t& peers() const { return m_peers; }
		void send(NET_Packet& P);
		bool wait_for(const std::function<bool()>& done, u32 timeout_ms, std::initializer_list<u16> types);

		virtual void _BCL OnFrame();

	private:
		void worker();
		void close();
		bool recv_all(void* dst, u32 size);
		void handle(NET_Packet& P);
		void send_hello();
		void send_actor_state();

		SOCKET m_socket = INVALID_SOCKET;
		std::thread m_thread;
		std::atomic<int> m_state = eIdle;
		bool m_hello_sent = false;
		bool m_welcomed = false;

		// raw NET_Packet bytes, parsed on the main thread
		std::mutex m_inbox_lock;
		std::deque<xr_vector<u8>> m_inbox;

		xr_string m_host;
		u16 m_port = 0;
		xr_string m_name;
		xr_string m_error;
		xr_string m_refusal;
		int m_socket_error = 0; // what recv ended with (WSAGetLastError; 0: the server closed), for coop_debug

		u32 m_client_id = 0;
		u32 m_master_id = 0; // 0: not known yet, ids start at 1
		u32 m_last_ping = 0;
		u32 m_last_log_flush = 0;
		u32 m_last_actor_state = 0;
		u32 m_last_ack = 0;
		// Of what the server sent this connection, as it counts them (u32 size + message): all read off the socket, for
		// the ACK (under m_inbox_lock). Counted as they come, not as they are handled: messages dropped on the way (a
		// world download, a player gone), held for later or kept off the inbox (TIME, PONG) were never counted when
		// handling did it, the ACK fell further behind for good, and the server held back every state from this game
		// (PC check 2026-12-16: no other player seen for 30 min after a level change)
		u32 m_received_bytes = 0;
		u32 m_sent_bytes = 0;    // of what we sent the server this connection, counted the same way
		// where the oldest message still waiting in the inbox starts (all before it handled or dropped), and what we had
		// sent, both as they were two frames ago: a save made now has whatever those messages changed (a message is
		// handled in one frame, the engine events it starts may run in the next), for the server's journal (save_marks)
		u32 m_handled_mark[2] = {}, m_sent_mark[2] = {};
	public:
		void save_marks(u32& handled, u32& sent) const { handled = m_handled_mark[1]; sent = m_sent_mark[1]; }
	private:
		// set on the socket's thread when a pong comes: a pong left in the queue while a level loads (no frames)
		// would count the whole load as the way there and back, and the world's clock (coop_time.cpp) adds half
		// of it to the server's time
		std::atomic<u32> m_rtt = 0;

		peers_t m_peers;
		xr_set<u32> m_left; // client ids are never reused

	public:
		xr_vector<xr_vector<xr_string>> m_groups; // as the server has them
		xr_vector<bool> m_group_story;            // each group shares its story
		xr_map<shared_str, u32> m_authorities;    // level -> its authority, levels with players on them (M_LEVELS)
		u32 m_host_id = 0;                        // the world's host (M_HOST), 0: none
		xr_string m_host_name;
		xr_map<u32, xr_string> m_names;           // every player and host of this server run (M_NAMES, M_PEER_STATE)
		xr_vector<xr_vector<u8>> m_journal;       // M_JOURNAL: what came with the world to download

		std::mutex& inbox_lock() { return m_inbox_lock; }
		std::deque<xr_vector<u8>>& inbox() { return m_inbox; }
	};

	static CClient g_client;
	static LPCSTR host_secret();

	int debug_mode = 1; // on while we test: a friend's game logs everything without asking (coop_debug 0 to quiet it)

	// coop_debug: how many messages of each type went each way, told every DEBUG_TRAFFIC_MS
	static const u32 DEBUG_TRAFFIC_MS = 5000;
	static const u16 MAX_TYPES = 80;
	static u32 g_sent[MAX_TYPES], g_received[MAX_TYPES];
	static u32 g_sent_bytes[MAX_TYPES], g_received_bytes[MAX_TYPES];
	static u32 g_last_traffic = 0;

	static void count(u32* counts, u32* bytes, u16 type, u32 size)
	{
		if (debug_mode && type < MAX_TYPES)
		{
			++counts[type];
			bytes[type] += size;
		}
	}

	static void debug_traffic()
	{
		if (!debug_mode || Device.dwTimeContinual - g_last_traffic < DEBUG_TRAFFIC_MS)
			return;
		g_last_traffic = Device.dwTimeContinual;
		xr_string sent, received;
		for (u16 type = 0; type < MAX_TYPES; ++type)
		{
			string32 one;
			if (g_sent[type])
			{
				xr_sprintf(one, " %u:%u/%u", type, g_sent[type], g_sent_bytes[type]);
				sent += one;
			}
			if (g_received[type])
			{
				xr_sprintf(one, " %u:%u/%u", type, g_received[type], g_received_bytes[type]);
				received += one;
			}
			g_sent[type] = g_received[type] = g_sent_bytes[type] = g_received_bytes[type] = 0;
		}
		Msg("[coop dbg] messages in %u s (type:count/bytes, coop_net.h): sent%s | received%s", DEBUG_TRAFFIC_MS / 1000,
		    sent.empty() ? " none" : sent.c_str(), received.empty() ? " none" : received.c_str());
	}

	// another client's Lua state change: handed to _G.coop_on_event(name, sender_name, payload)
	static void on_script_event(NET_Packet& P)
	{
		const u32 sender = P.r_u32();
		xr_string name, payload;
		P.r_stringZ(name);
		P.r_stringZ(payload);

		::luabind::functor<void> handler;
		if (!ai().script_engine().functor("_G.coop_on_event", handler))
			return;
		auto peer = g_client.peers().find(sender);
		handler(name.c_str(), peer != g_client.peers().end() ? peer->second.name.c_str() : "", payload.c_str());
	}

	// _G.<name>(args...) when Lua has it, in a level only
	template <typename... Args>
	static void call_lua(LPCSTR name, Args... args)
	{
		::luabind::functor<void> handler;
		if (g_pGameLevel && ai().script_engine().functor(name, handler))
			handler(args...);
	}

	// a peer showed up in the world (its first state) or left: _G.coop_on_peer(name, joined), in a level only
	static void notify_peer(const xr_string& name, bool joined)
	{
		::luabind::functor<void> handler;
		if (g_pGameLevel && ai().script_engine().functor("_G.coop_on_peer", handler))
			handler(name.c_str(), joined);
	}

	bool CClient::start(LPCSTR host, u16 port, LPCSTR name)
	{
		static bool wsa_ready = false;
		if (!wsa_ready)
		{
			WSADATA wsa;
			if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
			{
				Msg("! [coop] WSAStartup failed");
				return false;
			}
			wsa_ready = true;
		}

		m_host = host;
		m_port = port;
		m_name = name;
		m_error.clear();
		m_refusal.clear();
		m_socket_error = 0;
		m_hello_sent = false;
		m_welcomed = false;
		m_received_bytes = 0;
		m_sent_bytes = 0;
		m_handled_mark[0] = m_handled_mark[1] = m_sent_mark[0] = m_sent_mark[1] = 0;
		m_client_id = 0;
		m_master_id = 0;
		m_rtt = 0;
		m_inbox.clear();
		m_peers.clear();
		m_left.clear();
		m_groups.clear();
		m_authorities.clear();
		m_host_id = 0;
		m_host_name.clear();
		m_names.clear();
		m_journal.clear();

		// created here so that close() can always interrupt the worker, even mid-connect
		m_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (m_socket == INVALID_SOCKET)
		{
			Msg("! [coop] can't create socket");
			return false;
		}

		m_state = eConnecting;
		m_thread = std::thread(&CClient::worker, this);
		Device.seqFrame.Add(this);

		Msg("[coop] connecting to %s:%u as '%s'", host, port, name);
		return true;
	}

	void CClient::close()
	{
		if (m_socket != INVALID_SOCKET)
		{
			shutdown(m_socket, SD_BOTH);
			closesocket(m_socket);
			m_socket = INVALID_SOCKET;
		}
		if (m_thread.joinable())
			m_thread.join();
	}

	void CClient::stop()
	{
		close();
		FlushLog(); // the log is flushed from OnFrame, which ends here
		Device.seqFrame.Remove(this);
		m_state = eIdle;
		m_welcomed = false;
		m_peers.clear();
		clear_map_markers();
		clear_puppets();
		clear_npc_sync();
		clear_proxies();
		clear_grudges();
		clear_projectiles();
		reset_id_blocks();
		reset_world_sync();
		reset_time();
	}

	void CClient::status() const
	{
		switch (m_state)
		{
		case eIdle: Msg("[coop] status: idle"); break;
		case eConnecting: Msg("[coop] status: connecting to %s:%u", m_host.c_str(), m_port); break;
		case eConnected:
			Msg("[coop] status: connected to %s:%u, id=%u, rtt=%u ms", m_host.c_str(), m_port, m_client_id, rtt());
			for (const auto& [id, peer] : m_peers)
				Msg("[coop]   peer %u '%s' on %s at [%.1f %.1f %.1f]", id, peer.name.c_str(), peer.level.c_str(),
				    VPUSH(peer.position));
			print_id_status();
			print_shadow_status();
			print_world_status();
			break;
		case eFailed: Msg("[coop] status: failed (%s)", m_error.c_str()); break;
		}
	}

	void CClient::worker()
	{
		addrinfo hints = {};
		hints.ai_family = AF_INET;
		hints.ai_socktype = SOCK_STREAM;
		hints.ai_protocol = IPPROTO_TCP;

		string16 port;
		xr_sprintf(port, "%u", m_port);

		addrinfo* addr = nullptr;
		if (getaddrinfo(m_host.c_str(), port, &hints, &addr) != 0 || !addr)
		{
			m_error = "can't resolve host";
			m_state = eFailed;
			return;
		}

		int res = ::connect(m_socket, addr->ai_addr, (int)addr->ai_addrlen);
		freeaddrinfo(addr);
		if (res != 0)
		{
			m_error = "can't connect";
			m_state = eFailed;
			return;
		}

		BOOL nodelay = TRUE;
		setsockopt(m_socket, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));

		m_state = eConnected;

		while (true)
		{
			u32 size;
			if (!recv_all(&size, sizeof(size)))
				break;
			if (size < sizeof(u16) || size > NET_PacketSizeLimit)
			{
				m_error = "bad message size";
				break;
			}

			xr_vector<u8> msg(size);
			if (!recv_all(msg.data(), size))
				break;
			{
				std::lock_guard<std::mutex> lock(m_inbox_lock);
				m_received_bytes += size + sizeof(u32);
			}

			if (*(const u16*)msg.data() == M_TIME)
			{
				receive_time(msg.data(), size); // the newest only, with the moment it came (coop_time.h)
				continue;
			}
			if (*(const u16*)msg.data() == M_PONG && size >= sizeof(u16) + sizeof(u32))
			{
				m_rtt = ping_stamp() - *(const u32*)(msg.data() + sizeof(u16)); // the moment it came, frames or not
				continue;
			}
			std::lock_guard<std::mutex> lock(m_inbox_lock);
			m_inbox.push_back(std::move(msg));
		}

		if (m_error.empty())
			m_error = "connection closed";
		m_state = eFailed;
	}

	bool CClient::recv_all(void* dst, u32 size)
	{
		char* p = (char*)dst;
		while (size)
		{
			int n = recv(m_socket, p, (int)size, 0);
			if (n <= 0)
			{
				m_socket_error = n < 0 ? WSAGetLastError() : 0;
				return false;
			}
			p += n;
			size -= n;
		}
		return true;
	}

	void CClient::send(NET_Packet& P)
	{
		if (m_state != eConnected)
			return;
		count(g_sent, g_sent_bytes, *(const u16*)P.B.data, P.B.count + sizeof(u32));
		m_sent_bytes += P.B.count + sizeof(u32);

		xr_vector<u8> buf(sizeof(u32) + P.B.count);
		*(u32*)buf.data() = P.B.count;
		memcpy(buf.data() + sizeof(u32), P.B.data, P.B.count);

		const char* p = (const char*)buf.data();
		int left = (int)buf.size();
		while (left > 0)
		{
			int n = ::send(m_socket, p, left, 0);
			if (n <= 0)
				return; // worker notices the broken socket and reports it
			p += n;
			left -= n;
		}
	}

	void CClient::handle(NET_Packet& P)
	{
		u16 type;
		P.r_begin(type);
		count(g_received, g_received_bytes, type, P.B.count + sizeof(u32));
		// prof_spikes: each server message handled is one event of the frame (type number as in coop_net.h)
		string32 ev_name = "";
		if (prof_stats::events_on)
			xr_sprintf(ev_name, "type %u, %u bytes", type, P.B.count);
		PROF_HITCH_EVENT("coop msg", ev_name);

		switch (type)
		{
		case M_WELCOME:
			m_client_id = P.r_u32();
			m_welcomed = true;
			Msg("[coop] connected to %s:%u, id=%u", m_host.c_str(), m_port, m_client_id);
			break;
		case M_REFUSED:
		{
			const u8 reason = P.r_u8();
			const u16 value = P.r_u16();
			m_refusal = reason == 0 ? "full" : reason == 2 ? "build" : reason == 3 ? "host" : "version";
			if (reason == 0)
				Msg("! [coop] the server is full: %u players at most", value);
			else if (reason == 2)
				Msg("! [coop] the server does not let build '%s' in: update the game with the launcher", build_id());
			else if (reason == 3)
				Msg("! [coop] the server turned the host away: a wrong secret, or it has a host already");
			else
				Msg("! [coop] the server speaks protocol %u, this game %u", value, PROTOCOL_VERSION);
			break;
		}
		case M_PEER_STATE:
		{
			u32 id = P.r_u32();
			auto [it, inserted] = m_peers.try_emplace(id);
			SPeer& peer = it->second;
			P.r_stringZ(peer.name);
			m_names[id] = peer.name;
			P.r_stringZ(peer.level);
			P.r_vec3(peer.position);
			P.r_float(peer.yaw);
			if (P.r_elapsed())
			{
				read_look(P, peer.look);
				peer.has_look = peer.look.visual.size() > 0; // its model comes with the first state the server gives us
			}
			peer.last_update = Device.dwTimeContinual;
			if (inserted)
			{
				Msg("[coop] '%s' (id=%u) is on %s", peer.name.c_str(), id, peer.level.c_str());
				notify_peer(peer.name, true);
			}
			break;
		}
		case M_ID_BLOCK_GRANT:
			on_id_block_granted(P);
			break;
		case M_ITEM_PARENT:
			apply_item_parent(P);
			break;
		case M_OBJECT_RELEASE:
			apply_object_release(P);
			break;
		case M_OBJECT_SPAWN:
			apply_object_spawn(P);
			break;
		case M_OBJECT_STATE:
			apply_object_state(P);
			break;
		case M_ENTITY_DEATH:
			apply_entity_death(P);
			break;
		case M_ROLES:
		{
			const u32 master = P.r_u32();
			if (master != m_master_id)
			{
				auto peer = m_peers.find(master);
				Msg("[coop] sim master: %s", master == m_client_id ? "this client" :
				    peer != m_peers.end() ? peer->second.name.c_str() : "another client");
				m_master_id = master;
			}
			break;
		}
		case M_LEVELS:
		{
			xr_map<shared_str, u32> authorities;
			for (u8 count = P.r_u8(); count; --count)
			{
				shared_str level;
				P.r_stringZ(level);
				authorities[level] = P.r_u32();
			}
			const shared_str ours = g_pGameLevel ? Level().name() : shared_str();
			auto before = m_authorities.find(ours), now = authorities.find(ours);
			const u32 was = before != m_authorities.end() ? before->second : 0;
			const u32 is = now != authorities.end() ? now->second : 0;
			if (ours.size() && is && is != was)
			{
				auto peer = m_peers.find(is);
				Msg("[coop] authority of %s: %s", ours.c_str(), is == m_client_id ? "this client" :
				    peer != m_peers.end() ? peer->second.name.c_str() : "another client");
			}
			m_authorities.swap(authorities);
			break;
		}
		case M_NAMES:
			for (u16 count = P.r_u16(); count; --count)
			{
				const u32 id = P.r_u32();
				P.r_stringZ(m_names[id]);
			}
			break;
		case M_JOURNAL:
			if (world_downloading())
			{
				m_journal.emplace_back().assign(P.B.data + P.r_tell(), P.B.data + P.B.count);
				note_journal_message(m_journal.back().data(), u32(m_journal.back().size()));
			}
			break;
		case M_ADMIN_STATE:
		case M_ADMIN_RESULT:
		{
			xr_string text;
			P.r_stringZ(text);
			// not call_lua: the window opens from the main menu too, where there is no level
			::luabind::functor<void> handler;
			if (ai().script_engine().functor(type == M_ADMIN_STATE ? "_G.coop_on_admin_state" : "_G.coop_on_admin_result", handler))
				handler(text.c_str());
			break;
		}
		case M_HOST:
			m_host_id = P.r_u32();
			P.r_stringZ(m_host_name);
			if (m_host_id)
				Msg("[coop] the world's host: '%s' (id=%u)%s", m_host_name.c_str(), m_host_id, m_host_id == m_client_id ? ", this game" : "");
			else
				Msg("[coop] the world has no host now");
			break;
		case M_SCRIPT_EVENT:
			on_script_event(P);
			break;
		case M_WORLD_INFO:
			on_world_info(P);
			break;
		case M_WORLD_CHUNK:
			on_world_chunk(P);
			break;
		case M_WORLD_DONE:
			on_world_done(P);
			break;
		case M_CHARACTER:
			on_character(P);
			break;
		case M_SETTINGS:
			on_settings(P);
			break;
		case M_SAVE_NOW:
			on_save_now(P);
			break;
		case M_SAVES:
			on_saves(P);
			break;
		case M_LOAD_RESULT:
			on_load_result(P);
			break;
		case M_SNAPSHOT_REQUEST:
			on_snapshot_request(P);
			break;
		case M_SNAPSHOT_THINGS:
			on_snapshot_things(P);
			break;
		case M_SAVE_CHOICE:
			on_save_choice(P);
			break;
		case M_EXIT_THINGS_REQUEST:
			on_exit_things_request(P);
			break;
		case M_WORLD_RELOAD:
			on_world_reload();
			break;
		case M_PAUSE_VOTE:
			on_pause_vote(P);
			break;
		case M_PAUSE_RESULT:
			on_pause_result(P);
			break;
		case M_PAUSED:
			on_paused(P);
			break;
		case M_PROGRESS_REQUEST:
			send_progress();
			break;
		case M_PROGRESS:
			on_progress_chunk(P);
			break;
		case M_FACT:
			on_fact(P);
			break;
		case M_ACTOR_ACTION:
		{
			const u32 sender = P.r_u32();
			on_peer_action(sender, P);
			break;
		}
		case M_NPC_REPL:
			on_npc_repl(P);
			break;
		case M_COOP_HIT:
		{
			const u32 sender = P.r_u32();
			on_coop_hit(sender, P);
			break;
		}
		case M_GROUPS:
		{
			m_groups.clear();
			m_group_story.clear();
			for (u8 count = P.r_u8(); count; --count)
			{
				xr_vector<xr_string>& group = m_groups.emplace_back();
				for (u8 size = P.r_u8(); size; --size)
					P.r_stringZ(group.emplace_back());
				m_group_story.push_back((P.r_u8() & 1) != 0); // GROUP_FLAG.STORY
			}
			call_lua("_G.coop_on_groups");
			break;
		}
		case M_GROUP_INVITE:
		{
			const u32 inviter = P.r_u32();
			xr_string name;
			P.r_stringZ(name);
			const bool pda = P.r_elapsed() && P.r_u8() == 1;
			Msg("[coop] '%s' invites us to a group%s", name.c_str(), pda ? " (from the PDA)" : "");
			call_lua("_G.coop_on_group_invite", name.c_str(), inviter, pda);
			break;
		}
		case M_GROUP_NOTE:
		{
			const u8 note = P.r_u8();
			xr_string name;
			P.r_stringZ(name);
			call_lua("_G.coop_on_group_note", note, name.c_str());
			break;
		}
		case M_PEER_LEFT:
		{
			u32 id = P.r_u32();
			auto it = m_peers.find(id);
			if (it != m_peers.end())
			{
				Msg("[coop] '%s' (id=%u) left", it->second.name.c_str(), id);
				notify_peer(it->second.name, false);
				m_peers.erase(it);
			}
			m_left.insert(id);
			break;
		}
		default:
			Msg("! [coop] unknown message type %u", type);
		}
	}

	void CClient::send_actor_state()
	{
		// g_actor, not Actor(): Actor() goes through Level().game, which is null while a save is loading
		if (!g_pGameLevel || !g_actor)
			return;

		NET_Packet P;
		P.w_begin(M_ACTOR_STATE);
		P.w_stringZ(Level().name());
		P.w_vec3(g_actor->Position());
		P.w_float(Device.vCameraDirection.getH()); // where the player looks, as the actor's own PDA arrow does
		write_look(P);
		send(P);
	}

	void CClient::send_hello()
	{
		NET_Packet P;
		P.w_begin(M_HELLO);
		P.w_u16(PROTOCOL_VERSION);
		P.w_stringZ(m_name.c_str());
		P.w_stringZ(build_id());
		P.w_u8(is_host() ? 1 : 0);
		P.w_stringZ(host_secret());
		send(P);
		m_hello_sent = true;
	}

	// Level loading runs without frames, so OnFrame can't talk to the server then. This does it in place:
	// handles only the given message types (others stay queued for OnFrame) until done() or timeout.
	bool CClient::wait_for(const std::function<bool()>& done, u32 timeout_ms, std::initializer_list<u16> types)
	{
		const u32 start = GetTickCount(); // Device time doesn't advance while loading
		while (true)
		{
			if (m_state == eConnected)
			{
				if (!m_hello_sent)
					send_hello();

				std::deque<xr_vector<u8>> matched;
				{
					std::lock_guard<std::mutex> lock(m_inbox_lock);
					for (auto it = m_inbox.begin(); it != m_inbox.end();)
					{
						const u16 type = *(const u16*)it->data();
						if (std::find(types.begin(), types.end(), type) != types.end())
						{
							matched.push_back(std::move(*it));
							it = m_inbox.erase(it);
						}
						else
							++it;
					}
				}
				for (const xr_vector<u8>& msg : matched)
				{
					NET_Packet P;
					P.construct(msg.data(), (u32)msg.size());
					handle(P);
				}
			}
			else if (m_state != eConnecting)
				return false;

			if (done())
				return true;
			if (GetTickCount() - start >= timeout_ms)
				return false;
			Sleep(1);
		}
	}

	void CClient::OnFrame()
	{
		m_handled_mark[1] = m_handled_mark[0];
		{
			std::lock_guard<std::mutex> lock(m_inbox_lock);
			u32 waiting = 0;
			for (const xr_vector<u8>& msg : m_inbox)
				waiting += u32(msg.size()) + sizeof(u32);
			m_handled_mark[0] = m_received_bytes - waiting;
		}
		m_sent_mark[1] = m_sent_mark[0];
		m_sent_mark[0] = m_sent_bytes;
		// co-op sessions are debugged from the log while the games run
		if (Device.dwTimeContinual - m_last_log_flush >= LOG_FLUSH_INTERVAL_MS)
		{
			m_last_log_flush = Device.dwTimeContinual;
			FlushLog();
		}

		if (m_state == eFailed)
		{
			// a server turning us away says why just before it closes: that is still unread here
			{
				std::lock_guard<std::mutex> lock(m_inbox_lock);
				for (xr_vector<u8>& msg : m_inbox)
					if (msg.size() >= sizeof(u16) && *(const u16*)msg.data() == M_REFUSED)
					{
						NET_Packet P;
						P.construct(msg.data(), (u32)msg.size());
						handle(P);
					}
				m_inbox.clear();
			}
			Msg("! [coop] disconnected: %s", m_error.c_str());
			// 0: the server closed it. 10053/10060: this PC gave up resending, so its packets or the answers to them
			// were lost on the way (big ones only when a VPN or the tunnel's MTU cuts them; the server then still
			// holds the connection). 10054: reset from the other side
			if (debug_mode)
				Msg("[coop dbg] the connection ended with socket error %d, %u ms after our last ping, rtt %u ms",
				    m_socket_error, Device.dwTimeContinual - m_last_ping, rtt());
			FlushLog(); // the log is flushed from OnFrame, which ends here
			Device.seqFrame.Remove(this);
			close();
			m_state = eIdle;
			m_welcomed = false;
			m_peers.clear();
			clear_map_markers();
			clear_puppets();
			clear_npc_sync();
			clear_proxies();
			clear_grudges();
			clear_projectiles();
			reset_id_blocks();
			reset_world_sync();
			reset_time();
			// the host lives for its server: the server starts it again (a game left over would hold its folder)
			if (is_host())
			{
				Msg("[coop] the host lost its server: quitting");
				Console->Execute("quit");
			}
			return;
		}

		if (m_state != eConnected)
			return;

		if (!m_hello_sent)
			send_hello();

		std::deque<xr_vector<u8>> inbox;
		{
			std::lock_guard<std::mutex> lock(m_inbox_lock);
			inbox.swap(m_inbox);
		}
		// World changes that arrive while our level loads wait for it, in order: the other world kept
		// going meanwhile (a trader restocked on its first update...), and dropping them loses that.
		// Those relayed with the sender's id also wait until we know the sender (its first PEER_STATE),
		// since "the sender's actor" is their shadow, found by name. Once one waits, all later world
		// changes wait too, so they stay in order.
		const bool ready = world_ready();
		bool hold = !ready;
		std::deque<xr_vector<u8>> deferred;
		for (xr_vector<u8>& msg : inbox)
		{
			const u16 type = *(const u16*)msg.data();
			const bool from_sender = type == M_ITEM_PARENT || type == M_OBJECT_RELEASE || type == M_OBJECT_SPAWN ||
				type == M_SCRIPT_EVENT || type == M_OBJECT_STATE;
			const bool world_change = from_sender || type == M_ENTITY_DEATH;
			// relayed before the journal the world comes with: in it
			if (world_change && world_downloading())
				continue;
			if (from_sender && msg.size() >= sizeof(u16) + sizeof(u32))
			{
				const u32 sender = *(const u32*)(msg.data() + sizeof(u16));
				if (m_left.count(sender))
					continue; // that player is gone: no shadow to apply it to
				if (sender && !m_peers.count(sender) && sender != m_host_id && !m_names.count(sender)) // 0: the server's own
					hold = true;
			}
			if (world_change && hold)
			{
				deferred.push_back(std::move(msg));
				continue;
			}
			NET_Packet P;
			P.construct(msg.data(), (u32)msg.size());
			handle(P);
		}
		if (!deferred.empty())
		{
			std::lock_guard<std::mutex> lock(m_inbox_lock);
			m_inbox.insert(m_inbox.begin(), std::make_move_iterator(deferred.begin()),
			               std::make_move_iterator(deferred.end()));
		}
		update_map_markers();
		update_puppets();
		update_npc_sync();
		update_host_squads();
		update_combat();
		update_projectiles();
		update_id_blocks();
		update_shadows();
		update_bodies();
		update_props();
		update_releases();
		update_world_sync();
		update_time();
		debug_traffic();

		if (!m_welcomed)
			return;

		update_log_upload();
		const u32 now = Device.dwTimeContinual;
		if (now - m_last_ping >= PING_INTERVAL_MS)
		{
			m_last_ping = now;
			NET_Packet P;
			P.w_begin(M_PING);
			P.w_u32(ping_stamp());
			P.w_u32(rtt());
			send(P);
		}
		// the server sends states only while we keep up with them (coop-server/src/replication.js): a slow link or a
		// level loading (no frames, no ACK) gets the newest ones later instead of a queue of old ones
		if (now - m_last_ack >= ACK_INTERVAL_MS)
		{
			m_last_ack = now;
			NET_Packet P;
			P.w_begin(M_ACK);
			u32 received;
			{
				std::lock_guard<std::mutex> lock(m_inbox_lock);
				received = m_received_bytes;
			}
			P.w_u32(received);
			send(P);
		}
		if (now - m_last_actor_state >= ACTOR_STATE_INTERVAL_MS)
		{
			m_last_actor_state = now;
			send_actor_state();
		}
	}

	bool connect(LPCSTR host, u16 port, LPCSTR name)
	{
		if (g_client.busy())
		{
			Msg("! [coop] already connected or connecting, use coop_disconnect first");
			return false;
		}
		return g_client.start(host, port, name);
	}

	void disconnect()
	{
		g_client.stop();
		Msg("[coop] disconnected");
	}

	void print_status()
	{
		g_client.status();
	}

	bool is_connected() { return g_client.welcomed(); }
	bool is_link_up() { return g_client.busy(); }
	bool wait_for_messages(const std::function<bool()>& done, u32 timeout_ms, std::initializer_list<u16> types)
	{
		return g_client.wait_for(done, timeout_ms, types);
	}
	void send(NET_Packet& P) { g_client.send(P); }
	void save_marks(u32& handled, u32& sent) { g_client.save_marks(handled, sent); }
	u32 my_id() { return g_client.id(); }
	u32 ping_ms() { return g_client.rtt(); }
	LPCSTR refusal() { return g_client.refusal().c_str(); }

	LPCSTR build_id()
	{
		static string64 id = "";
		if (!id[0])
		{
			xr_strcpy(id, "dev");
			// ASCII hex from the launcher's manifest; anything else stays "dev"
			if (LPCSTR p = strstr(Core.Params, "-coop_build "))
			{
				string64 value = "";
				sscanf(p + xr_strlen("-coop_build "), "%63[0-9a-fA-F]", value);
				if (xr_strlen(value))
					xr_strcpy(id, value);
			}
		}
		return id;
	}

	bool auto_launch() { return strstr(Core.Params, "-coop_auto") != nullptr; }
	const xr_string& my_name() { return g_client.name(); }

	// -coop_host <secret>: Core.Params is lowercase, so is the secret the server made
	static LPCSTR host_secret()
	{
		static string64 secret = "";
		LPCSTR p = strstr(Core.Params, "-coop_host ");
		if (p && !secret[0])
			sscanf(p + xr_strlen("-coop_host "), "%63s", secret);
		return secret;
	}

	// not g_coop_headless: -null_render alone is headless too (a bot, a test client), but a player
	bool is_host()
	{
		static const bool host = strstr(Core.Params, "-coop_host ") != nullptr;
		return host;
	}

	LPCSTR player_name(u32 id)
	{
		if (id == my_id())
			return my_name().c_str();
		auto it = g_client.m_names.find(id);
		return it != g_client.m_names.end() ? it->second.c_str() : is_host_id(id) ? host_name().c_str() : "";
	}

	LPCSTR server_address()
	{
		static string128 address;
		xr_sprintf(address, "%s:%u", g_client.server_host().c_str(), g_client.server_port());
		return g_client.server_port() ? address : "";
	}

	void admin_login(LPCSTR password)
	{
		NET_Packet P;
		P.w_begin(M_ADMIN_LOGIN);
		P.w_stringZ(password);
		send(P);
	}

	void admin_command(LPCSTR command)
	{
		NET_Packet P;
		P.w_begin(M_ADMIN_COMMAND);
		P.w_stringZ(command);
		send(P);
	}

	void take_journal(xr_vector<xr_vector<u8>>& out)
	{
		out.swap(g_client.m_journal);
		g_client.m_journal.clear();
	}

	void defer_messages(xr_vector<xr_vector<u8>>& messages)
	{
		std::lock_guard<std::mutex> lock(g_client.inbox_lock());
		g_client.inbox().insert(g_client.inbox().begin(), std::make_move_iterator(messages.begin()),
		                        std::make_move_iterator(messages.end()));
		messages.clear();
	}

	void drop_held_world_changes()
	{
		std::lock_guard<std::mutex> lock(g_client.inbox_lock());
		auto& inbox = g_client.inbox();
		inbox.erase(std::remove_if(inbox.begin(), inbox.end(), [](const xr_vector<u8>& msg) {
			const u16 type = *(const u16*)msg.data();
			return type == M_ITEM_PARENT || type == M_OBJECT_RELEASE || type == M_OBJECT_SPAWN ||
				type == M_SCRIPT_EVENT || type == M_OBJECT_STATE || type == M_ENTITY_DEATH;
		}), inbox.end());
		g_client.m_journal.clear();
		release_journal_hold();
	}
	bool is_host_id(u32 id) { return id && id == g_client.m_host_id; }
	bool host_runs_world() { return is_connected() && is_host_id(g_client.master()); }
	const xr_string& host_name() { return g_client.m_host_name; }

	bool is_sim_master()
	{
		return !is_connected() || g_client.master() == g_client.id();
	}

	bool is_authority(const shared_str& level_name)
	{
		if (!is_connected())
			return true;

		auto it = g_client.m_authorities.find(level_name);
		if (it != g_client.m_authorities.end())
			return it->second == g_client.id();
		// nobody there as the server knows: ours if we are on our way in, else the sim master's
		if (g_pGameLevel && Level().name() == level_name)
			return true;
		return is_sim_master();
	}
	const peers_t& peers() { return g_client.peers(); }

	const xr_vector<xr_string>* group_of(const xr_string& name)
	{
		for (const auto& group : g_client.m_groups)
			if (std::find(group.begin(), group.end(), name) != group.end())
				return &group;
		return nullptr;
	}

	bool group_story(const xr_string& name)
	{
		for (u32 i = 0; i < g_client.m_groups.size(); ++i)
		{
			const auto& group = g_client.m_groups[i];
			if (std::find(group.begin(), group.end(), name) != group.end())
				return i < g_client.m_group_story.size() && g_client.m_group_story[i];
		}
		return false;
	}

	void group_set_story(bool on)
	{
		NET_Packet P;
		P.w_begin(M_GROUP);
		P.w_u8(eGroupStory);
		P.w_u8(on ? 1 : 0);
		send(P);
	}

	static const xr_string* name_of(u32 id)
	{
		if (id == my_id())
			return &my_name();
		if (is_host_id(id))
			return &host_name();
		auto peer = peers().find(id);
		return peer != peers().end() ? &peer->second.name : nullptr;
	}

	bool same_group(u32 a, u32 b)
	{
		const xr_string* name_a = name_of(a);
		const xr_string* name_b = name_of(b);
		const xr_vector<xr_string>* group = name_a && name_b ? group_of(*name_a) : nullptr;
		return group && std::find(group->begin(), group->end(), *name_b) != group->end();
	}

	void group_request(EGroupAction action, u32 peer, LPCSTR name, bool pda)
	{
		NET_Packet P;
		P.w_begin(M_GROUP);
		P.w_u8(action);
		if (action == eGroupKick)
			P.w_stringZ(name);
		else if (action != eGroupLeave)
			P.w_u32(peer);
		if (action == eGroupInvite)
			P.w_u8(pda ? 1 : 0);
		send(P);
	}
}
