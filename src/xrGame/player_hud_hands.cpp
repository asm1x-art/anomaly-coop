#include "stdafx.h"
#include "player_hud_hands.h"
#include "player_hud_hands_math.h"
#include "../Include/xrRender/Kinematics.h"
#include "../Include/xrRender/KinematicsAnimated.h"
#include "../Include/xrRender/animation_blend.h"
#include "../xrEngine/xr_ioconsole.h"
#include "../xrEngine/xr_ioc_cmd.h"

using namespace hud_hands_math;

Flags32 psHudHandsFlags = {HUD_HANDS_TWIST | HUD_HANDS_FINGERS | HUD_HANDS_LIFE};

namespace
{
const char* const finger_names[5] = {"thumb", "index", "middle", "ring", "little"};

// gamedata/configs/hud_hands.ltx, read on the first hands model and by hud_hands_reload
struct config
{
	bool loaded = false; // false: no file, the layer stays off
	u32 version = 0;
	twist_params twist = {};
	Fvector axis[2][5][3] = {}; // flex axes (bone frames)
	float lo[5][3] = {}, hi[5][3] = {}; // flex limits from the bind pose, radians (thumb, then the other four)
	struct pose
	{
		shared_str name;
		float flex[2][5][3];
	};
	xr_vector<pose> poses;
	struct rule
	{
		shared_str mask;
		u8 sides; // bit 0 left, bit 1 right
		int pose;
		float weight;
	};
	xr_vector<rule> rules;
	float pose_blend_time = 0.25f;
	float life_gain = 0.f, life_w0 = 0.f, life_zeta = 0.f, life_max = 0.f, life_share[3] = {}, life_speed_max = 0.f;
	float finger_length = 0.08f;
	int life_open_pose = -1, life_grip_pose = -1; // the base joint's flex between them fades the spring out
	int forced_pose[2] = {-1, -1}; // hud_hands_pose: -1 none (rules), -2 off
	float forced_weight[2] = {0.f, 0.f};
};
config g_cfg;
// hud_hands_override_pose (the watch): over the rules, under hud_hands_pose
int g_override_pose[2] = {-1, -1};
float g_override_weight[2] = {0.f, 0.f};
xr_vector<hud_hands_rig*> g_rigs;

LPCSTR joint_bone(string64& buf, int side, int finger, int j)
{
	const char s = side ? 'r' : 'l';
	if (finger == 0)
		xr_sprintf(buf, "%c_finger0%s", s, j == 0 ? "" : (j == 1 ? "1" : "2"));
	else
		xr_sprintf(buf, "bip01_%c_finger%d%s", s, finger, j == 0 ? "" : (j == 1 ? "1" : "2"));
	return buf;
}

int find_pose(LPCSTR name)
{
	for (u32 i = 0; i < g_cfg.poses.size(); ++i)
		if (!xr_strcmp(g_cfg.poses[i].name, name))
			return int(i);
	return -1;
}

// a missing line takes the default (an older hud_hands.ltx must not stop the game)
float read_float(CInifile& ini, LPCSTR sect, LPCSTR key, float def)
{
	return ini.line_exist(sect, key) ? ini.r_float(sect, key) : def;
}

void read_vec3(CInifile& ini, LPCSTR sect, LPCSTR key, float* v, float scale, LPCSTR def = "0, 0, 0")
{
	LPCSTR s = ini.line_exist(sect, key) ? ini.r_string(sect, key) : def;
	string64 item;
	for (int i = 0; i < 3; ++i)
		v[i] = float(atof(_GetItem(s, i, item))) * scale;
}

void load_config()
{
	config& c = g_cfg;
	const u32 version = c.version + 1;
	const int forced[2] = {c.forced_pose[0], c.forced_pose[1]};
	const float forced_w[2] = {c.forced_weight[0], c.forced_weight[1]};
	shared_str forced_name[2];
	for (int s = 0; s < 2; ++s)
		if (forced[s] >= 0 && forced[s] < int(c.poses.size()))
			forced_name[s] = c.poses[forced[s]].name;
	c = config();
	c.version = version;

	string_path path;
	if (!FS.exist(path, "$game_config$", "hud_hands.ltx"))
	{
		Msg("~ hud_hands: no configs\\hud_hands.ltx, the hands layer is off");
		return;
	}
	CInifile::InvalidateCache(path); // the ini cache would hand back the file as it was at the first read
	CInifile ini(path, TRUE, TRUE, FALSE);
	LPCSTR S = "hud_hands";
	const float d2r = PI / 180.f;
	c.twist.share_min = read_float(ini, S, "twist_share_min", 0.4f);
	c.twist.share_max = read_float(ini, S, "twist_share_max", 0.8f);
	c.twist.fade_start = read_float(ini, S, "twist_fade_start", 150.f) * d2r;
	c.twist.fade_end = _max(read_float(ini, S, "twist_fade_end", 175.f) * d2r, c.twist.fade_start + 0.01f);
	c.twist.weight = read_float(ini, S, "twist_weight", 1.f);
	c.pose_blend_time = _max(read_float(ini, S, "pose_blend_time", 0.25f), 0.001f);
	c.life_gain = read_float(ini, S, "life_gain", 1.f);
	c.life_w0 = read_float(ini, S, "life_frequency", 5.f) * PI_MUL_2;
	c.life_zeta = read_float(ini, S, "life_damping", 0.5f);
	c.life_max = read_float(ini, S, "life_max", 8.f) * d2r;
	c.life_speed_max = read_float(ini, S, "life_speed_max", 4.f);
	c.finger_length = _max(read_float(ini, S, "finger_length", 0.08f), 0.01f);
	read_vec3(ini, S, "life_joint_share", c.life_share, 1.f, "1, 0.7, 0.5");
	read_vec3(ini, S, "limits_thumb_lo", c.lo[0], d2r, "-20, -20, -40");
	read_vec3(ini, S, "limits_thumb_hi", c.hi[0], d2r, "50, 60, 60");
	for (int f = 1; f < 5; ++f)
	{
		read_vec3(ini, S, "limits_finger_lo", c.lo[f], d2r, "-40, -30, -60");
		read_vec3(ini, S, "limits_finger_hi", c.hi[f], d2r, "85, 95, 70");
	}

	string64 bone;
	for (int s = 0; s < 2; ++s)
		for (int f = 0; f < 5; ++f)
			for (int j = 0; j < 3; ++j)
			{
				float v[3];
				read_vec3(ini, "hud_hands_curl", joint_bone(bone, s, f, j), v, 1.f, "0, 0, 1");
				c.axis[s][f][j].set(v[0], v[1], v[2]).normalize_safe();
			}

	// poses: every [hud_hands_pose_<name>] section, lines <l|r>_<finger> = base, middle, tip (degrees from the bind pose)
	for (auto it = ini.sections().begin(); it != ini.sections().end(); ++it)
	{
		LPCSTR name = it->Name.c_str();
		if (strstr(name, "hud_hands_pose_") != name)
			continue;
		config::pose p;
		p.name = name + xr_strlen("hud_hands_pose_");
		string64 key;
		for (int s = 0; s < 2; ++s)
			for (int f = 0; f < 5; ++f)
			{
				xr_sprintf(key, "%c_%s", s ? 'r' : 'l', finger_names[f]);
				read_vec3(ini, name, key, p.flex[s][f], d2r);
			}
		c.poses.push_back(p);
	}

	// rules: [hud_hands_rules] <motion name mask> = <l|r|lr>, <pose>, <weight>; per side the longest matching mask
	// wins (the ini keeps a section's lines sorted by name, not in the file's order)
	if (ini.section_exist("hud_hands_rules"))
	{
		CInifile::Sect& R = ini.r_section("hud_hands_rules");
		for (auto it = R.Data.begin(); it != R.Data.end(); ++it)
		{
			string64 sides, pose, weight;
			_GetItem(it->second.c_str(), 0, sides);
			_GetItem(it->second.c_str(), 1, pose);
			_GetItem(it->second.c_str(), 2, weight);
			config::rule r;
			r.mask = it->first;
			r.sides = u8((strchr(sides, 'l') ? 1 : 0) | (strchr(sides, 'r') ? 2 : 0));
			r.pose = find_pose(pose);
			r.weight = clampr(float(atof(weight)), 0.f, 1.f);
			if (r.pose < 0)
				Msg("! hud_hands: rule [%s]: no pose '%s'", r.mask.c_str(), pose);
			else
				c.rules.push_back(r);
		}
	}

	c.life_open_pose = ini.line_exist(S, "life_open_pose") ? find_pose(ini.r_string(S, "life_open_pose")) : -1;
	c.life_grip_pose = ini.line_exist(S, "life_grip_pose") ? find_pose(ini.r_string(S, "life_grip_pose")) : -1;
	for (int s = 0; s < 2; ++s)
	{
		c.forced_pose[s] = forced[s] == -2 ? -2 : (forced_name[s].size() ? find_pose(forced_name[s].c_str()) : -1);
		c.forced_weight[s] = forced_w[s];
	}
	c.loaded = true;
	Msg("* hud_hands: %u poses, %u rules", c.poses.size(), c.rules.size());
}
} // namespace

