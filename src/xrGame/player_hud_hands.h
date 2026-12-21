// First-person hands, procedural layer on top of the HUD hand animations (task 16):
//  - forearm twist: the wrist's roll about the forearm is spread onto l/r_forearm_twist, so that the forearm does not
//    twist like a candy wrapper where the animation rolls the hand alone;
//  - finger poses: named poses (relaxed, grip, fist...) blended over the animation by rules on the motion's name or
//    from the console;
//  - finger life: each finger lags a little behind the hand's acceleration (a damped spring).
// Everything is tuned in gamedata/configs/hud_hands.ltx (hud_hands_reload re-reads it) and switched with
// hud_hands_twist / hud_hands_fingers / hud_hands_finger_life. Off, or without hud_hands.ltx, the bone callbacks
// leave every bone as the animation made it (the output is the one of the game without this layer).
#pragma once

class IKinematicsAnimated;
class CBoneInstance;

enum
{
	HUD_HANDS_TWIST = (1 << 0),
	HUD_HANDS_FINGERS = (1 << 1),
	HUD_HANDS_LIFE = (1 << 2),
};
extern Flags32 psHudHandsFlags;

class hud_hands_rig
{
public:
	// Finds the arm and finger bones of a hands model and hooks the bone callbacks (keeping any callback already set,
	// e.g. player_hud's thumb). Bones that are missing or arranged differently leave that part off.
	explicit hud_hands_rig(IKinematicsAnimated* model);
	~hud_hands_rig();

	// Logs this frame's numbers (hud_hands_dump).
	void dump() const;
	// hud_hands_selftest: the model's bones computed again without the layer, with it, and without it once more
	// (same animation state): off must equal off bit for bit, only twist and finger bones may differ; plus the
	// cost of a bone pass with and without the layer.
	void selftest();

	struct arm;
	struct joint;

private:
	void frame_begin();
	void update_poses(float dt);
	void bind_config();

	IKinematicsAnimated* m_model;
	arm* m_arms[2];
	joint* m_joints[2][5][3]; // side (l, r), finger (thumb, index, middle, ring, little), joint (base to tip)
	u32 m_frame;
	u32 m_config_version;
	float m_dt;
	u16 m_motion_slot, m_motion_idx; // dominant motion, the rules matched for it
	shared_str m_motion_name;
	int m_rule_pose[2];
	float m_rule_weight[2];
	xr_vector<float> m_pose_weight[2]; // per pose, eased toward the target
	float m_pose_flex[2][5][3]; // blended pose flex (radians) and its weight, per side
	float m_pose_total[2];
	struct spring
	{
		float x, v;
		float open; // 1 for an open finger .. 0 for one curled as in the grip pose: a gripping finger stays put
		Fvector p, vel;
		int history;
		u32 frame;
	} m_life[2][5];

	static void _BCL hand_callback(CBoneInstance* B);
	static void _BCL finger_callback(CBoneInstance* B);
};

// The watch (player_hud_watch.cpp): a named pose on one side (0 left, 1 right) by weight 0..1, over the rules; weight 0
// gives the side back to the rules.
void hud_hands_override_pose(int side, LPCSTR name, float weight);

// Console: hud_hands_twist, hud_hands_fingers, hud_hands_finger_life, hud_hands_reload, hud_hands_pose, hud_hands_dump
void hud_hands_register_console_commands();
