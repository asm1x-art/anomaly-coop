// First-person hands, procedural layer (player_hud_hands.h): the pure math, only Fmatrix/Fquaternion/Fvector, so
// that tools/hands/harness can run it outside the engine on the game's own animations.
//
// Conventions (xrCore): a matrix maps v -> v.x*i + v.y*j + v.z*k + c; mul_43(A, B) applies B first, then A
// (a bone's model transform is parent * local). Fmatrix::rotation(Fquaternion) and quat_of() below are inverse
// to each other, so an angle read by twist_angle() and a rotation built by axis_rotation() agree in sign.
#pragma once

namespace hud_hands_math
{
// Quaternion of the rotation part of m (the mapping of Fmatrix::rotation(Fquaternion)); safe for every angle.
IC void quat_of(const Fmatrix& m, Fquaternion& q)
{
	const float tr = m._11 + m._22 + m._33;
	if (tr > 0.f)
	{
		const float s = _sqrt(tr + 1.f) * 2.f;
		q.w = 0.25f * s;
		q.x = (m._32 - m._23) / s;
		q.y = (m._13 - m._31) / s;
		q.z = (m._21 - m._12) / s;
	}
	else if (m._11 > m._22 && m._11 > m._33)
	{
		const float s = _sqrt(1.f + m._11 - m._22 - m._33) * 2.f;
		q.w = (m._32 - m._23) / s;
		q.x = 0.25f * s;
		q.y = (m._12 + m._21) / s;
		q.z = (m._13 + m._31) / s;
	}
	else if (m._22 > m._33)
	{
		const float s = _sqrt(1.f + m._22 - m._11 - m._33) * 2.f;
		q.w = (m._13 - m._31) / s;
		q.x = (m._12 + m._21) / s;
		q.y = 0.25f * s;
		q.z = (m._23 + m._32) / s;
	}
	else
	{
		const float s = _sqrt(1.f + m._33 - m._11 - m._22) * 2.f;
		q.w = (m._21 - m._12) / s;
		q.x = (m._13 + m._31) / s;
		q.y = (m._23 + m._32) / s;
		q.z = 0.25f * s;
	}
}

// Swing-twist split: the angle (radians, -pi..pi) of the part of q that turns about the unit axis a.
IC float twist_angle(const Fquaternion& q, const Fvector& a)
{
	float p = q.x * a.x + q.y * a.y + q.z * a.z;
	float w = q.w;
	if (w < 0.f)
	{
		p = -p;
		w = -w;
	}
	return 2.f * atan2f(p, w);
}

IC float twist_of(const Fmatrix& m, const Fvector& a)
{
	Fquaternion q;
	quat_of(m, q);
	return twist_angle(q, a);
}

// Pure rotation by angle (radians) about the unit axis a.
IC void axis_rotation(Fmatrix& r, const Fvector& a, float angle)
{
	const float s = _sin(angle * 0.5f);
	Fquaternion q;
	q.set(_cos(angle * 0.5f), a.x * s, a.y * s, a.z * s);
	r.rotation(q);
	r.c.set(0.f, 0.f, 0.f);
}

// The forearm twist bone's extra roll (radians). The hand rolls hand_roll about the forearm and the twist bone
// twist_roll (both from the bind pose); the twist bone is brought into [share_min, share_max] of the hand's roll
// (unchanged when already inside), scaled by weight. Faded to nothing while the hand's roll goes from fade_start
// to fade_end (radians): near +-180 its sign flips from one frame to the next, the animation's own twist stays.
IC float twist_delta(float hand_roll, float twist_roll, float share_min, float share_max, float fade_start,
                     float fade_end, float weight)
{
	float lo = hand_roll * share_min, hi = hand_roll * share_max;
	if (lo > hi)
	{
		const float t = lo;
		lo = hi;
		hi = t;
	}
	const float target = twist_roll < lo ? lo : (twist_roll > hi ? hi : twist_roll);
	const float ah = _abs(hand_roll);
	float fade = 1.f;
	if (ah >= fade_end)
		fade = 0.f;
	else if (ah > fade_start)
		fade = (fade_end - ah) / (fade_end - fade_start);
	return (target - twist_roll) * fade * weight;
}

// A finger joint's extra flex (radians) about its flex axis: toward the pose's flex by pose_weight, plus the
// spring's life offset; the result kept within [lo, hi] unless the animation itself is already outside (then
// nothing is pushed further out).
IC float finger_delta(float flex_anim, float pose_flex, float pose_weight, float life, float lo, float hi)
{
	float f = flex_anim + (pose_flex - flex_anim) * pose_weight + life;
	const float l = flex_anim < lo ? flex_anim : lo;
	const float h = flex_anim > hi ? flex_anim : hi;
	if (f < l)
		f = l;
	if (f > h)
		f = h;
	return f - flex_anim;
}

// One step of a damped spring driven by an acceleration (the finger lagging behind the moving hand):
// x'' = -w0^2 x - 2 zeta w0 x' - drive. Semi-implicit Euler, dt <= 1/60 s per step.
IC void spring_step(float& x, float& v, float drive, float w0, float zeta, float dt)
{
	v += (-w0 * w0 * x - 2.f * zeta * w0 * v - drive) * dt;
	x += v * dt;
}

// ---- per bone, as the bone callbacks run them (the harness runs the same functions) ------------------------------

// Bind data of one arm: the hand and the forearm twist bone are both children of the forearm.
struct twist_bind
{
	Fmatrix H0i, T0i; // inverse bind (local) transforms of the hand and of the twist bone
	Fvector axis; // the forearm's long axis in the forearm's frame (toward the hand)
	Fvector axis_t; // the same axis in the twist bone's bind frame
};

IC void twist_bind_make(twist_bind& b, const Fmatrix& hand_bind, const Fmatrix& twist_bind_local)
{
	b.H0i.invert(hand_bind);
	b.T0i.invert(twist_bind_local);
	b.axis.set(hand_bind.c).normalize_safe();
	b.T0i.transform_dir(b.axis_t, b.axis);
	b.axis_t.normalize_safe();
}

struct twist_params
{
	float share_min, share_max, fade_start, fade_end, weight; // angles in radians
};

// forearm, hand: model transforms of this frame; twist: the twist bone's, corrected in place.
// Returns the roll added to the twist bone (radians); hand_roll / twist_roll get the animation's rolls.
IC float apply_twist(const Fmatrix& forearm, const Fmatrix& hand, Fmatrix& twist, const twist_bind& b,
                     const twist_params& p, float& hand_roll, float& twist_roll)
{
	Fmatrix Fi, L, D;
	if (!Fi.invert_b(forearm))
		return 0.f;
	L.mul_43(Fi, hand);
	D.mul_43(L, b.H0i);
	hand_roll = twist_of(D, b.axis);
	L.mul_43(Fi, twist);
	D.mul_43(L, b.T0i);
	twist_roll = twist_of(D, b.axis);
	const float d = twist_delta(hand_roll, twist_roll, p.share_min, p.share_max, p.fade_start, p.fade_end, p.weight);
	if (_abs(d) < 1e-5f)
		return 0.f;
	Fmatrix R, N;
	axis_rotation(R, b.axis_t, d);
	N.mul_43(twist, R);
	twist.set(N);
	return d;
}

// One finger joint: its bind (local) transform, flex axis in its own frame, the direction its child moves when it
// flexes (in its own frame, for the spring's drive) and its flex limits from the bind pose (radians).
struct finger_bind
{
	Fmatrix L0i;
	Fvector axis;
	Fvector move;
	float lo, hi;
};

IC void finger_bind_make(finger_bind& b, const Fmatrix& bind_local, const Fvector& axis, const Fvector& child_offset,
                         float lo, float hi)
{
	b.L0i.invert(bind_local);
	b.axis.set(axis).normalize_safe();
	Fmatrix R;
	axis_rotation(R, b.axis, 0.01f);
	Fvector r;
	R.transform_dir(r, child_offset);
	b.move.sub(r, child_offset).normalize_safe();
	b.lo = lo;
	b.hi = hi;
}

// The joint's flex from the bind pose (radians) given its parent's and its own model transforms.
IC float finger_flex(const Fmatrix& parent, const Fmatrix& bone, const finger_bind& b)
{
	Fmatrix Pi, L, E;
	if (!Pi.invert_b(parent))
		return 0.f;
	L.mul_43(Pi, bone);
	E.mul_43(b.L0i, L);
	return twist_of(E, b.axis);
}

// Bends the joint by delta (radians) about its flex axis; its children follow when they are computed after it.
IC void finger_rotate(Fmatrix& bone, const finger_bind& b, float delta)
{
	Fmatrix R, N;
	axis_rotation(R, b.axis, delta);
	N.mul_43(bone, R);
	bone.set(N);
}
} // namespace hud_hands_math