struct hud_hands_rig::arm
{
	hud_hands_rig* owner;
	int side;
	u16 forearm, twist, hand;
	twist_bind bind;
	Fmatrix twist_m2b;
	CBoneInstance* inst;
	BoneCallback prev;
	void* prev_param;
	u32 prev_type;
	BOOL prev_overwrite;
	float hand_roll, twist_roll, added; // last frame's numbers, for hud_hands_dump
};

struct hud_hands_rig::joint
{
	hud_hands_rig* owner;
	int side, finger, j;
	u16 id, parent, child;
	Fmatrix bind_local;
	Fvector child_offset;
	finger_bind bind;
	CBoneInstance* inst;
	BoneCallback prev;
	void* prev_param;
	u32 prev_type;
	BOOL prev_overwrite;
	float flex, added; // last frame's numbers
};

// calls the callback that was on the bone before ours, with its own parameter
template <class T>
static void call_previous(CBoneInstance* B, T* self, BoneCallback ours)
{
	if (!self->prev)
		return;
	B->set_callback(self->prev_type, self->prev, self->prev_param, self->prev_overwrite);
	self->prev(B);
	B->set_callback(bctCustom, ours, self, self->prev_overwrite);
}

hud_hands_rig::hud_hands_rig(IKinematicsAnimated* model) : m_model(model), m_frame(u32(-1)), m_config_version(0),
                                                            m_dt(0.f), m_motion_slot(u16(-1)), m_motion_idx(u16(-1))
{
	ZeroMemory(m_arms, sizeof(m_arms));
	ZeroMemory(m_joints, sizeof(m_joints));
	ZeroMemory(m_pose_flex, sizeof(m_pose_flex));
	ZeroMemory(m_life, sizeof(m_life));
	m_rule_pose[0] = m_rule_pose[1] = -1;
	m_rule_weight[0] = m_rule_weight[1] = 0.f;
	m_pose_total[0] = m_pose_total[1] = 0.f;
	if (!g_cfg.version)
		load_config();
	g_rigs.push_back(this);
	if (!g_cfg.loaded)
		return;

	IKinematics* K = model->dcast_PKinematics();
	string64 name;
	for (int s = 0; s < 2; ++s)
	{
		const char c = s ? 'r' : 'l';
		xr_sprintf(name, "%c_forearm", c);
		const u16 forearm = K->LL_BoneID(name);
		xr_sprintf(name, "%c_forearm_twist", c);
		const u16 twist = K->LL_BoneID(name);
		xr_sprintf(name, "%c_hand", c);
		const u16 hand = K->LL_BoneID(name);
		// the twist bone must be a leaf beside the hand and computed before it: the hand's callback corrects it
		if (forearm == BI_NONE || twist == BI_NONE || hand == BI_NONE || twist > hand ||
			K->LL_GetData(twist).GetParentID() != forearm || K->LL_GetData(hand).GetParentID() != forearm ||
			!K->LL_GetData(twist).children.empty())
			continue;
		arm* A = xr_new<arm>();
		ZeroMemory(A, sizeof(arm));
		A->owner = this;
		A->side = s;
		A->forearm = forearm;
		A->twist = twist;
		A->hand = hand;
		twist_bind_make(A->bind, K->LL_GetData(hand).bind_transform, K->LL_GetData(twist).bind_transform);
		A->twist_m2b = K->LL_GetData(twist).m2b_transform;
		CBoneInstance& I = K->LL_GetBoneInstance(hand);
		A->inst = &I;
		A->prev = I.callback();
		A->prev_param = I.callback_param();
		A->prev_type = I.callback_type();
		A->prev_overwrite = I.callback_overwrite();
		I.set_callback(bctCustom, hand_callback, A, A->prev_overwrite);
		m_arms[s] = A;
	}

	for (int s = 0; s < 2; ++s)
	{
		u16 ids[5][3];
		bool ok = true;
		for (int f = 0; f < 5 && ok; ++f)
			for (int j = 0; j < 3 && ok; ++j)
			{
				ids[f][j] = K->LL_BoneID(joint_bone(name, s, f, j));
				ok = ids[f][j] != BI_NONE && (j == 0 || K->LL_GetData(ids[f][j]).GetParentID() == ids[f][j - 1]);
			}
		if (!ok)
			continue; // another skeleton: no fingers on this side
		for (int f = 0; f < 5; ++f)
			for (int j = 0; j < 3; ++j)
			{
				joint* J = xr_new<joint>();
				ZeroMemory(J, sizeof(joint));
				J->owner = this;
				J->side = s;
				J->finger = f;
				J->j = j;
				J->id = ids[f][j];
				J->parent = K->LL_GetData(J->id).GetParentID();
				J->child = j < 2 ? ids[f][j + 1] : BI_NONE;
				J->bind_local = K->LL_GetData(J->id).bind_transform;
				// the tip joint has no child bone: its own offset from the middle joint stands in for it
				J->child_offset = j < 2 ? K->LL_GetData(ids[f][j + 1]).bind_transform.c : J->bind_local.c;
				CBoneInstance& I = K->LL_GetBoneInstance(J->id);
				J->inst = &I;
				J->prev = I.callback();
				J->prev_param = I.callback_param();
				J->prev_type = I.callback_type();
				J->prev_overwrite = I.callback_overwrite();
				I.set_callback(bctCustom, finger_callback, J, J->prev_overwrite);
				m_joints[s][f][j] = J;
			}
	}
	bind_config();
}

