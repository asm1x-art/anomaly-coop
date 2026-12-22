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
#include "../xrEngine/bone.h"
#include "../xrEngine/ennumerateVertices.h"
#include "../Include/xrRender/UIRender.h"
#include "ai_space.h"

using namespace hud_hands_math;

extern ENGINE_API float g_watch_face_turn; // to the shader (watch_screen.ps)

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
	shared_str hide_mask; // hands sections the watch is not worn on
	float tap_time = 0.25f; // a press shorter than this is a glance
	float glance_time = 3.f; // a glance stays this long after a tap
	float glance_in = 0.25f, glance_out = 0.25f, full_in = 0.35f, full_out = 0.3f; // seconds
	Fmatrix glance_frame; // the watch in the eye's frame, the glance and the full mode alike
	Fmatrix rhand_frame; // the right hand in the watch's frame (full mode); its place comes from the buttons
	Fvector button[2] = {{0.f, 0.f, 0.f}, {0.f, 0.f, 0.f}}; // lower (the thumb's), upper (the index finger's)
	float full_bend = 0.f; // radians: the left hand bent back at the wrist while the right one is at the buttons
	float press_time = 0.2f, press_lift = 0.f, press_depth = 0.f;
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
	float case_back = 0.f, case_sink = 0.f, sleeve_lift = 0.f; // the case's back over the watch's axis; how deep it may
	// press into the sleeve; how far the sleeve may lift the watch
	float strap_gap = 0.f, strap_lean = 0.f; // the strap's inner side over the sleeve; its most lean across, edge to edge
	xr_map<shared_str, Fvector2> hands; // [coop_watch_hands_<section>] lift, strap_gap (-1: none given)
	// worn (a weapon in the hands, the watch down): the hand stays on the weapon as the animation has it, the forearm
	// swings about the hand's joint by idle_swing (round the eye's up and right axes, radians) and the watch rolls about
	// the forearm toward the eye by at most idle_roll
	Fvector2 idle_swing = {0.f, 0.f};
	float idle_roll = 0.f; // radians
	float idle_time = 0.3f; // seconds to take and to leave it (reloads, sprint, aiming)
	float face_turn = 0.f; // radians: the picture on the screen, clockwise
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
	c.glance_frame.identity();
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
	c.hide_mask = read_str(ini, "coop_watch_attach", "hide_mask", "");
	c.tap_time = read_float(ini, S, "tap_time", 0.25f);
	c.glance_time = read_float(ini, S, "glance_time", 3.f);
	c.glance_in = _max(read_float(ini, S, "glance_in_time", 0.25f), 0.01f);
	c.glance_out = _max(read_float(ini, S, "glance_out_time", 0.25f), 0.01f);
	c.full_in = _max(read_float(ini, S, "full_in_time", 0.35f), 0.01f);
	c.full_out = _max(read_float(ini, S, "full_out_time", 0.3f), 0.01f);
	c.glance_frame = frame_of(read_vec(ini, S, "glance_pos", "-0.05, -0.08, 0.25"), read_vec(ini, S, "glance_rot", "0, 0, 0"));
	c.rhand_frame = plain_frame(Fvector().set(0.f, 0.f, 0.f), read_vec(ini, S, "rhand_rot", "0, 0, 0"));
	c.button[0] = read_vec(ini, S, "button_lower", "0.0104, 0.0255, 0.0224");
	c.button[1] = read_vec(ini, S, "button_upper", "-0.0091, 0.0247, 0.0230");
	c.full_bend = deg2rad(read_float(ini, S, "full_wrist_bend", 0.f));
	c.press_time = _max(read_float(ini, S, "press_time", 0.2f), 0.01f);
	c.press_lift = read_float(ini, S, "press_lift", 0.004f);
	c.press_depth = read_float(ini, S, "press_depth", 0.001f);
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
	c.case_back = read_float(ini, S, "case_back", 0.0185f);
	c.case_sink = read_float(ini, S, "case_sink", 0.0015f);
	c.strap_gap = read_float(ini, S, "strap_gap", 0.0008f);
	c.strap_lean = read_float(ini, S, "strap_lean", 0.005f);
	for (const CInifile::Sect& s : ini.sections())
	{
		LPCSTR name = s.Name.c_str();
		LPCSTR pref = "coop_watch_hands_";
		if (0 == strncmp(name, pref, xr_strlen(pref)))
			c.hands[name + xr_strlen(pref)] = Fvector2().set(read_float(ini, name, "lift", -1.f), read_float(ini, name, "strap_gap", -1.f));
	}
	c.sleeve_lift = read_float(ini, S, "sleeve_lift", 0.f);
	c.face_roll = deg2rad(read_float(ini, S, "face_roll", 0.f));
	r = read_vec(ini, S, "idle_swing", "0, 0, 0");
	c.idle_swing.set(deg2rad(r.x), deg2rad(r.y));
	c.idle_roll = deg2rad(read_float(ini, S, "idle_roll", 0.f));
	c.idle_time = _max(read_float(ini, S, "idle_time", 0.3f), 0.01f);
	c.face_turn = deg2rad(read_float(ini, S, "face_turn", 0.f));
	g_watch_face_turn = c.face_turn;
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
u16 g_restore_slot = NO_ACTIVE_SLOT; // the weapon to take back once the right hand has left the buttons
float g_wi = 0.f; // the worn pose's weight
shared_str g_hands; // the hands' section (the outfit's player_hud_section)
bool g_hidden = false; // these hands are in hide_mask: no watch on them, its key does nothing
xr_object_id g_device = OBJECT_ID_NONE; // the device (detector) the watch took out of the left hand

