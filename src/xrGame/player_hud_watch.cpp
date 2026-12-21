#include "stdafx.h"
#include "pch_script.h"
#include "player_hud_watch.h"
#include "player_hud.h"
#include "player_hud_hands.h"
#include "player_hud_hands_math.h"
#include "Actor.h"
#include "Inventory.h"
#include "Weapon.h"
#include "CustomDevice.h"
#include "HudItem.h"
#include "Level.h"
#include "xr_level_controller.h"
#include "script_attachment_manager.h"
#include "ui/UIScriptWnd.h"
#include "../xrServerEntities/script_engine.h"
#include "../xrEngine/xr_ioconsole.h"
#include "../xrEngine/xr_ioc_cmd.h"
#include "../Include/xrRender/Kinematics.h"
#include "../Include/xrRender/KinematicsAnimated.h"
#include "../Include/xrRender/UIRender.h"
#include "ai_space.h"

using namespace hud_hands_math;

namespace hud_watch
{
namespace
{
// configs\coop_watch.ltx [coop_watch]
struct config
{
	bool loaded = false;
	shared_str item; // the inventory item that makes the watch work
	shared_str attachment; // the script attachment of the watch (coop_watch.script)
	float tap_time = 0.25f; // a press shorter than this is a glance
	float glance_time = 3.f; // a glance stays this long after a tap
	float glance_in = 0.25f, glance_out = 0.25f, full_in = 0.35f, full_out = 0.3f; // seconds
	Fmatrix glance_frame, full_frame; // the watch in the HUD frame
	Fmatrix rhand_frame; // the right hand in the watch's frame (full mode)
	Fvector wpn_pos = {0.f, 0.f, 0.f}, wpn_rot = {0.f, 0.f, 0.f}; // the weapon's glance offset (rot in radians)
	Fmatrix watch_offset; // the watch on l_forearm_twist when the attachment is not found
	Fvector lwrist = {0.f, 0.f, 0.f}, rwrist = {0.f, 0.f, 0.f}; // hands against the forearm (radians, hpb)
	float dispersion = 1.f; // glance: x(1 + dispersion * weight)
	float full_move = 0.6f; // full mode: x walk speed
	bool full_latch = false; // full mode stays after the key is let go, until the next press
	float shoulder_slide = 0.15f; // how far the shoulder may move to let the hand reach, m
	shared_str lpose, rpose;
	shared_str empty_motion; // the hands' motion while the watch is up with nothing in them
	float lpose_w = 0.f, rpose_w = 0.f;
	shared_str face_functor; // Lua: returns the face window (CUIScriptWnd)
	shared_str input_functor; // Lua: (kind, value) kind "wheel" (+1/-1), "click", "mode" (0 off, 1 glance, 2 full)
	float screen_hz = 15.f; // the face's redraws per second while the watch is down
	// where the watch sits, found from each hands model's bind pose: on the forearm's axis wrist_gap from the hand,
	// the face toward the palm (face_side palm, worn tactically) or the back of the hand; face_roll turns it round
	// the forearm; palm_flip if a hands model's palm is found on the wrong side
	bool face_palm = true;
	bool palm_flip = false;
	float wrist_gap = 0.045f;
	float face_roll = 0.f; // radians
	// glance: the arm's own pose, the face turned toward the eye by at most glance_turn, lifted by glance_lift (HUD
	// frame, m) and brought glance_pull nearer the eye; glance_upright of the way 12 o'clock goes up
	bool glance_turn_mode = true;
	float glance_turn = 1.f; // radians
	Fvector glance_lift = {0.f, 0.f, 0.f};
	float glance_pull = 0.f;
	float glance_upright = 0.5f;
	// when the animation keeps the hand out of sight (a one-handed pistol, the hand down) the glance goes to
	// glance_pos/rot instead: fully once the watch is glance_low_span (height/depth) below glance_low
	float glance_low = -0.3f, glance_low_span = 0.15f;
	bool debug = false;
};
config g_cfg;

Fmatrix frame_of(const Fvector& pos, const Fvector& hpb_deg)
{
	// rot 0: the face to the camera, 12 o'clock up, 3 o'clock right. The watch model: face +y, 3 o'clock +z,
	// 12 o'clock -x.
	Fmatrix base;
	base.identity();
	base.i.set(0.f, -1.f, 0.f);
	base.j.set(0.f, 0.f, -1.f);
	base.k.set(1.f, 0.f, 0.f);
	Fmatrix r;
	r.setHPB(deg2rad(hpb_deg.x), deg2rad(hpb_deg.y), deg2rad(hpb_deg.z));
	Fmatrix m;
	m.mul_43(r, base);
	m.c.set(pos);
	return m;
}

Fmatrix plain_frame(const Fvector& pos, const Fvector& hpb_deg)
{
	Fmatrix m;
	m.setHPB(deg2rad(hpb_deg.x), deg2rad(hpb_deg.y), deg2rad(hpb_deg.z));
	m.c.set(pos);
	return m;
}

Fvector read_vec(CInifile& ini, LPCSTR S, LPCSTR key, LPCSTR def)
{
	LPCSTR s = ini.line_exist(S, key) ? ini.r_string(S, key) : def;
	string64 item;
	Fvector v;
	v.x = float(atof(_GetItem(s, 0, item)));
	v.y = float(atof(_GetItem(s, 1, item)));
	v.z = float(atof(_GetItem(s, 2, item)));
	return v;
}

float read_float(CInifile& ini, LPCSTR S, LPCSTR key, float def)
{
	return ini.line_exist(S, key) ? ini.r_float(S, key) : def;
}

shared_str read_str(CInifile& ini, LPCSTR S, LPCSTR key, LPCSTR def)
{
	return ini.line_exist(S, key) ? ini.r_string(S, key) : def;
}

void load_config()
{
	config& c = g_cfg;
	c = config();
	string_path path;
	if (!FS.exist(path, "$game_config$", "coop_watch.ltx"))
	{
		Msg("~ watch: no configs\\coop_watch.ltx, the watch is off");
		return;
	}
	CInifile::InvalidateCache(path);
	CInifile ini(path, TRUE, TRUE, FALSE);
	LPCSTR S = "coop_watch";
	if (!ini.section_exist(S))
		return;
	c.item = read_str(ini, S, "item", "coop_smartwatch");
	c.attachment = read_str(ini, S, "attachment", "coop_watch");
	c.tap_time = read_float(ini, S, "tap_time", 0.25f);
	c.glance_time = read_float(ini, S, "glance_time", 3.f);
	c.glance_in = _max(read_float(ini, S, "glance_in_time", 0.25f), 0.01f);
	c.glance_out = _max(read_float(ini, S, "glance_out_time", 0.25f), 0.01f);
	c.full_in = _max(read_float(ini, S, "full_in_time", 0.35f), 0.01f);
	c.full_out = _max(read_float(ini, S, "full_out_time", 0.3f), 0.01f);
	c.glance_frame = frame_of(read_vec(ini, S, "glance_pos", "-0.05, -0.08, 0.25"), read_vec(ini, S, "glance_rot", "0, 0, 0"));
	c.full_frame = frame_of(read_vec(ini, S, "full_pos", "0, -0.03, 0.2"), read_vec(ini, S, "full_rot", "0, 0, 0"));
	c.rhand_frame = plain_frame(read_vec(ini, S, "rhand_pos", "0.05, 0, 0"), read_vec(ini, S, "rhand_rot", "0, 0, 0"));
	c.wpn_pos = read_vec(ini, S, "weapon_pos", "0.02, 0.04, -0.02");
	Fvector r = read_vec(ini, S, "weapon_rot", "0, -8, 0");
	c.wpn_rot.set(deg2rad(r.x), deg2rad(r.y), deg2rad(r.z));
	c.watch_offset = plain_frame(read_vec(ini, S, "attach_pos", "0, 0, 0"), read_vec(ini, S, "attach_rot", "90, 0, 90"));
	r = read_vec(ini, S, "lwrist_rot", "0, 0, 0");
	c.lwrist.set(deg2rad(r.x), deg2rad(r.y), deg2rad(r.z));
	r = read_vec(ini, S, "rwrist_rot", "0, 0, 0");
	c.rwrist.set(deg2rad(r.x), deg2rad(r.y), deg2rad(r.z));
	c.dispersion = read_float(ini, S, "glance_dispersion", 1.f);
	c.full_move = read_float(ini, S, "full_move_factor", 0.6f);
	c.full_latch = !!READ_IF_EXISTS((&ini), r_bool, S, "full_latch", false);
	c.shoulder_slide = read_float(ini, S, "shoulder_slide", 0.15f);
	c.lpose = read_str(ini, S, "lhand_pose", "relaxed");
	c.rpose = read_str(ini, S, "rhand_pose", "point");
	c.lpose_w = read_float(ini, S, "lhand_pose_weight", 1.f);
	c.rpose_w = read_float(ini, S, "rhand_pose_weight", 1.f);
	c.empty_motion = read_str(ini, S, "empty_motion", "pda_idle");
	c.face_functor = read_str(ini, S, "face_functor", "coop_watch_face.window");
	c.input_functor = read_str(ini, S, "input_functor", "coop_watch.on_input");
	c.screen_hz = read_float(ini, S, "screen_hz", 15.f);
	c.face_palm = xr_strcmp(read_str(ini, S, "face_side", "palm"), "back") != 0;
	c.palm_flip = !!READ_IF_EXISTS((&ini), r_bool, S, "palm_flip", false);
	c.wrist_gap = read_float(ini, S, "wrist_gap", 0.045f);
	c.face_roll = deg2rad(read_float(ini, S, "face_roll", 0.f));
	c.glance_turn_mode = xr_strcmp(read_str(ini, S, "glance_mode", "turn"), "frame") != 0;
	c.glance_turn = deg2rad(read_float(ini, S, "glance_turn", 60.f));
	c.glance_lift = read_vec(ini, S, "glance_lift", "0, 0.015, -0.02");
	c.glance_pull = read_float(ini, S, "glance_pull", 0.f);
	c.glance_upright = read_float(ini, S, "glance_upright", 0.5f);
	c.glance_low = read_float(ini, S, "glance_low", -0.3f);
	c.glance_low_span = _max(read_float(ini, S, "glance_low_span", 0.15f), 0.01f);
	c.debug = !!READ_IF_EXISTS((&ini), r_bool, S, "debug", false);
	c.loaded = true;
}

// ---- state ---------------------------------------------------------------------------------------------------------
EMode g_mode = eOff;
bool g_key_down = false;
u32 g_key_time = 0; // when the key went down
u32 g_glance_until = 0;
float g_w = 0.f; // the watch's weight on the left arm (0..1)
float g_full = 0.f; // glance (0) .. full (1)
float g_wr = 0.f; // the right arm's weight: only with nothing in the right hand
bool g_empty_motion = false; // the hands play cfg.empty_motion (nothing in them, the watch up)
u16 g_prev_slot = NO_ACTIVE_SLOT; // the slot to take back after the full mode
bool g_holstered = false; // the full mode put the weapon away
xr_object_id g_device = OBJECT_ID_NONE; // the device (detector) the watch took out of the left hand

void notify(LPCSTR kind, int value)
{
	if (!g_cfg.loaded || !g_cfg.input_functor.size())
		return;
	::luabind::functor<void> f;
	if (ai().script_engine().functor(g_cfg.input_functor.c_str(), f))
		f(kind, value);
}

void set_mode(EMode m)
{
	if (g_mode == m)
		return;
	if (g_cfg.debug)
		Msg("watch: mode %d -> %d", int(g_mode), int(m));
	g_mode = m;
	notify("mode", int(m));
}

bool actor_ok()
{
	return g_actor && g_actor->g_Alive() && !g_actor->Holder() && g_player_hud;
}

bool has_watch()
{
	return g_cfg.loaded && g_actor && (!g_cfg.item.size() || g_actor->inventory().GetItemFromInventory(g_cfg.item.c_str()));
}

void start_full()
{
	CInventory& inv = g_actor->inventory();
	g_prev_slot = inv.GetActiveSlot();
	if (g_prev_slot != NO_ACTIVE_SLOT)
	{
		inv.Activate(NO_ACTIVE_SLOT);
		g_holstered = true;
	}
	g_actor->StopSprint();
	set_mode(eFull);
}

void leave()
{
	if (g_mode == eFull && g_holstered && g_actor)
	{
		CInventory& inv = g_actor->inventory();
		if (inv.GetActiveSlot() == NO_ACTIVE_SLOT && inv.GetNextActiveSlot() == NO_ACTIVE_SLOT &&
			g_prev_slot != NO_ACTIVE_SLOT && inv.ItemFromSlot(g_prev_slot))
			inv.Activate(g_prev_slot);
	}
	g_holstered = false;
	g_prev_slot = NO_ACTIVE_SLOT;
	set_mode(eOff);
}

void put_device_back()
{
	if (g_device == OBJECT_ID_NONE || !g_actor)
		return;
	CCustomDevice* dev = smart_cast<CCustomDevice*>(Level().Objects.net_Find(g_device));
	g_device = OBJECT_ID_NONE;
	if (dev && dev->H_Parent() == g_actor && dev->m_pInventory && dev->CurrPlace() == eItemPlaceSlot)
		dev->ShowDevice(false);
}

float ease(float t)
{
	clamp(t, 0.f, 1.f);
	return t * t * (3.f - 2.f * t);
}

// ---- IK on the arms ------------------------------------------------------------------------------------------------
// Each arm: upperarm, forearm, twist and hand are blended (in their parent's frame) from what the animation made
// toward the IK pose by the arm's weight. The forearm comes from the target (the watch for the left arm, the hand for
// the right one); the elbow is the forearm's origin, the upper arm turns toward it and its root (the shoulder, off
// screen) slides along to keep its length.
struct arm;
struct hook
{
	arm* owner;
	int which; // 0 upperarm, 1 forearm, 2 twist, 3 hand
	CBoneInstance* inst;
	BoneCallback prev;
	void* prev_param;
	u32 prev_type;
	BOOL prev_overwrite;
};

struct arm
{
	IKinematics* K = nullptr;
	int side = 0; // 0 left, 1 right
	u16 upper = BI_NONE, fore = BI_NONE, twist = BI_NONE, hand = BI_NONE;
	Fmatrix L_fore, L_twist, L_hand; // bind locals (forearm in upperarm, twist and hand in forearm)
	float len_upper = 0.f;
	hook hooks[4];
	// this frame
	float w = 0.f;
	float hand_w = 1.f; // the hand's own share (the glance keeps the animation's hand against the forearm)
	Fmatrix T_fore, T_twist, T_hand; // targets in the model's space
	// what the animation made (before our changes), model space, from the last frame
	Fmatrix U_anim, F_anim, Tw_local;
	bool have_anim = false;
	Fmatrix O_auto; // left arm: the watch on the twist bone found from the bind pose
	bool has_auto = false;
};

arm* g_arms[2] = {nullptr, nullptr};

// CBoneData::bind_transform is the bone in its parent's frame (m2b_transform is the model-space inverse)
void bind_local(IKinematics* K, u16 bone, Fmatrix& out) { out = K->LL_GetData(bone).bind_transform; }

void rotate_onto(Fmatrix& r, const Fvector& a, const Fvector& b)
{
	Fvector axis;
	axis.crossproduct(a, b);
	const float s = axis.magnitude();
	const float c = a.dotproduct(b);
	if (s < 1e-6f)
	{
		r.identity();
		return;
	}
	axis.div(s);
	const float angle = atan2f(s, c);
	axis_rotation(r, axis, angle);
	Fvector t;
	r.transform_dir(t, a);
	if (t.dotproduct(b) < c) // the other sign is the right one
		axis_rotation(r, axis, -angle);
}

void blend_into(CBoneInstance* B, const Fmatrix& parent, const Fmatrix& target, float w)
{
	Fmatrix inv;
	inv.invert(parent);
	Fmatrix lb, lt;
	lb.mul_43(inv, B->mTransform);
	lt.mul_43(inv, target);
	Fquaternion qb, qt, q;
	quat_of(lb, qb);
	quat_of(lt, qt);
	q.slerp(qb, qt, w);
	Fmatrix l;
	l.rotation(q);
	l.c.lerp(lb.c, lt.c, w);
	B->mTransform.mul_43(parent, l);
}

void _BCL arm_callback(CBoneInstance* B)
{
	hook* H = static_cast<hook*>(B->callback_param());
	arm* A = H->owner;
	const bool real = (B == H->inst);
	if (real)
	{
		// the animation's own pose: the upper arm's parent is not ours, the others are parent(ours) * local(anim)
		if (H->which == 0)
			A->U_anim = B->mTransform;
		else if (H->which == 1)
		{
			Fmatrix inv, loc;
			inv.invert(A->K->LL_GetBoneInstance(A->upper).mTransform);
			loc.mul_43(inv, B->mTransform);
			A->F_anim.mul_43(A->U_anim, loc);
		}
		else if (H->which == 2)
		{
			Fmatrix inv;
			inv.invert(A->K->LL_GetBoneInstance(A->fore).mTransform);
			A->Tw_local.mul_43(inv, B->mTransform);
			A->have_anim = true;
		}
	}
	if (real && A->w > 0.f)
	{
		const u16 id = H->which == 0 ? A->upper : (H->which == 1 ? A->fore : (H->which == 2 ? A->twist : A->hand));
		const Fmatrix& parent = A->K->LL_GetBoneInstance(A->K->LL_GetData(id).GetParentID()).mTransform;
		switch (H->which)
		{
		case 0:
		{
			// the upper arm toward the elbow, its root slid to keep the length
			const Fvector elbow = A->T_fore.c;
			Fvector from = B->mTransform.c;
			Fvector cur_dir;
			B->mTransform.transform_dir(cur_dir, A->L_fore.c);
			cur_dir.normalize_safe();
			Fvector dir;
			dir.sub(elbow, from).normalize_safe();
			Fmatrix r;
			rotate_onto(r, cur_dir, dir);
			Fmatrix T;
			Fmatrix rot = B->mTransform;
			rot.c.set(0.f, 0.f, 0.f);
			T.mul_43(r, rot);
			Fvector root;
			root.mad(elbow, dir, -A->len_upper);
			Fvector slide;
			slide.sub(root, from);
			const float d = slide.magnitude();
			if (d > g_cfg.shoulder_slide && d > EPS)
				slide.mul(g_cfg.shoulder_slide / d);
			T.c.add(from, slide);
			blend_into(B, parent, T, A->w);
			break;
		}
		case 1: blend_into(B, parent, A->T_fore, A->w); break;
		case 2: blend_into(B, parent, A->T_twist, A->w); break;
		case 3:
			if (A->hand_w > 0.f)
				blend_into(B, parent, A->T_hand, A->w * A->hand_w);
			break;
		}
	}
	if (H->prev)
	{
		B->set_callback(H->prev_type, H->prev, H->prev_param, H->prev_overwrite);
		H->prev(B);
		B->set_callback(bctCustom, arm_callback, H, H->prev_overwrite);
	}
	// the hands rig's hand callback (before ours in the chain) rolls the twist bone after the hand: the watch sits on
	// the twist bone, so it is put back where the IK wants it
	if (real && A->w > 0.f && H->which == 3)
	{
		CBoneInstance& T = A->K->LL_GetBoneInstance(A->twist);
		const Fmatrix& fore = A->K->LL_GetBoneInstance(A->fore).mTransform;
		blend_into(&T, fore, A->T_twist, A->w);
		T.mRenderTransform.mul_43(T.mTransform, A->K->LL_GetData(A->twist).m2b_transform);
	}
}

// a bone in the model's space in the bind pose
Fmatrix bind_model(IKinematics* K, u16 bone)
{
	Fmatrix m = K->LL_GetData(bone).bind_transform;
	for (u16 p = K->LL_GetData(bone).GetParentID(); p != BI_NONE; p = K->LL_GetData(p).GetParentID())
		m.mulA_43(K->LL_GetData(p).bind_transform);
	return m;
}

// the watch's frame on the twist bone: on the line elbow (forearm) -> hand wrist_gap before the hand (the twist bone
// may sit at the wrist itself), 3 o'clock toward the hand,
// the face out of the palm (or the back). The palm's side: across the knuckles (bip01_l_finger1 -> 4) x the forearm, the
// side the fingers curl to in the bind pose.
bool auto_offset(IKinematics* K, arm* A, Fmatrix& O)
{
	const u16 index = K->LL_BoneID("bip01_l_finger1"), little = K->LL_BoneID("bip01_l_finger4");
	if (index == BI_NONE || little == BI_NONE)
	{
		Msg("! watch: no bip01_l_finger1/4 in the hands, the watch's place comes from coop_watch.ltx");
		return false;
	}
	const Fmatrix tw = bind_model(K, A->twist), hd = bind_model(K, A->hand), fo = bind_model(K, A->fore);
	Fvector axis;
	axis.sub(hd.c, fo.c);
	const float len = axis.magnitude();
	if (len < 0.05f)
	{
		Msg("! watch: the hands' forearm is %.3f m long, the watch's place comes from coop_watch.ltx", len);
		return false;
	}
	axis.div(len);
	Fvector across, n;
	across.sub(bind_model(K, little).c, bind_model(K, index).c);
	n.crossproduct(axis, across);
	if (n.magnitude() < 1e-4f)
		return false;
	n.normalize();
	float curl = 0.f;
	for (int f = 1; f <= 4; ++f)
	{
		string32 b, t;
		xr_sprintf(b, "bip01_l_finger%d", f);
		xr_sprintf(t, "bip01_l_finger%d2", f);
		const u16 ib = K->LL_BoneID(b), it = K->LL_BoneID(t);
		if (ib == BI_NONE || it == BI_NONE)
			continue;
		Fvector d;
		d.sub(bind_model(K, it).c, bind_model(K, ib).c);
		curl += d.dotproduct(n);
	}
	if (curl < 0.f)
		n.invert();
	if (g_cfg.palm_flip)
		n.invert();
	if (!g_cfg.face_palm)
		n.invert();
	if (g_cfg.face_roll != 0.f)
	{
		Fmatrix r;
		axis_rotation(r, axis, g_cfg.face_roll);
		r.transform_dir(n);
	}
	Fmatrix W;
	W.identity();
	W.k.set(axis);
	W.j.set(n);
	W.i.crossproduct(W.j, W.k);
	W.c.mad(hd.c, axis, -_min(g_cfg.wrist_gap, len));
	Fmatrix inv;
	inv.invert(tw);
	O.mul_43(inv, W);
	if (g_cfg.debug)
		Msg("watch: forearm %.3f m, twist %.3f m from the hand, curl %.4f, on the twist %.3f %.3f %.3f", len,
			tw.c.distance_to(hd.c), curl, O.c.x, O.c.y, O.c.z);
	return true;
}

arm* make_arm(IKinematicsAnimated* model, int side)
{
	IKinematics* K = model->dcast_PKinematics();
	const char c = side ? 'r' : 'l';
	string64 n;
	arm* A = xr_new<arm>();
	A->K = K;
	A->side = side;
	xr_sprintf(n, "%c_upperarm", c);
	A->upper = K->LL_BoneID(n);
	xr_sprintf(n, "%c_forearm", c);
	A->fore = K->LL_BoneID(n);
	xr_sprintf(n, "%c_forearm_twist", c);
	A->twist = K->LL_BoneID(n);
	xr_sprintf(n, "%c_hand", c);
	A->hand = K->LL_BoneID(n);
	if (A->upper == BI_NONE || A->fore == BI_NONE || A->twist == BI_NONE || A->hand == BI_NONE ||
		K->LL_GetData(A->fore).GetParentID() != A->upper || K->LL_GetData(A->twist).GetParentID() != A->fore ||
		K->LL_GetData(A->hand).GetParentID() != A->fore)
	{
		xr_delete(A);
		return nullptr; // another skeleton
	}
	bind_local(K, A->fore, A->L_fore);
	bind_local(K, A->twist, A->L_twist);
	bind_local(K, A->hand, A->L_hand);
	A->len_upper = A->L_fore.c.magnitude();
	if (side == 0)
		A->has_auto = auto_offset(K, A, A->O_auto);
	const u16 ids[4] = {A->upper, A->fore, A->twist, A->hand};
	for (int i = 0; i < 4; ++i)
	{
		hook& H = A->hooks[i];
		CBoneInstance& I = K->LL_GetBoneInstance(ids[i]);
		H.owner = A;
		H.which = i;
		H.inst = &I;
		H.prev = I.callback();
		H.prev_param = I.callback_param();
		H.prev_type = I.callback_type();
		H.prev_overwrite = I.callback_overwrite();
		I.set_callback(bctCustom, arm_callback, &H, H.prev_overwrite);
	}
	return A;
}

void free_arm(arm*& A)
{
	if (!A)
		return;
	for (int i = 0; i < 4; ++i)
	{
		hook& H = A->hooks[i];
		if (H.inst && H.inst->callback() == arm_callback && H.inst->callback_param() == &H)
		{
			if (H.prev)
				H.inst->set_callback(H.prev_type, H.prev, H.prev_param, H.prev_overwrite);
			else
				H.inst->reset_callback();
		}
	}
	xr_delete(A);
}

// the watch's frame on l_forearm_twist: the attachment's own offset without its scale
Fmatrix watch_offset()
{
	if (g_actor && g_cfg.attachment.size())
	{
		auto* atts = g_actor->GetAttachments();
		auto it = atts->find(g_cfg.attachment);
		if (it != atts->end())
		{
			Fmatrix m = it->second->GetOffset();
			m.i.normalize_safe();
			m.j.normalize_safe();
			m.k.normalize_safe();
			return m;
		}
	}
	return g_cfg.watch_offset;
}

void lerp_frame(Fmatrix& out, const Fmatrix& a, const Fmatrix& b, float t)
{
	Fquaternion qa, qb, q;
	quat_of(a, qa);
	quat_of(b, qb);
	q.slerp(qa, qb, t);
	out.rotation(q);
	out.c.lerp(a.c, b.c, t);
}
} // namespace

// the glance: the watch where the animation has it, its face turned toward the eye (at most glance_turn), 12 o'clock
// partly upright, lifted and pulled nearer; all in the left model's space
void glance_target(arm* A, const Fmatrix& O, const Fmatrix& inv_attach, Fmatrix& out)
{
	Fmatrix W;
	W.mul_43(A->F_anim, A->Tw_local);
	W.mulB_43(O);
	Fvector cam, lift, up;
	inv_attach.transform_tiny(cam, Fvector().set(0.f, 0.f, 0.f));
	inv_attach.transform_dir(lift, g_cfg.glance_lift);
	inv_attach.transform_dir(up, Fvector().set(0.f, 1.f, 0.f));
	Fvector p;
	p.add(W.c, lift);
	Fvector to;
	to.sub(cam, p);
	const float d = to.magnitude();
	if (d < EPS)
	{
		out = W;
		return;
	}
	to.div(d);
	if (g_cfg.glance_pull > 0.f)
		p.mad(to, _min(g_cfg.glance_pull, d * 0.5f));
	Fmatrix rot = W;
	rot.c.set(0.f, 0.f, 0.f);
	rot.i.normalize_safe();
	rot.j.normalize_safe();
	rot.k.normalize_safe();
	// the face toward the eye
	{
		Fmatrix r;
		rotate_onto(r, rot.j, to);
		const float angle = acosf(clampr(rot.j.dotproduct(to), -1.f, 1.f));
		if (angle > g_cfg.glance_turn && angle > EPS)
		{
			Fquaternion qi, qr, q;
			qi.identity();
			quat_of(r, qr);
			q.slerp(qi, qr, g_cfg.glance_turn / angle);
			r.rotation(q);
		}
		Fmatrix t;
		t.mul_43(r, rot);
		rot = t;
	}
	// 12 o'clock (-x) toward the screen's up, round the face's normal
	if (g_cfg.glance_upright > 0.f)
	{
		Fvector twelve, want;
		twelve.invert(rot.i);
		want.mad(up, rot.j, -up.dotproduct(rot.j));
		if (want.magnitude() > 0.1f)
		{
			want.normalize();
			Fmatrix r;
			rotate_onto(r, twelve, want);
			Fquaternion qi, qr, q;
			qi.identity();
			quat_of(r, qr);
			q.slerp(qi, qr, clampr(g_cfg.glance_upright, 0.f, 1.f));
			r.rotation(q);
			Fmatrix t;
			t.mul_43(r, rot);
			rot = t;
		}
	}
	out = rot;
	out.c.set(p);
}

void on_hands_load(IKinematicsAnimated* model, IKinematicsAnimated* model_2)
{
	if (!g_cfg.loaded)
		load_config();
	on_hands_unload();
	g_arms[1] = make_arm(model, 1); // the right arm is the first model's
	g_arms[0] = make_arm(model_2, 0);
}

void on_hands_unload()
{
	free_arm(g_arms[0]);
	free_arm(g_arms[1]);
}

void update(player_hud* hud, const Fmatrix& cam, Fmatrix& trans, const Fmatrix& trans_2, const Fmatrix& attach_offset,
	const Fmatrix& attach_offset_2)
{
	if (!g_cfg.loaded)
		return;
	const float dt = Device.fTimeDelta;

	// ---- the state
	if (g_mode != eOff && !actor_ok())
		leave();
	if (g_mode != eOff)
	{
		CInventoryItem* active = g_actor->inventory().ActiveItem();
		CWeapon* wpn = smart_cast<CWeapon*>(active);
		if (g_mode == eGlance)
		{
			if (g_key_down && Device.dwTimeGlobal - g_key_time >= u32(g_cfg.tap_time * 1000.f))
				start_full();
			else if (!g_key_down && Device.dwTimeGlobal >= g_glance_until)
				leave();
			else if (wpn && (wpn->IsZoomed() || wpn->GetState() == CWeapon::eReload || wpn->GetState() == CWeapon::eSwitch))
				leave();
			else if (g_actor->MovingState() & mcSprint)
				leave();
		}
		else if (g_mode == eFull)
		{
			if (!g_key_down && !g_cfg.full_latch)
				leave();
			else if (g_holstered && active && g_actor->inventory().GetActiveSlot() != NO_ACTIVE_SLOT &&
				g_actor->inventory().GetNextActiveSlot() == g_actor->inventory().GetActiveSlot()) // not while the weapon goes away
			{
				// the player took something into the hands: that ends the full mode, nothing to give back
				g_holstered = false;
				g_prev_slot = NO_ACTIVE_SLOT;
				leave();
			}
		}
	}

	// the left hand's device goes down first
	attachable_hud_item* i1 = hud->attached_item(1);
	if (g_mode != eOff && i1)
	{
		CCustomDevice* dev = smart_cast<CCustomDevice*>(i1->m_parent_hud_item);
		if (dev && dev->GetState() != CHUDState::eHiding && dev->GetState() != CHUDState::eHidden)
		{
			g_device = dev->ID();
			dev->HideDevice(true);
		}
	}

	// ---- the weights
	const bool left_free = !hud->attached_item(1);
	const float w_target = (g_mode != eOff && left_free) ? 1.f : 0.f;
	const float in = g_mode == eFull ? g_cfg.full_in : g_cfg.glance_in;
	const float out = g_full > 0.5f ? g_cfg.full_out : g_cfg.glance_out;
	g_w = w_target > g_w ? _min(g_w + dt / in, w_target) : _max(g_w - dt / out, w_target);
	const float f_target = g_mode == eFull ? 1.f : (g_mode == eGlance ? 0.f : g_full);
	g_full = f_target > g_full ? _min(g_full + dt / g_cfg.full_in, f_target) : _max(g_full - dt / g_cfg.full_in, f_target);
	if (g_mode == eOff && g_w <= 0.f)
	{
		g_full = 0.f;
		put_device_back();
	}

	const bool right_free = !hud->attached_item(0);
	const float wr_target = (g_mode == eFull && right_free && left_free) ? 1.f : 0.f; // the buttons: full mode only
	g_wr = wr_target > g_wr ? _min(g_wr + dt / g_cfg.full_in, wr_target) : _max(g_wr - dt / g_cfg.full_out, wr_target);

	// nothing in the hands: they play "hand_idle_doun" (out of sight); the watch needs them up
	if (right_free && left_free)
	{
		if (g_mode != eOff && !g_empty_motion && g_cfg.empty_motion.size())
		{
			const MotionID M = hud->m_model->ID_Cycle_Safe(g_cfg.empty_motion.c_str());
			if (M.valid())
			{
				hud->m_model->PlayCycle(0, M, FALSE);
				hud->m_model->PlayCycle(2, M, FALSE);
				hud->m_model_2->PlayCycle(0, M, FALSE);
				hud->m_model_2->PlayCycle(1, M, FALSE);
				hud->m_model_2->PlayCycle(2, M, FALSE);
				g_empty_motion = true;
			}
			else if (g_cfg.debug)
				Msg("! watch: no motion [%s] in the hands", g_cfg.empty_motion.c_str());
		}
		else if (g_mode == eOff && g_empty_motion && g_w <= 0.f && g_wr <= 0.f)
		{
			hud->m_model->PlayCycle("hand_idle_doun");
			hud->m_model_2->PlayCycle("hand_idle_doun");
			g_empty_motion = false;
		}
	}
	else
		g_empty_motion = false; // an item plays its own motions

	const float w = ease(g_w);
	const float wr = ease(g_wr);

	// ---- the weapon's glance offset (item 0 in the glance)
	const float wg = w * (1.f - ease(g_full));
	if (wg > 0.f && hud->attached_item(0))
	{
		Fmatrix off;
		off.setHPB(g_cfg.wpn_rot.x * wg, g_cfg.wpn_rot.y * wg, g_cfg.wpn_rot.z * wg);
		off.c.set(g_cfg.wpn_pos.x * wg, g_cfg.wpn_pos.y * wg, g_cfg.wpn_pos.z * wg);
		trans.mulB_43(off);
	}

	// ---- the arms' targets
	Fmatrix O = watch_offset(), O_inv;
	O_inv.invert(O);
	// the left model's space from the eye's frame (the camera; trans_2 carries the weapon's own offsets, aim and sway)
	Fmatrix inv_attach;
	{
		Fmatrix model2, inv_model2;
		model2.mul_43(trans_2, attach_offset_2);
		inv_model2.invert(model2);
		inv_attach.mul_43(inv_model2, cam);
	}
	Fmatrix watch_model; // the watch in the left model's space
	{
		Fmatrix full_m, glance_m;
		full_m.mul_43(inv_attach, g_cfg.full_frame);
		Fmatrix fixed_m;
		fixed_m.mul_43(inv_attach, g_cfg.glance_frame);
		// empty hands: the idle motion holds them out of sight, so the fixed place and a straight hand
		if (g_cfg.glance_turn_mode && g_arms[0] && g_arms[0]->have_anim && !(right_free && left_free))
		{
			glance_target(g_arms[0], O, inv_attach, glance_m);
			// the animation's watch out of sight below: toward the fixed glance place
			Fmatrix W;
			W.mul_43(g_arms[0]->F_anim, g_arms[0]->Tw_local);
			W.mulB_43(O);
			Fvector p;
			Fmatrix to_eye;
			to_eye.invert(inv_attach);
			to_eye.transform_tiny(p, W.c);
			const float low = p.z > 0.01f ? p.y / p.z : -10.f;
			const float t = clampr((g_cfg.glance_low - low) / g_cfg.glance_low_span, 0.f, 1.f);
			if (t > 0.f)
			{
				Fmatrix m = glance_m;
				lerp_frame(glance_m, m, fixed_m, t);
			}
		}
		else
			glance_m = fixed_m;
		lerp_frame(watch_model, glance_m, full_m, ease(g_full));
	}
	Fmatrix watch_hud; // the watch in the left model's trans_2 frame
	watch_hud.mul_43(attach_offset_2, watch_model);
	if (arm* A = g_arms[0])
	{
		A->w = w;
		A->hand_w = g_cfg.glance_turn_mode && !(right_free && left_free) ? ease(g_full) : 1.f;
		if (w > 0.f)
		{
			A->T_twist.mul_43(watch_model, O_inv);
			Fmatrix inv_twist; // the animation's twist against the forearm (its roll), else the bind pose's
			inv_twist.invert(A->have_anim ? A->Tw_local : A->L_twist);
			A->T_fore.mul_43(A->T_twist, inv_twist);
			Fmatrix wrist;
			wrist.setHPB(g_cfg.lwrist.x, g_cfg.lwrist.y, g_cfg.lwrist.z);
			Fmatrix L;
			L.mul_43(A->L_hand, wrist);
			A->T_hand.mul_43(A->T_fore, L);
		}
	}
	if (arm* A = g_arms[1])
	{
		A->w = wr;
		if (wr > 0.f)
		{
			// the hand in the right model's space: trans * attach_offset is that model's frame
			Fmatrix rh_hud, world, model_inv, M;
			rh_hud.mul_43(watch_hud, g_cfg.rhand_frame);
			world.mul_43(trans_2, rh_hud);
			M.mul_43(trans, attach_offset);
			model_inv.invert(M);
			A->T_hand.mul_43(model_inv, world);
			Fmatrix wrist;
			wrist.setHPB(g_cfg.rwrist.x, g_cfg.rwrist.y, g_cfg.rwrist.z);
			Fmatrix L, L_inv;
			L.mul_43(A->L_hand, wrist);
			L_inv.invert(L);
			A->T_fore.mul_43(A->T_hand, L_inv);
			A->T_twist.mul_43(A->T_fore, A->L_twist);
		}
	}

	// fingers: relaxed left hand, the right one pointing
	hud_hands_override_pose(0, g_cfg.lpose.c_str(), g_cfg.lpose_w * w);
	hud_hands_override_pose(1, g_cfg.rpose.c_str(), g_cfg.rpose_w * wr);
}

bool arms_visible() { return g_w > 0.f || g_wr > 0.f; }

bool on_key(int cmd, bool press)
{
	if (!g_cfg.loaded)
		return false;
	if (cmd == kCUSTOM19)
	{
		if (press)
		{
			if (!actor_ok() || !has_watch())
				return false;
			g_key_down = true;
			g_key_time = Device.dwTimeGlobal;
			if (g_mode == eOff)
			{
				g_glance_until = Device.dwTimeGlobal + u32(g_cfg.glance_time * 1000.f);
				set_mode(eGlance);
			}
			else if (g_mode == eGlance)
			{
				// a second press ends the glance (a hold turns it into the full mode instead)
				g_glance_until = Device.dwTimeGlobal;
			}
			else if (g_mode == eFull && g_cfg.full_latch)
			{
				g_key_down = false;
				leave();
			}
		}
		else
		{
			if (!g_key_down)
				return true;
			g_key_down = false;
			if (g_mode == eGlance && Device.dwTimeGlobal - g_key_time < u32(g_cfg.tap_time * 1000.f) &&
				g_glance_until == g_key_time)
				leave(); // the second tap
		}
		return true;
	}
	if (g_mode == eOff || !press)
		return false;
	switch (cmd)
	{
	case kDETECTOR: return true; // the left hand is busy
	case kWPN_FIRE:
		if (g_mode == eFull)
		{
			notify("click", 1);
			return true;
		}
		return false;
	case kWPN_1: case kWPN_2: case kWPN_3: case kWPN_4: case kWPN_5: case kWPN_6:
	case kNEXT_SLOT: case kPREV_SLOT:
		if (g_mode == eFull)
		{
			g_holstered = false; // the player picks what goes into the hands
			g_prev_slot = NO_ACTIVE_SLOT;
			leave();
		}
		return false;
	}
	return false;
}

bool on_wheel(int direction)
{
	if (!g_cfg.loaded || g_mode != eFull)
		return false;
	notify("wheel", direction > 0 ? 1 : -1);
	return true;
}

float dispersion_factor()
{
	if (g_mode == eFull || g_w <= 0.f)
		return 1.f;
	return 1.f + g_cfg.dispersion * ease(g_w) * (1.f - ease(g_full));
}

bool blocks_sprint() { return g_mode == eFull || (g_mode != eOff && g_full > 0.f); }
bool blocks_run() { return g_mode == eFull; }
float move_factor() { return g_mode == eFull ? g_cfg.full_move : 1.f; }

int mode() { return int(g_mode); }
float blend() { return ease(g_w); }

// The face's Lua part (the functor, the window's Update) runs in the frame: during the render the device's second
// thread runs A-Life, whose Lua would then share the Lua state with ours (corrupted calls, "no matching overload").
static CUIDialogWndEx* g_face_wnd = nullptr;

void frame_screen()
{
	g_face_wnd = nullptr;
	if (!g_cfg.loaded || !g_cfg.face_functor.size() || !g_actor || !g_actor->g_Alive() || !has_watch())
		return;
	if (Level().CurrentViewEntity() != g_actor)
		return;
	// at full rate while the watch is up, slower on the wrist (the target keeps its picture between frames)
	static u32 next = 0;
	if (!arms_visible() && Device.dwTimeGlobal < next)
		return;
	next = Device.dwTimeGlobal + u32(1000.f / _max(g_cfg.screen_hz, 1.f));
	::luabind::functor<CUIDialogWndEx*> f;
	if (!ai().script_engine().functor(g_cfg.face_functor.c_str(), f))
		return;
	g_face_wnd = f();
	if (g_face_wnd)
		g_face_wnd->Update();
}

void render_screen()
{
	// no Lua here (see frame_screen)
	if (!g_face_wnd)
		return;
	g_face_wnd->Draw();
	g_face_wnd = nullptr;
	Render->RenderToTarget(Render->rtWatch);
}

// ---- Lua: hud_watch.mode() 0 off, 1 glance, 2 full; .blend() 0..1; .set_mode(m) as watch_mode ------------
static int script_mode() { return mode(); }
// the face's square in the screen's top left, its side this part of the screen's height: shaders\r3\watch_screen.ps
// WATCH_FACE must be the same
static float script_face_frac() { return 0.3f; }
static float script_blend() { return blend(); }
// the watch's place on l_forearm_twist found from the current hands (coop_watch.script puts the attachment there):
// position, and rotation as the attachment's degrees (h, p, b)
static Fvector script_attach_pos() { return g_arms[0] && g_arms[0]->has_auto ? g_arms[0]->O_auto.c : g_cfg.watch_offset.c; }
static Fvector script_attach_rot()
{
	const Fmatrix& m = g_arms[0] && g_arms[0]->has_auto ? g_arms[0]->O_auto : g_cfg.watch_offset;
	Fvector hpb;
	m.getHPB(hpb);
	hpb.mul(180.f / PI);
	return hpb;
}
static void script_set_mode(int m);

void script_register(lua_State* L)
{
	using namespace luabind;
	module(L, "hud_watch")
	[
		def("mode", &script_mode),
		def("blend", &script_blend),
		def("set_mode", &script_set_mode),
		def("face_frac", &script_face_frac),
		def("attach_pos", &script_attach_pos),
		def("attach_rot", &script_attach_rot)
	];
}

// ---- console -------------------------------------------------------------------------------------------------------
class CCC_WatchReload : public IConsole_Command
{
public:
	CCC_WatchReload(LPCSTR N) : IConsole_Command(N) { bEmptyArgsHandled = TRUE; }
	virtual void Execute(LPCSTR)
	{
		load_config();
		Msg("watch: configs\\coop_watch.ltx %s", g_cfg.loaded ? "loaded" : "missing");
	}
};

static void script_set_mode(int m)
{
	if (!g_cfg.loaded || !actor_ok())
		return;
	if (m == 0)
	{
		g_key_down = false;
		leave();
	}
	else if (m == 1)
	{
		g_key_down = false;
		g_glance_until = Device.dwTimeGlobal + 3600000; // stays until mode 0
		set_mode(eGlance);
	}
	else if (m == 2)
	{
		g_key_down = true; // held
		if (g_mode == eOff)
			set_mode(eGlance);
		if (g_mode != eFull)
			start_full();
	}
}

class CCC_WatchMode : public IConsole_Command
{
public:
	CCC_WatchMode(LPCSTR N) : IConsole_Command(N) {}
	// watch_mode 0|1|2: off, glance, full (tests without the key)
	virtual void Execute(LPCSTR args) { script_set_mode(atoi(args)); }
};
void register_console_commands()
{
	CMD1(CCC_WatchReload, "watch_reload");
	CMD1(CCC_WatchMode, "watch_mode");
}
} // namespace hud_watch