hud_hands_rig::~hud_hands_rig()
{
	// the model goes first (player_hud deletes it before its rigs); if it is still alive, give its bones back
	g_rigs.erase(std::remove(g_rigs.begin(), g_rigs.end(), this), g_rigs.end());
	for (int s = 0; s < 2; ++s)
	{
		xr_delete(m_arms[s]);
		for (int f = 0; f < 5; ++f)
			for (int j = 0; j < 3; ++j)
				xr_delete(m_joints[s][f][j]);
	}
}

void hud_hands_rig::bind_config()
{
	m_config_version = g_cfg.version;
	for (int s = 0; s < 2; ++s)
	{
		m_pose_weight[s].assign(g_cfg.poses.size(), 0.f);
		m_pose_total[s] = 0.f;
		m_rule_pose[s] = -1;
		m_rule_weight[s] = 0.f;
		for (int f = 0; f < 5; ++f)
			for (int j = 0; j < 3; ++j)
				if (joint* J = m_joints[s][f][j])
					finger_bind_make(J->bind, J->bind_local, g_cfg.axis[s][f][j], J->child_offset, g_cfg.lo[f][j],
					                 g_cfg.hi[f][j]);
	}
	m_motion_slot = m_motion_idx = u16(-1); // match the rules again
}

namespace
{
struct dominant_blend : public IterateBlendsCallback
{
	CBlend* best = nullptr;
	void operator()(CBlend& B) override
	{
		if (!best || B.blendAmount > best->blendAmount)
			best = &B;
	}
};
} // namespace