void notify(LPCSTR kind, int value)
{
	if (!g_cfg.loaded || !g_cfg.input_functor.size())
		return;
	::luabind::functor<void> f;
	if (ai().script_engine().functor(g_cfg.input_functor.c_str(), f))
		f(kind, value);
}

float ease(float t)
{
	clamp(t, 0.f, 1.f);
	return t * t * (3.f - 2.f * t);
}

// ---- the buttons: the two fingers holding the case open a little, squeeze it and come to rest; what the input does (and
// its sound, coop_watch.script) comes at the bottom of the squeeze, the same for the click and the wheel
struct press
{
	bool on = false;
	float t = 0.f; // of press_time
	bool done = true; // the input has worked
	LPCSTR kind = "";
	int value = 0;
} g_press;
const float press_back = 0.35f, press_bottom = 0.6f; // of press_time

void press_work()
{
	if (g_press.done)
		return;
	g_press.done = true;
	notify(g_press.kind, g_press.value);
}

void press_start(LPCSTR kind, int value)
{
	press_work(); // a quick second input: the first one still counts
	g_press.on = true;
	g_press.t = 0.f;
	g_press.done = false;
	g_press.kind = kind;
	g_press.value = value;
	if (g_wr < 1.f) // the hand is not there yet
		press_work();
}

void press_step(float dt)
{
	if (!g_press.on)
		return;
	g_press.t += dt / g_cfg.press_time;
	if (g_press.t >= press_bottom)
		press_work();
	if (g_press.t >= 1.f)
		g_press.on = false;
}