void hud_hands_rig::update_poses(float dt)
{
	if (!m_joints[0][0][0] && !m_joints[1][0][0])
		return;
	// rules: on the dominant motion's name, looked up only when it changes
	dominant_blend D;
	m_model->LL_IterateBlends(D);
	if (D.best && (D.best->motionID.slot != m_motion_slot || D.best->motionID.idx != m_motion_idx))
	{
		m_motion_slot = D.best->motionID.slot;
		m_motion_idx = D.best->motionID.idx;
		m_rule_pose[0] = m_rule_pose[1] = -1;
		m_rule_weight[0] = m_rule_weight[1] = 0.f;
		m_motion_name = nullptr;
		if (!g_cfg.rules.empty())
		{
			// the motion's name (LL_MotionDefName_dbg exists in debug builds only)
			LPCSTR name = nullptr;
			accel_map* names = const_cast<shared_motions&>(m_model->LL_MotionsSlot(m_motion_slot)).motion_map();
			for (auto it = names->begin(); !name && it != names->end(); ++it)
				if (it->second == m_motion_idx)
					name = it->first.c_str();
			m_motion_name = name;
			u32 best_len[2] = {0, 0};
			for (u32 i = 0; name && i < g_cfg.rules.size(); ++i)
			{
				const config::rule& r = g_cfg.rules[i];
				if (!PatternMatch(name, r.mask.c_str()))
					continue;
				for (int s = 0; s < 2; ++s)
					if ((r.sides & (1 << s)) && r.mask.size() > best_len[s])
					{
						best_len[s] = r.mask.size();
						m_rule_pose[s] = r.pose;
						m_rule_weight[s] = r.weight;
					}
			}
		}
	}

	const float step = dt / g_cfg.pose_blend_time;
	for (int s = 0; s < 2; ++s)
	{
		int pose = m_rule_pose[s];
		float weight = m_rule_weight[s];
		if (g_cfg.forced_pose[s] != -1)
		{
			pose = g_cfg.forced_pose[s];
			weight = g_cfg.forced_weight[s];
		}
		else if (g_override_pose[s] >= 0 && g_override_weight[s] > 0.f)
		{
			pose = g_override_pose[s];
			weight = g_override_weight[s];
		}
		xr_vector<float>& W = m_pose_weight[s];
		float total = 0.f;
		ZeroMemory(m_pose_flex[s], sizeof(m_pose_flex[s]));
		for (u32 p = 0; p < W.size(); ++p)
		{
			const float target = int(p) == pose ? weight : 0.f;
			W[p] = W[p] < target ? _min(W[p] + step, target) : _max(W[p] - step, target);
			if (W[p] <= 0.f)
				continue;
			total += W[p];
			for (int f = 0; f < 5; ++f)
				for (int j = 0; j < 3; ++j)
					m_pose_flex[s][f][j] += W[p] * g_cfg.poses[p].flex[s][f][j];
		}
		m_pose_total[s] = _min(total, 1.f);
		if (total > 0.f)
			for (int f = 0; f < 5; ++f)
				for (int j = 0; j < 3; ++j)
					m_pose_flex[s][f][j] /= total;
	}
}

void hud_hands_rig::frame_begin()
{
	if (m_frame == Device.dwFrame)
		return;
	m_frame = Device.dwFrame;
	m_dt = clampr(Device.fTimeDelta, 0.f, 0.1f);
	if (m_config_version != g_cfg.version)
		bind_config();
	if (psHudHandsFlags.test(HUD_HANDS_FINGERS) && g_cfg.loaded)
		update_poses(m_dt);
}

void _BCL hud_hands_rig::hand_callback(CBoneInstance* B)
{
	arm* A = static_cast<arm*>(B->callback_param());
	call_previous(B, A, hand_callback);
	// only the real pass over the skeleton (not Bone_GetAnimPos on a copy), only the visible arm
	if (B != A->inst || !psHudHandsFlags.test(HUD_HANDS_TWIST) || !g_cfg.loaded)
		return;
	hud_hands_rig* R = A->owner;
	IKinematics* K = R->m_model->dcast_PKinematics();
	if (!K->LL_GetBoneVisible(A->hand))
		return;
	R->frame_begin();
	CBoneInstance& T = K->LL_GetBoneInstance(A->twist);
	A->added = apply_twist(K->LL_GetBoneInstance(A->forearm).mTransform, B->mTransform, T.mTransform, A->bind,
	                       g_cfg.twist, A->hand_roll, A->twist_roll);
	if (A->added != 0.f) // the twist bone was finished before the hand: its skinning matrix too
		T.mRenderTransform.mul_43(T.mTransform, A->twist_m2b);
}