// how far the fingers are from their buttons, outward (m)
float press_offset()
{
	if (!g_press.on)
		return 0.f;
	const float t = g_press.t;
	if (t < press_back)
		return g_cfg.press_lift * ease(t / press_back);
	if (t < press_bottom)
		return g_cfg.press_lift - (g_cfg.press_lift + g_cfg.press_depth) * ease((t - press_back) / (press_bottom - press_back));
	return -g_cfg.press_depth * (1.f - ease((t - press_bottom) / (1.f - press_bottom)));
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

void find_hidden()
{
	g_hidden = false;
	string256 mask;
	const int n = g_hands.size() && g_cfg.hide_mask.size() ? _GetItemCount(g_cfg.hide_mask.c_str()) : 0;
	for (int i = 0; i < n && !g_hidden; ++i)
		g_hidden = PatternMatch(g_hands.c_str(), _Trim(_GetItem(g_cfg.hide_mask.c_str(), i, mask)));
}

bool has_watch()
{
	return g_cfg.loaded && !g_hidden && g_actor && (!g_cfg.item.size() || g_actor->inventory().GetItemFromInventory(g_cfg.item.c_str()));
}

void start_full()
{
	CInventory& inv = g_actor->inventory();
	if (g_restore_slot != NO_ACTIVE_SLOT)
	{
		// the last full mode's weapon is not back yet
		g_prev_slot = g_restore_slot;
		g_restore_slot = NO_ACTIVE_SLOT;
		g_holstered = true;
	}
	else
		g_prev_slot = inv.GetActiveSlot();
	if (inv.GetActiveSlot() != NO_ACTIVE_SLOT)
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
			g_restore_slot = g_prev_slot; // update(): once the right hand is off the watch, it goes back with the weapon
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

// ---- IK on the arms ------------------------------------------------------------------------------------------------
// Each arm is one rigid chain: the forearm goes from the animation's place to the target in the model's space by the
// arm's weight, the twist bone (the watch) and the hand hang on it with their places against the forearm blended by the
// same weight, so the watch, the wrist and the hand arrive together. The elbow is the forearm's origin, the upper arm
// turns toward it and its root (the shoulder, off screen) slides along to keep its length.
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
	IKinematicsAnimated* animated = nullptr;
	int side = 0; // 0 left, 1 right
	u16 upper = BI_NONE, fore = BI_NONE, twist = BI_NONE, hand = BI_NONE;
	Fmatrix L_fore, L_twist, L_hand; // bind locals (forearm in upperarm, twist and hand in forearm)
	float len_upper = 0.f;
	hook hooks[4];
	// this frame
	float w = 0.f;
	float wi = 0.f; // the worn pose's weight (left arm)
	Fmatrix T_fore, L_wrist; // the targets: the forearm in the model's space, the hand against the forearm
	Fvector eye, eye_up, eye_right; // the eye in the model's space
	Fmatrix O; // the watch on the twist bone
	// this pass over the bones
	Fmatrix U_anim; // the animation's upper arm
	Fmatrix F_anim; // its forearm
	Fmatrix F_worn; // the forearm in the worn pose
	Fmatrix twist_done; // the twist bone as we left it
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

void lerp_frame(Fmatrix& out, const Fmatrix& a, const Fmatrix& b, float t)
{
	Fquaternion qa, qb, q;
	quat_of(a, qa);
	quat_of(b, qb);
	q.slerp(qa, qb, t);
	out.rotation(q);
	out.c.lerp(a.c, b.c, t);
}

// the part (0..1) of the turn r about the point c, applied to m
void turn_about(Fmatrix& m, const Fmatrix& r, const Fvector& c)
{
	Fmatrix t = m, o;
	t.c.sub(c);
	o.mul_43(r, t);
	o.c.add(c);
	m = o;
}

// the forearm in the worn pose: swung about the hand's joint, which stays where the animation has it
void worn_forearm(arm* A)
{
	A->F_worn = A->F_anim;
	if (A->wi <= 0.f)
		return;
	Fvector hand;
	A->F_anim.transform_tiny(hand, A->L_hand.c);
	Fmatrix r;
	axis_rotation(r, A->eye_up, g_cfg.idle_swing.x * A->wi);
	turn_about(A->F_worn, r, hand);
	axis_rotation(r, A->eye_right, g_cfg.idle_swing.y * A->wi);
	turn_about(A->F_worn, r, hand);
}

// the twist bone (the watch on it) in the worn pose: rolled about the forearm so that the face looks at the eye
void worn_twist(arm* A, Fmatrix& T)
{
	if (A->wi <= 0.f)
		return;
	Fvector hand, axis;
	A->F_worn.transform_tiny(hand, A->L_hand.c);
	axis.sub(hand, A->F_worn.c).normalize_safe();
	Fmatrix W;
	W.mul_43(T, A->O);
	Fvector n = W.j, to;
	to.sub(A->eye, W.c);
	n.mad(axis, -n.dotproduct(axis));
	to.mad(axis, -to.dotproduct(axis));
	if (n.magnitude() < 1e-3f || to.magnitude() < 1e-3f)
		return;
	n.normalize();
	to.normalize();
	Fvector c;
	c.crossproduct(n, to);
	float angle = atan2f(c.dotproduct(axis), n.dotproduct(to));
	// near half a turn the way round flips from frame to frame: no roll there
	const float fade = clampr((PI - _abs(angle)) / deg2rad(60.f), 0.f, 1.f);
	clamp(angle, -g_cfg.idle_roll, g_cfg.idle_roll);
	angle *= fade;
	Fmatrix r;
	axis_rotation(r, axis, angle * A->wi);
	Fvector t;
	r.transform_dir(t, n);
	if (_abs(angle) > EPS_L && t.dotproduct(to) < n.dotproduct(to)) // the other sign is the right one
		axis_rotation(r, axis, -angle * A->wi);
	turn_about(T, r, hand);
}

void _BCL arm_callback(CBoneInstance* B)
{
	hook* H = static_cast<hook*>(B->callback_param());
	arm* A = H->owner;
	const bool real = (B == H->inst);
	const bool ours = real && (A->w > 0.f || A->wi > 0.f);
	if (ours)
	{
		switch (H->which)
		{
		case 0:
		{
			A->U_anim = B->mTransform;
			if (A->w <= 0.f)
				break;
			// the upper arm toward the elbow, its root slid to keep the length
			Fvector elbow;
			A->U_anim.transform_tiny(elbow, A->L_fore.c);
			elbow.lerp(elbow, A->T_fore.c, A->w);
			const Fvector from = B->mTransform.c;
			Fvector cur_dir, dir;
			B->mTransform.transform_dir(cur_dir, A->L_fore.c);
			cur_dir.normalize_safe();
			dir.sub(elbow, from).normalize_safe();
			Fmatrix r;
			rotate_onto(r, cur_dir, dir);
			turn_about(B->mTransform, r, from);
			Fvector slide;
			slide.mad(elbow, dir, -A->len_upper).sub(from);
			const float d = slide.magnitude();
			if (d > g_cfg.shoulder_slide && d > EPS)
				slide.mul(g_cfg.shoulder_slide / d);
			B->mTransform.c.add(from, slide);
			break;
		}
		case 1:
		{
			// the animation's own forearm: its place against the upper arm is untouched by ours
			Fmatrix inv, loc;
			inv.invert(A->K->LL_GetBoneInstance(A->upper).mTransform);
			loc.mul_43(inv, B->mTransform);
			A->F_anim.mul_43(A->U_anim, loc);
			worn_forearm(A);
			lerp_frame(B->mTransform, A->F_worn, A->T_fore, A->w);
			break;
		}
		case 2:
		{
			const Fmatrix& F = A->K->LL_GetBoneInstance(A->fore).mTransform;
			Fmatrix inv, loc, T, l;
			inv.invert(F);
			loc.mul_43(inv, B->mTransform);
			T.mul_43(A->F_worn, loc);
			worn_twist(A, T);
			inv.invert(A->F_worn);
			loc.mul_43(inv, T);
			lerp_frame(l, loc, A->L_twist, A->w);
			B->mTransform.mul_43(F, l);
			A->twist_done = B->mTransform;
			break;
		}
		case 3:
		{
			const Fmatrix& F = A->K->LL_GetBoneInstance(A->fore).mTransform;
			Fmatrix inv, loc, T, l;
			inv.invert(F);
			loc.mul_43(inv, B->mTransform);
			T.mul_43(A->F_anim, loc); // where the animation holds the hand: the worn pose leaves it there
			inv.invert(A->F_worn);
			loc.mul_43(inv, T);
			lerp_frame(l, loc, A->L_wrist, A->w);
			B->mTransform.mul_43(F, l);
			break;
		}
		}
	}
	if (H->prev)
	{
		B->set_callback(H->prev_type, H->prev, H->prev_param, H->prev_overwrite);
		H->prev(B);
		B->set_callback(bctCustom, arm_callback, H, H->prev_overwrite);
	}
	// the hands rig's hand callback (before ours in the chain) rolls the twist bone after the hand: the watch sits on
	// the twist bone, so it is put back
	if (ours && H->which == 3)
	{
		CBoneInstance& T = A->K->LL_GetBoneInstance(A->twist);
		T.mTransform = A->twist_done;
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

// this hands section's own lift and strap_gap (coop_watch.ltx), -1: none
Fvector2 hands_values()
{
	const auto it = g_cfg.hands.find(g_hands);
	return it == g_cfg.hands.end() ? Fvector2().set(-1.f, -1.f) : it->second;
}

// how far the sleeve (or the glove) reaches over the case's back: the triangles of the arm over the watch's place. The
// back is flat to 18 mm from its middle, its edge rounded up
struct sleeve_enum : SEnumVerticesCallback
{
	Fmatrix to_watch;
	Fvector p[3];
	int n = 0;
	float top = -1.f;
	void operator()(const Fvector& v) override
	{
		to_watch.transform_tiny(p[n++], v);
		if (n < 3)
			return;
		n = 0;
		const float side = _max(p[0].distance_to(p[1]), _max(p[1].distance_to(p[2]), p[2].distance_to(p[0])));
		const int steps = clampr(iCeil(side / 0.0015f), 1, 24);
		for (int i = 0; i <= steps; ++i)
			for (int j = 0; i + j <= steps; ++j)
			{
				const float a = float(i) / steps, b = float(j) / steps, c = 1.f - a - b;
				const float x = p[0].x * a + p[1].x * b + p[2].x * c, z = p[0].z * a + p[1].z * b + p[2].z * c;
				const float r = _sqrt(x * x + z * z);
				if (r < 0.0225f)
					top = _max(top, p[0].y * a + p[1].y * b + p[2].y * c - _max(r - 0.018f, 0.f) * 0.55f);
			}
	}
};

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
	sleeve_enum E;
	E.to_watch.invert(W);
	const u16 arm_bones[3] = {A->fore, A->twist, A->hand};
	for (int i = 0; i < 3; ++i)
		K->EnumBoneVertices(E, arm_bones[i]);
	const float own = hands_values().x;
	const float lift = own > -1.f ? own : clampr(E.top - g_cfg.case_back - g_cfg.case_sink, 0.f, g_cfg.sleeve_lift);
	W.c.mad(n, lift);
	Fmatrix inv;
	inv.invert(tw);
	O.mul_43(inv, W);
	if (g_cfg.debug)
		Msg("watch: forearm %.3f m, twist %.3f m from the hand, curl %.4f, sleeve %.1f mm, lifted %.1f mm", len,
			tw.c.distance_to(hd.c), curl, E.top * 1000.f, lift * 1000.f);
	return true;
}

// ---- the strap: a chain of bones strap_00.. in the watch's model (tools\\watch\\make_watch.py), from the pin at 6 o'clock
// round the arm to the one at 12, each in the frame of the strap's inner line there (i along it, j out of the arm). They
// are put along the shortest line round the sleeve between the pins, so the strap's length comes from the sleeve's
// thickness; its cross-section, the case, the screen and the buttons keep their size
const int strap_max = 40;
Fmatrix g_strap[strap_max];

void _BCL strap_callback(CBoneInstance* B) { B->mTransform = *static_cast<const Fmatrix*>(B->callback_param()); }

// the arm's outline (x, y) in two slices across the strap: the elbow's side and the hand's
struct outline_enum : SEnumVerticesCallback
{
	Fmatrix to_watch;
	Fvector p[3];
	int n = 0;
	xr_vector<Fvector2> out[2];
	void operator()(const Fvector& v) override
	{
		const float lo[2] = {-0.0135f, -0.002f}, hi[2] = {0.002f, 0.0135f};
		to_watch.transform_tiny(p[n++], v);
		if (n < 3)
			return;
		n = 0;
		for (int s = 0; s < 2; ++s)
			for (int i = 0; i < 3; ++i)
			{
				const Fvector &a = p[i], &b = p[(i + 1) % 3];
				if (a.z >= lo[s] && a.z <= hi[s])
					out[s].push_back(Fvector2().set(a.x, a.y));
				const float cut[2] = {lo[s], hi[s]};
				for (float z : cut)
					if ((a.z < z) != (b.z < z))
					{
						const float t = (z - a.z) / (b.z - a.z);
						out[s].push_back(Fvector2().set(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t));
					}
			}
	}
};

// the shortest line from pin a round the points' underside to pin b, gap off them, as n points evenly spaced
void taut_line(const xr_vector<Fvector2>& sleeve, const Fvector2& a, const Fvector2& b, float gap, int n, Fvector2* line)
{
	Fvector2 lo = {flt_max, flt_max}, hi = {-flt_max, -flt_max};
	for (const Fvector2& q : sleeve)
	{
		lo.min(q);
		hi.max(q);
	}
	xr_vector<Fvector2> pts, hull;
	for (Fvector2 q : sleeve)
	{
		Fvector2 d = {q.x - (lo.x + hi.x) * 0.5f, q.y - (lo.y + hi.y) * 0.5f};
		const float m = _max(d.magnitude(), EPS_L);
		q.add(d.mul(gap / m));
		if (q.y < _min(a.y, b.y) - 0.0005f) // the case is over the rest
			pts.push_back(q);
	}
	pts.push_back(a);
	pts.push_back(b);
	std::sort(pts.begin(), pts.end(), [](const Fvector2& l, const Fvector2& r) { return l.x != r.x ? l.x < r.x : l.y < r.y; });
	// the hull's lower half, then its upper one: a and b, the highest, are both on it
	const auto turn = [](const Fvector2& o, const Fvector2& p, const Fvector2& q) {
		return (p.x - o.x) * (q.y - o.y) - (p.y - o.y) * (q.x - o.x);
	};
	for (int half = 0; half < 2; ++half)
	{
		const size_t start = hull.size();
		for (const Fvector2& q : pts)
		{
			while (hull.size() > start + 1 && turn(hull[hull.size() - 2], hull.back(), q) <= 0.f)
				hull.pop_back();
			hull.push_back(q);
		}
		hull.pop_back();
		std::reverse(pts.begin(), pts.end());
	}
	// anticlockwise so far; from a (on the right) down and round to b is clockwise
	std::reverse(hull.begin(), hull.end());
	const auto is = [](const Fvector2& p) { return [&p](const Fvector2& q) { return q.x == p.x && q.y == p.y; }; };
	std::rotate(hull.begin(), std::find_if(hull.begin(), hull.end(), is(a)), hull.end());
	const auto end = std::find_if(hull.begin(), hull.end(), is(b));
	if (end != hull.end())
		hull.erase(end + 1, hull.end());
	else
		hull.push_back(b);
	float len = 0.f;
	for (size_t i = 1; i < hull.size(); ++i)
		len += hull[i].distance_to(hull[i - 1]);
	size_t k = 1;
	float passed = 0.f;
	for (int i = 0; i < n; ++i)
	{
		const float want = len * i / (n - 1);
		while (k + 1 < hull.size() && passed + hull[k].distance_to(hull[k - 1]) < want)
			passed += hull[k].distance_to(hull[k - 1]), ++k;
		const float d = _max(hull[k].distance_to(hull[k - 1]), EPS_L), t = clampr((want - passed) / d, 0.f, 1.f);
		line[i].set(hull[k - 1].x + (hull[k].x - hull[k - 1].x) * t, hull[k - 1].y + (hull[k].y - hull[k - 1].y) * t);
	}
	if (g_cfg.debug)
		Msg("watch: the strap is %.1f mm long", len * 1000.f);
}

// how far along n from c the line is
float line_off(const Fvector2& c, const Fvector2& n, const Fvector2* line, int count)
{
	float best = flt_max;
	for (int i = 0; i + 1 < count; ++i)
	{
		const Fvector2 a = {line[i].x - c.x, line[i].y - c.y}, d = {line[i + 1].x - line[i].x, line[i + 1].y - line[i].y};
		const float den = n.x * d.y - n.y * d.x;
		if (_abs(den) < 1e-9f)
			continue;
		const float h = (a.x * d.y - a.y * d.x) / den, u = (a.x * n.y - a.y * n.x) / den;
		if (u > -0.01f && u < 1.01f && _abs(h) < _abs(best))
			best = h;
	}
	return best == flt_max ? 0.f : best;
}

// the watch's model just put on the arm (coop_watch.script)
void fit_strap(script_attachment* att)
{
	arm* A = g_arms[0];
	IKinematics* W = att && att->renderable.visual ? att->renderable.visual->dcast_PKinematics() : nullptr;
	if (!A || !W)
		return;
	int n = 0;
	u16 ids[strap_max];
	for (; n < strap_max; ++n)
	{
		string32 name;
		xr_sprintf(name, "strap_%02d", n);
		ids[n] = W->LL_BoneID(name);
		if (ids[n] == BI_NONE)
			break;
	}
	if (n < 3)
		return; // a model with a strap of one piece
	Fmatrix place = att->GetOffset();
	place.mulA_43(bind_model(A->K, A->twist));
	outline_enum E;
	E.to_watch.invert(place);
	const u16 arm_bones[3] = {A->fore, A->twist, A->hand};
	for (u16 b : arm_bones)
		A->K->EnumBoneVertices(E, b);
	if (E.out[0].empty() || E.out[1].empty())
		return;
	const Fvector &c0 = W->LL_GetData(ids[0]).bind_transform.c, &c1 = W->LL_GetData(ids[n - 1]).bind_transform.c;
	const Fvector2 pin[2] = {{c0.x, c0.y}, {c1.x, c1.y}};
	const float own = hands_values().y, gap = own > -1.f ? own : g_cfg.strap_gap;
	Fvector2 line[2][strap_max], mid[strap_max], t[strap_max];
	for (int s = 0; s < 2; ++s)
		taut_line(E.out[s], pin[0], pin[1], gap, n, line[s]);
	for (int i = 0; i < n; ++i)
		mid[i].set((line[0][i].x + line[1][i].x) * 0.5f, (line[0][i].y + line[1][i].y) * 0.5f), t[i] = mid[i];
	for (int pass = 0; pass < 2; ++pass) // the turns without the outline's corners
	{
		Fvector2 was = t[0];
		for (int i = 1; i + 1 < n; ++i)
		{
			const Fvector2 now = t[i];
			t[i].set((was.x + 2.f * now.x + t[i + 1].x) * 0.25f, (was.y + 2.f * now.y + t[i + 1].y) * 0.25f);
			was = now;
		}
	}
	for (int i = 0; i < n; ++i)
	{
		const Fvector2 &a = t[_max(i - 1, 0)], &b = t[_min(i + 1, n - 1)];
		// the two slices' lines straight out of the strap here: it leans with a tapering sleeve, but does not skew, and
		// past strap_lean the lower side stays off the sleeve
		Fvector2 out = {a.y - b.y, b.x - a.x};
		out.normalize_safe();
		float off[2] = {0.f, 0.f};
		if (i > 0 && i + 1 < n)
			for (int s = 0; s < 2; ++s)
				off[s] = line_off(mid[i], out, line[s], n);
		const float low = _max(off[0], off[1]) - g_cfg.strap_lean;
		off[0] = _max(off[0], low);
		off[1] = _max(off[1], low);
		mid[i].add(Fvector2(out).mul((off[0] + off[1]) * 0.5f));
		Fmatrix& M = g_strap[i];
		M.identity();
		M.k.set(out.x * (off[1] - off[0]), out.y * (off[1] - off[0]), 0.0155f).normalize();
		M.i.set(b.x - a.x, b.y - a.y, 0.f);
		M.i.mad(M.k, -M.i.dotproduct(M.k)).normalize_safe();
		M.j.crossproduct(M.k, M.i);
		M.c.set(mid[i].x, mid[i].y, 0.f);
		W->LL_GetBoneInstance(ids[i]).set_callback(bctCustom, strap_callback, &M, TRUE);
	}
	W->CalculateBones_Invalidate();
	W->CalculateBones(TRUE);
}

arm* make_arm(IKinematicsAnimated* model, int side)
{
	IKinematics* K = model->dcast_PKinematics();
	const char c = side ? 'r' : 'l';
	string64 n;
	arm* A = xr_new<arm>();
	A->K = K;
	A->animated = model;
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
	A->U_anim.identity();
	A->F_anim.identity();
	A->F_worn.identity();
	A->twist_done.identity();
	A->L_wrist = A->L_hand;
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

// The right hand in the watch's frame with the index finger's and the thumb's tips on the buttons: turned by rhand_rot
// (all hands models share one skeleton), moved so that the middle of the tips of rhand_pose comes to the middle of the
// buttons; the fingers then bend the rest of the way (gloves have other tips), and through the press.
void hand_on_buttons(arm* A, float weight, Fmatrix& hand)
{
	hand = g_cfg.rhand_frame;
	hud_hands_rig* R = hud_hands_find_rig(A->animated);
	const int pose = hud_hands_find_pose(g_cfg.rpose.c_str());
	Fvector tip[2];
	if (!R || !R->pose_tip(1, 0, pose, tip[0]) || !R->pose_tip(1, 1, pose, tip[1]))
	{
		hand.c.set(0.12f, 0.024f, 0.06f); // another skeleton: near the watch
		return;
	}
	Fvector mid;
	mid.add(tip[0], tip[1]).mul(0.5f);
	hand.transform_dir(mid);
	hand.c.add(g_cfg.button[0], g_cfg.button[1]).mul(0.5f).sub(mid);
	Fmatrix inv;
	inv.invert(hand);
	for (int f = 0; f < 2; ++f)
	{
		Fvector t = g_cfg.button[f], out;
		out.set(t.x, 0.f, t.z).normalize_safe();
		t.mad(out, press_offset());
		inv.transform_tiny(t);
		float miss = 0.f, swing = 0.f;
		R->reach(1, f, pose, t, weight, miss, swing);
		if (g_cfg.debug && Device.dwFrame % 200 == 0)
			Msg("watch: %s to its button: miss %.2f mm, base turned %.1f deg, tips %.1f mm apart in the pose", f ? "index" : "thumb",
				miss * 1000.f, swing * 180.f / PI, tip[0].distance_to(tip[1]) * 1000.f);
	}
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

} // namespace

void on_hands_load(const shared_str& section, IKinematicsAnimated* model, IKinematicsAnimated* model_2)
{
	if (!g_cfg.loaded)
		load_config();
	g_hands = section;
	find_hidden();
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
	if (g_mode != eOff && (!actor_ok() || !has_watch())) // also: a suit without the watch put on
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
	{
		// the worn pose: any item in the hands but in the aim. The hand is where the item's motion has it, so drawing,
		// reloading and sprinting go on under it; it is there from an item's first frame, not eased in after the draw
		attachable_hud_item* i0 = hud->attached_item(0);
		CHudItem* item = i0 ? i0->m_parent_hud_item : nullptr;
		CWeapon* wpn = smart_cast<CWeapon*>(item);
		const bool can = item && left_free && actor_ok() && has_watch();
		const bool worn = can && !(wpn && wpn->IsZoomed());
		static CHudItem* last = nullptr;
		static bool last_can = false;
		if (item != last || can != last_can)
			g_wi = worn ? 1.f : 0.f; // other motions from this frame on: nothing to blend from
		else
			g_wi = worn ? _min(g_wi + dt / g_cfg.idle_time, 1.f) : _max(g_wi - dt / g_cfg.idle_time, 0.f);
		last = item;
		last_can = can;
	}
	// leaving the full mode, the right hand goes first: it is in the left one's way
	const float w_target = ((g_mode != eOff || g_wr > 0.4f) && left_free) ? 1.f : 0.f;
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

	// the weapon back once the right hand has left the buttons
	if (g_restore_slot != NO_ACTIVE_SLOT && g_mode == eOff && g_wr <= 0.f)
	{
		if (actor_ok())
		{
			CInventory& inv = g_actor->inventory();
			if (inv.GetActiveSlot() == NO_ACTIVE_SLOT && inv.GetNextActiveSlot() == NO_ACTIVE_SLOT && inv.ItemFromSlot(g_restore_slot))
				inv.Activate(g_restore_slot);
		}
		g_restore_slot = NO_ACTIVE_SLOT;
	}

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

	press_step(dt);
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
	// the left model's space from the eye's frame (the camera; trans_2 carries the weapon's own offsets, aim and sway)
	Fmatrix model_l, inv_l;
	model_l.mul_43(trans_2, attach_offset_2);
	inv_l.invert(model_l);
	if (arm* A = g_arms[0])
	{
		Fmatrix eye;
		eye.mul_43(inv_l, cam);
		A->w = w;
		A->wi = ease(g_wi);
		A->O = watch_offset();
		A->eye = eye.c;
		A->eye_up = eye.j;
		A->eye_right = eye.i;
		if (w > 0.f)
		{
			Fmatrix watch, on_fore, inv;
			watch.mul_43(eye, g_cfg.glance_frame);
			on_fore.mul_43(A->L_twist, A->O);
			inv.invert(on_fore);
			A->T_fore.mul_43(watch, inv);
			Fmatrix wrist;
			wrist.setHPB(g_cfg.lwrist.x, g_cfg.lwrist.y, g_cfg.lwrist.z);
			A->L_wrist.mul_43(A->L_hand, wrist);
			if (wr > 0.f && g_cfg.full_bend != 0.f)
			{
				// about the watch's 12 - 6 o'clock line at the hand's joint, the palm away from the eye: only the hand
				Fmatrix r;
				Fvector to;
				axis_rotation(r, Fvector(on_fore.i).normalize_safe(), g_cfg.full_bend * wr);
				r.transform_dir(to, on_fore.k);
				if (to.dotproduct(on_fore.j) > 0.f)
					axis_rotation(r, Fvector(on_fore.i).normalize_safe(), -g_cfg.full_bend * wr);
				turn_about(A->L_wrist, r, A->L_wrist.c);
			}
		}
	}
	if (arm* A = g_arms[1])
	{
		A->w = wr;
		if (hud_hands_rig* R = hud_hands_find_rig(hud->m_model))
			R->reach_off(1);
		if (wr > 0.f)
		{
			// the hand in the watch's frame, in the right model's space
			Fmatrix model_r, inv_r, eye, watch, hand, wrist, inv;
			model_r.mul_43(trans, attach_offset);
			inv_r.invert(model_r);
			eye.mul_43(inv_r, cam);
			watch.mul_43(eye, g_cfg.glance_frame);
			Fmatrix on_watch;
			hand_on_buttons(A, wr, on_watch);
			hand.mul_43(watch, on_watch);
			wrist.setHPB(g_cfg.rwrist.x, g_cfg.rwrist.y, g_cfg.rwrist.z);
			A->L_wrist.mul_43(A->L_hand, wrist);
			inv.invert(A->L_wrist);
			A->T_fore.mul_43(hand, inv);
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
			press_start("click", 1);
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
	press_start("wheel", direction > 0 ? 1 : -1);
	return true;
}

void trace(player_hud* hud, const Fmatrix& cam)
{
	arm* A = g_arms[0];
	static float last_w = 0.f, last_full = 0.f, last_wr = 0.f;
	static u32 until = 0;
	static int last_state = -1;
	attachable_hud_item* i0 = hud->attached_item(0);
	const int state = i0 ? int(i0->m_parent_hud_item->GetState()) : -1; // the item's state, -1: nothing in the hands
	if (!g_cfg.debug || !A)
		return;
	if (last_w != g_w || last_full != g_full || last_wr != g_wr || g_press.on || last_state != state)
		until = Device.dwTimeGlobal + 400;
	last_w = g_w;
	last_full = g_full;
	last_wr = g_wr;
	last_state = state;
	if (Device.dwTimeGlobal > until)
		return;
	Fmatrix eye, M, W, H, rel, inv;
	inv.invert(cam);
	eye.mul_43(inv, hud->m_transform_2);
	W.mul_43(A->K->LL_GetTransform(A->twist), watch_offset());
	H = A->K->LL_GetTransform(A->hand);
	inv.invert(W);
	rel.mul_43(inv, H); // the hand in the watch's frame
	Fquaternion q;
	quat_of(rel, q);
	static Fquaternion q0;
	static bool first = true;
	if (first || g_w <= 0.f)
		q0 = q;
	first = false;
	const float dot = _abs(q.x * q0.x + q.y * q0.y + q.z * q0.z + q.w * q0.w);
	// a middle joint of a finger against the hand: the fingers' own pose
	float flex = 0.f;
	const u16 f1 = A->K->LL_BoneID("bip01_l_finger21");
	if (f1 != BI_NONE)
	{
		Fmatrix i2, r2;
		i2.invert(H);
		r2.mul_43(i2, A->K->LL_GetTransform(f1));
		flex = acosf(clampr(r2._11, -1.f, 1.f)) * 180.f / PI;
	}
	// the fingertips against their buttons, mm, as the bones are now
	float gap[2] = {-1.f, -1.f};
	if (hud_hands_rig* R = hud_hands_find_rig(hud->m_model))
	{
		Fmatrix w_world, to_watch;
		w_world.mul_43(hud->m_transform_2, W);
		inv.invert(w_world);
		to_watch.mul_43(inv, hud->m_transform);
		for (int f = 0; f < 2; ++f)
		{
			Fvector t;
			if (!R->tip_now(1, f, t))
				continue;
			to_watch.transform_tiny(t);
			gap[f] = t.distance_to(g_cfg.button[f]) * 1000.f;
		}
	}
	Fvector w, h;
	eye.transform_tiny(w, W.c);
	eye.transform_tiny(h, H.c);
	Msg("watch_trace %u mode=%d w=%.3f full=%.3f wr=%.3f state=%d watch=%.4f,%.4f,%.4f hand=%.4f,%.4f,%.4f rel=%.4f,%.4f,%.4f turn=%.2f finger=%.2f wi=%.2f thumb=%.2f index=%.2f press=%d:%.2f",
		Device.dwTimeGlobal, int(g_mode), g_w, g_full, g_wr, state, w.x, w.y, w.z, h.x, h.y, h.z,
		rel.c.x, rel.c.y, rel.c.z, 2.f * acosf(clampr(dot, 0.f, 1.f)) * 180.f / PI, flex,
		g_wi, gap[0], gap[1], g_press.on, g_press.t);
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

// ---- Lua: hud_watch.mode() 0 off, 1 glance, 2 full; .blend() 0..1; .set_mode(m) as watch_mode; .hidden() ------------
static int script_mode() { return mode(); }
// the face's square in the screen's top left, its side this part of the screen's height: shaders\r3\watch_screen.ps
// WATCH_FACE must be the same
static float script_face_frac() { return 0.3f; }
static float script_blend() { return blend(); }
static bool script_hidden() { return g_hidden; }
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
static void script_fit_strap(script_attachment* att) { fit_strap(att); }

void script_register(lua_State* L)
{
	using namespace luabind;
	module(L, "hud_watch")
	[
		def("mode", &script_mode),
		def("blend", &script_blend),
		def("hidden", &script_hidden),
		def("set_mode", &script_set_mode),
		def("face_frac", &script_face_frac),
		def("attach_pos", &script_attach_pos),
		def("attach_rot", &script_attach_rot),
		def("fit_strap", &script_fit_strap)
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
		find_hidden();
		Msg("watch: configs\\coop_watch.ltx %s", g_cfg.loaded ? "loaded" : "missing");
	}
};

static void script_set_mode(int m)
{
	if (!actor_ok() || !has_watch())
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
	// watch_mode 0|1|2: off, glance, full (tests without the key); 3|4|5: the full mode's click, wheel up, wheel down
	virtual void Execute(LPCSTR args)
	{
		const int m = atoi(args);
		if (m == 3)
			on_key(kWPN_FIRE, true);
		else if (m == 4 || m == 5)
			on_wheel(m == 4 ? 1 : -1);
		else
			script_set_mode(m);
	}
};
void register_console_commands()
{
	CMD1(CCC_WatchReload, "watch_reload");
	CMD1(CCC_WatchMode, "watch_mode");
}
} // namespace hud_watch