void _BCL hud_hands_rig::finger_callback(CBoneInstance* B)
{
	joint* J = static_cast<joint*>(B->callback_param());
	call_previous(B, J, finger_callback);
	if (B != J->inst || !psHudHandsFlags.test(HUD_HANDS_FINGERS) || !g_cfg.loaded)
		return;
	hud_hands_rig* R = J->owner;
	IKinematics* K = R->m_model->dcast_PKinematics();
	if (!K->LL_GetBoneVisible(J->id))
		return;
	R->frame_begin();

	// the spring of this finger, stepped once a frame on its base joint, driven by the base's acceleration
	spring& L = R->m_life[J->side][J->finger];
	const Fmatrix& P = K->LL_GetBoneInstance(J->parent).mTransform;
	if (J->j == 0 && L.frame != R->m_frame)
	{
		L.frame = R->m_frame;
		// how open the finger is in the animation: between the open and the grip pose of its base joint
		L.open = 1.f;
		if (g_cfg.life_open_pose >= 0 && g_cfg.life_grip_pose >= 0)
		{
			const float a = g_cfg.poses[g_cfg.life_open_pose].flex[J->side][J->finger][0];
			const float b = g_cfg.poses[g_cfg.life_grip_pose].flex[J->side][J->finger][0];
			if (_abs(b - a) > 1e-3f)
				L.open = 1.f - clampr((finger_flex(P, B->mTransform, J->bind) - a) / (b - a), 0.f, 1.f);
		}
		if (psHudHandsFlags.test(HUD_HANDS_LIFE) && g_cfg.life_gain > 0.f && R->m_dt > 0.f)
		{
			const Fvector& p = B->mTransform.c;
			Fvector vel, acc;
			vel.sub(p, L.p).div(R->m_dt);
			acc.sub(vel, L.vel).div(R->m_dt);
			if (vel.magnitude() > g_cfg.life_speed_max)
				L.history = 0; // a jump (motion switched, model reset): no kick, start over
			if (L.history < 2)
				acc.set(0.f, 0.f, 0.f);
			L.history = _min(L.history + 1, 2);
			L.p.set(p);
			L.vel.set(vel);
			Fvector m;
			B->mTransform.transform_dir(m, J->bind.move);
			const float drive = g_cfg.life_gain * m.dotproduct(acc) / g_cfg.finger_length;
			const int n = _min(iCeil(R->m_dt * 120.f), 12);
			const float h = R->m_dt / float(n);
			for (int i = 0; i < n; ++i)
				spring_step(L.x, L.v, drive, g_cfg.life_w0, g_cfg.life_zeta, h);
			// a runaway (a pause, a huge step) is reset rather than carried on
			if (!_valid(L.x) || _abs(L.x) > 4.f * g_cfg.life_max)
				L.x = L.v = 0.f;
		}
		else
		{
			L.x = L.v = 0.f;
			L.history = 0;
		}
	}

	const float pose_w = R->m_pose_total[J->side];
	// soft limit: never more than life_max, no hard stop at it
	const float life = g_cfg.life_max > 0.f
		                   ? g_cfg.life_max * tanhf(L.x / g_cfg.life_max) * g_cfg.life_share[J->j] * L.open
		                   : 0.f;
	if (pose_w <= 0.f && _abs(life) < 1e-4f)
	{
		J->added = 0.f;
		return;
	}
	J->flex = finger_flex(P, B->mTransform, J->bind);
	J->added = finger_delta(J->flex, R->m_pose_flex[J->side][J->finger][J->j], pose_w, life, J->bind.lo, J->bind.hi);
	if (_abs(J->added) > 1e-5f)
		finger_rotate(B->mTransform, J->bind, J->added);
}

void hud_hands_rig::dump() const
{
	const float r2d = 180.f / PI;
	IKinematics* K = m_model->dcast_PKinematics();
	for (int s = 0; s < 2; ++s)
	{
		const arm* A = m_arms[s];
		if (!A || !K->LL_GetBoneVisible(A->hand))
			continue;
		Msg("* hud_hands %c: hand roll %.1f, twist roll %.1f, added %.1f (deg)", s ? 'r' : 'l', A->hand_roll * r2d,
		    A->twist_roll * r2d, A->added * r2d);
		if (!m_joints[s][0][0])
			continue;
		Msg("* hud_hands %c: pose weight %.2f (rule pose %d, motion %s)", s ? 'r' : 'l', m_pose_total[s], m_rule_pose[s],
		    m_motion_name.size() ? m_motion_name.c_str() : "?");
		for (int f = 0; f < 5; ++f)
		{
			const joint* const* J = m_joints[s][f];
			Msg("* hud_hands %c %-6s flex %5.1f %5.1f %5.1f added %5.1f %5.1f %5.1f spring %5.1f open %.2f",
			    s ? 'r' : 'l', finger_names[f], J[0]->flex * r2d, J[1]->flex * r2d, J[2]->flex * r2d,
			    J[0]->added * r2d, J[1]->added * r2d, J[2]->added * r2d, m_life[s][f].x * r2d, m_life[s][f].open);
		}
	}
}

void hud_hands_rig::selftest()
{
	IKinematics* K = m_model->dcast_PKinematics();
	const u16 n = K->LL_BoneCount();
	const Flags32 saved = psHudHandsFlags;
	auto pass = [&](bool on, xr_vector<Fmatrix>& out) {
		psHudHandsFlags.set(HUD_HANDS_TWIST | HUD_HANDS_FINGERS | HUD_HANDS_LIFE, on);
		K->CalculateBones_Invalidate();
		K->CalculateBones(TRUE);
		out.resize(n);
		for (u16 i = 0; i < n; ++i)
			out[i] = K->LL_GetTransform(i);
	};
	xr_vector<Fmatrix> off1, on, off2;
	pass(false, off1);
	pass(true, on);
	pass(false, off2);
	float off_diff = 0.f, other = 0.f, twist = 0.f, fingers = 0.f;
	u32 bad = 0;
	for (u16 i = 0; i < n; ++i)
	{
		if (memcmp(&off1[i], &off2[i], sizeof(Fmatrix)))
			for (int k = 0; k < 16; ++k)
				off_diff = _max(off_diff, _abs((&off1[i]._11)[k] - (&off2[i]._11)[k]));
		float d = 0.f;
		for (int k = 0; k < 16; ++k)
		{
			const float v = (&on[i]._11)[k];
			if (!_valid(v))
				++bad;
			d = _max(d, _abs(v - (&off1[i]._11)[k]));
		}
		bool is_twist = false, is_finger = false;
		for (int s = 0; s < 2; ++s)
		{
			if (m_arms[s] && m_arms[s]->twist == i)
				is_twist = true;
			for (int f = 0; f < 5; ++f)
				for (int j = 0; j < 3; ++j)
					if (m_joints[s][f][j] && m_joints[s][f][j]->id == i)
						is_finger = true;
		}
		float& slot = is_twist ? twist : (is_finger ? fingers : other);
		slot = _max(slot, d);
	}
	// cost: 500 bone passes each way
	CTimer T;
	float t_off = 0.f, t_on = 0.f;
	for (int r = 0; r < 2; ++r)
	{
		psHudHandsFlags.set(HUD_HANDS_TWIST | HUD_HANDS_FINGERS | HUD_HANDS_LIFE, r == 1);
		T.Start();
		for (int i = 0; i < 500; ++i)
		{
			K->CalculateBones_Invalidate();
			K->CalculateBones(TRUE);
		}
		(r ? t_on : t_off) = T.GetElapsed_sec() / 500.f;
	}
	psHudHandsFlags = saved;
	K->CalculateBones_Invalidate();
	K->CalculateBones(TRUE);
	const bool lv = m_arms[0] && K->LL_GetBoneVisible(m_arms[0]->hand), rv = m_arms[1] && K->LL_GetBoneVisible(m_arms[1]->hand);
	Msg("* hud_hands selftest [arm %s]: off vs off %g, NaN %u; on vs off: other bones %g, twist %g, fingers %g; bone "
	    "pass %.2f us off, %.2f us on", lv ? (rv ? "l+r" : "l") : (rv ? "r" : "-"), off_diff, bad, other, twist, fingers,
	    t_off * 1e6f, t_on * 1e6f);
	dump();
}

namespace
{
class CCC_HudHandsReload : public IConsole_Command
{
public:
	CCC_HudHandsReload(LPCSTR N) : IConsole_Command(N) { bEmptyArgsHandled = TRUE; }
	void Execute(LPCSTR) override { load_config(); }
	void Info(TInfo& I) override { xr_strcpy(I, "re-read configs\\hud_hands.ltx"); }
};

class CCC_HudHandsPose : public IConsole_Command
{
public:
	CCC_HudHandsPose(LPCSTR N) : IConsole_Command(N) {}
	void Execute(LPCSTR args) override
	{
		string64 sides, pose, weight;
		_GetItem(args, 0, sides, ' ');
		_GetItem(args, 1, pose, ' ');
		_GetItem(args, 2, weight, ' ');
		int p = -1;
		if (!xr_strcmp(pose, "off"))
			p = -2;
		else if (xr_strcmp(pose, "rules"))
		{
			p = find_pose(pose);
			if (p < 0)
			{
				InvalidSyntax();
				return;
			}
		}
		const float w = weight[0] ? clampr(float(atof(weight)), 0.f, 1.f) : 1.f;
		for (int s = 0; s < 2; ++s)
			if (strchr(sides, s ? 'r' : 'l'))
			{
				g_cfg.forced_pose[s] = p;
				g_cfg.forced_weight[s] = p == -2 ? 0.f : w;
			}
	}
	void Info(TInfo& I) override
	{
		xr_strcpy(I, "<l|r|lr> <pose|off|rules> [weight 0..1]: off = no pose, rules = hud_hands.ltx rules again");
	}
};

class CCC_HudHandsDump : public IConsole_Command
{
public:
	CCC_HudHandsDump(LPCSTR N) : IConsole_Command(N) { bEmptyArgsHandled = TRUE; }
	void Execute(LPCSTR) override
	{
		for (u32 i = 0; i < g_rigs.size(); ++i)
			g_rigs[i]->dump();
	}
};
class CCC_HudHandsSelftest : public IConsole_Command
{
public:
	CCC_HudHandsSelftest(LPCSTR N) : IConsole_Command(N) { bEmptyArgsHandled = TRUE; }
	void Execute(LPCSTR) override
	{
		for (u32 i = 0; i < g_rigs.size(); ++i)
			g_rigs[i]->selftest();
	}
};
} // namespace

void hud_hands_override_pose(int side, LPCSTR name, float weight)
{
	g_override_pose[side] = (weight > 0.f && name && *name) ? find_pose(name) : -1;
	g_override_weight[side] = weight;
}

void hud_hands_register_console_commands()
{
	CMD3(CCC_Mask, "hud_hands_twist", &psHudHandsFlags, HUD_HANDS_TWIST);
	CMD3(CCC_Mask, "hud_hands_fingers", &psHudHandsFlags, HUD_HANDS_FINGERS);
	CMD3(CCC_Mask, "hud_hands_finger_life", &psHudHandsFlags, HUD_HANDS_LIFE);
	CMD1(CCC_HudHandsReload, "hud_hands_reload");
	CMD1(CCC_HudHandsPose, "hud_hands_pose");
	CMD1(CCC_HudHandsDump, "hud_hands_dump");
	CMD1(CCC_HudHandsSelftest, "hud_hands_selftest");
}
