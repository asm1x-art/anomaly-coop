// Runs the hands layer's per-bone functions (src/xrGame/player_hud_hands_math.h, the ones the bone callbacks call)
// over HUD motions exported by export.py, walking the skeleton the way CKinematics::Bone_Calculate does (parent
// first, children in bone order, a bone's callback right after its own transform). Writes every bone's model
// transform per frame for each mode, for verify.py, and times the work of one frame.
//   harness.exe <in.bin> <out.bin>
#include "shim.h"
#include "xrCore/vector.h"
#include "xrGame/player_hud_hands_math.h"
#include <vector>
#include <chrono>

using namespace hud_hands_math;

struct Joint
{
	finger_bind bind;
	int bone;
};

static int nb;
static std::vector<int> parent;
static std::vector<std::vector<int>> children;
static std::vector<Fmatrix> bind_;
static twist_params tp;
static Joint joints[2][5][3];
static float poses[3][2][5][3];
static float life_gain, life_w0, life_zeta, life_max, life_speed_max, finger_len;
static int forearm[2], twist[2], hand[2];
static twist_bind tb[2];
static int joint_of[256]; // bone -> s*15 + f*3 + j, or -1

struct Mode
{
	bool twist;
	int pose; // -1 none
	float weight;
	float life; // constant life offset (radians) on every finger joint, for the limit check
};
static const Mode modes[] = {{false, -1, 0.f, 0.f}, {true, -1, 0.f, 0.f}, {false, 0, 1.f, 0.f}, {false, 1, 0.5f, 0.f},
                             {true, 1, 1.f, 0.f}, {false, 2, 1.f, 0.6f}};
static const int nmodes = sizeof(modes) / sizeof(modes[0]);

static float rd_f(FILE* f) { float v; fread(&v, 4, 1, f); return v; }
static int rd_i(FILE* f) { int v; fread(&v, 4, 1, f); return v; }
static void rd_m(FILE* f, Fmatrix& m)
{
	float v[12];
	fread(v, 4, 12, f);
	m.identity();
	m._11 = v[0]; m._12 = v[1]; m._13 = v[2];
	m._21 = v[3]; m._22 = v[4]; m._23 = v[5];
	m._31 = v[6]; m._32 = v[7]; m._33 = v[8];
	m._41 = v[9]; m._42 = v[10]; m._43 = v[11];
}
static void wr_m(FILE* f, const Fmatrix& m)
{
	float v[12] = {m._11, m._12, m._13, m._21, m._22, m._23, m._31, m._32, m._33, m._41, m._42, m._43};
	fwrite(v, 4, 12, f);
}

static void calc(int b, const Fmatrix& par, const std::vector<Fmatrix>& loc, std::vector<Fmatrix>& W, const Mode& m,
                 float diag[2][3])
{
	W[b].mul_43(par, loc[b]);
	// the bone's callback
	for (int s = 0; s < 2; ++s)
		if (m.twist && b == hand[s])
			diag[s][2] = apply_twist(W[forearm[s]], W[b], W[twist[s]], tb[s], tp, diag[s][0], diag[s][1]);
	if (joint_of[b] >= 0 && (m.pose >= 0 || m.life != 0.f))
	{
		const int k = joint_of[b], s = k / 15, fi = (k / 3) % 5, j = k % 3;
		const Joint& J = joints[s][fi][j];
		const float flex = finger_flex(W[parent[b]], W[b], J.bind);
		const float pf = m.pose >= 0 ? poses[m.pose][s][fi][j] : 0.f;
		const float d = finger_delta(flex, pf, m.pose >= 0 ? m.weight : 0.f, m.life, J.bind.lo, J.bind.hi);
		if (_abs(d) > 1e-5f)
			finger_rotate(W[b], J.bind, d);
	}
	for (int c : children[b])
		calc(c, W[b], loc, W, m, diag);
}

int main(int argc, char** argv)
{
	if (argc < 3)
	{
		printf("harness <in.bin> <out.bin>\n");
		return 1;
	}
	FILE* f = fopen(argv[1], "rb");
	if (!f)
		return 1;
	nb = rd_i(f);
	parent.resize(nb);
	children.resize(nb);
	bind_.resize(nb);
	int root = -1;
	for (int i = 0; i < nb; ++i)
	{
		parent[i] = rd_i(f);
		rd_m(f, bind_[i]);
		if (parent[i] < 0)
			root = i;
		else
			children[parent[i]].push_back(i);
	}
	tp.share_min = rd_f(f);
	tp.share_max = rd_f(f);
	tp.fade_start = rd_f(f);
	tp.fade_end = rd_f(f);
	tp.weight = rd_f(f);
	for (int i = 0; i < 256; ++i)
		joint_of[i] = -1;
	Fvector axes[2][5][3];
	float lims[2][5][3][2];
	for (int s = 0; s < 2; ++s)
		for (int fi = 0; fi < 5; ++fi)
			for (int j = 0; j < 3; ++j)
			{
				axes[s][fi][j].x = rd_f(f);
				axes[s][fi][j].y = rd_f(f);
				axes[s][fi][j].z = rd_f(f);
				lims[s][fi][j][0] = rd_f(f);
				lims[s][fi][j][1] = rd_f(f);
				const int b = rd_i(f);
				joints[s][fi][j].bone = b;
				joint_of[b] = s * 15 + fi * 3 + j;
			}
	// child offsets as player_hud_hands.cpp takes them: the next joint's bind offset, the tip its own
	for (int s = 0; s < 2; ++s)
		for (int fi = 0; fi < 5; ++fi)
			for (int j = 0; j < 3; ++j)
			{
				const int b = joints[s][fi][j].bone;
				const Fvector& off = j < 2 ? bind_[joints[s][fi][j + 1].bone].c : bind_[b].c;
				finger_bind_make(joints[s][fi][j].bind, bind_[b], axes[s][fi][j], off, lims[s][fi][j][0],
				                 lims[s][fi][j][1]);
			}
	for (int p = 0; p < 3; ++p)
		for (int s = 0; s < 2; ++s)
			for (int fi = 0; fi < 5; ++fi)
				for (int j = 0; j < 3; ++j)
					poses[p][s][fi][j] = rd_f(f);
	life_gain = rd_f(f);
	life_w0 = rd_f(f);
	life_zeta = rd_f(f);
	life_max = rd_f(f);
	life_speed_max = rd_f(f);
	finger_len = rd_f(f);
	// arms: the bone names are not in the file; the exporter keeps the wpn_hand bone order
	// (l: forearm 3, twist 4, hand 5; r: forearm 24, twist 25, hand 26), checked against the parents here
	const int arm_ids[2][3] = {{3, 4, 5}, {24, 25, 26}};
	for (int s = 0; s < 2; ++s)
	{
		forearm[s] = arm_ids[s][0];
		twist[s] = arm_ids[s][1];
		hand[s] = arm_ids[s][2];
		if (parent[twist[s]] != forearm[s] || parent[hand[s]] != forearm[s])
		{
			printf("unexpected skeleton\n");
			return 1;
		}
		twist_bind_make(tb[s], bind_[hand[s]], bind_[twist[s]]);
	}

	FILE* o = fopen(argv[2], "wb");
	const int nm = rd_i(f);
	fwrite(&nm, 4, 1, o);
	fwrite(&nmodes, 4, 1, o);
	std::vector<Fmatrix> loc(nb), W(nb);
	std::vector<float> lifes; // |life| on base joints, degrees, every frame of every finger
	const float dt = 1.f / 30.f; // the motions' key rate: the engine's interpolation between keys gives the same kicks
	double work_s = 0.0;
	long long work_n = 0;
	Fmatrix I;
	I.identity();
	for (int mi = 0; mi < nm; ++mi)
	{
		const int len = rd_i(f);
		std::string name(len, ' ');
		fread(&name[0], 1, len, f);
		const int frames = rd_i(f);
		fwrite(&len, 4, 1, o);
		fwrite(name.data(), 1, len, o);
		fwrite(&frames, 4, 1, o);
		struct
		{
			float x, v;
			Fvector p, vel;
			int history;
		} sp[2][5] = {};
		for (int fr = 0; fr < frames; ++fr)
		{
			for (int i = 0; i < nb; ++i)
				rd_m(f, loc[i]);
			{
				// the finger spring as player_hud_hands.cpp steps it, on the plain animation
				float diag[2][3];
				calc(root, I, loc, W, modes[0], diag);
				for (int s = 0; s < 2; ++s)
					for (int fi = 0; fi < 5; ++fi)
					{
						auto& L = sp[s][fi];
						const Joint& J = joints[s][fi][0];
						const Fvector& p = W[J.bone].c;
						Fvector vel, acc;
						vel.sub(p, L.p).div(dt);
						acc.sub(vel, L.vel).div(dt);
						if (vel.magnitude() > life_speed_max)
							L.history = 0;
						if (L.history < 2)
							acc.set(0.f, 0.f, 0.f);
						L.history = std::min(L.history + 1, 2);
						L.p.set(p);
						L.vel.set(vel);
						Fvector m;
						W[J.bone].transform_dir(m, J.bind.move);
						const float drive = life_gain * m.dotproduct(acc) / finger_len;
						const int n = (int)ceilf(dt * 120.f);
						for (int k = 0; k < n; ++k)
							spring_step(L.x, L.v, drive, life_w0, life_zeta, dt / n);
						if (!_valid(L.x) || _abs(L.x) > 4.f * life_max)
							L.x = L.v = 0.f;
						// open 1 .. 0 between the relaxed (0) and grip (1) poses of the base joint, as life_open_pose /
						// life_grip_pose in hud_hands.ltx
						const float a = poses[0][s][fi][0], b = poses[1][s][fi][0];
						const float fl = finger_flex(W[parent[J.bone]], W[J.bone], J.bind);
						const float open = _abs(b - a) > 1e-3f ? 1.f - std::clamp((fl - a) / (b - a), 0.f, 1.f) : 1.f;
						lifes.push_back(_abs(life_max * tanhf(L.x / life_max)) * open * 180.f / PI);
					}
			}
			for (int md = 0; md < nmodes; ++md)
			{
				float diag[2][3] = {};
				calc(root, I, loc, W, modes[md], diag);
				for (int i = 0; i < nb; ++i)
					wr_m(o, W[i]);
				fwrite(diag, 4, 6, o);
			}
			// cost of the layer on one frame of both arms (twist + every finger joint with a pose), against the
			// plain hierarchy walk: 200 repeats each
			using clk = std::chrono::high_resolution_clock;
			float diag[2][3];
			auto t0 = clk::now();
			for (int r = 0; r < 200; ++r)
				calc(root, I, loc, W, modes[0], diag);
			auto t1 = clk::now();
			for (int r = 0; r < 200; ++r)
				calc(root, I, loc, W, modes[4], diag);
			auto t2 = clk::now();
			work_s += std::chrono::duration<double>((t2 - t1) - (t1 - t0)).count() / 200.0;
			++work_n;
		}
	}
	fclose(o);
	fclose(f);
	// the twist correction across the hand's whole roll range, with the wrap from +180 to -180: the twist bone's
	// final roll must never jump (a flip shows as a jump of up to 2 x 180 x share)
	float worst = 0.f, worst_h = 0.f, worst_t = 0.f;
	const float tws[] = {-170.f, -90.f, -30.f, 0.f, 30.f, 90.f, 170.f};
	for (float tw : tws)
	{
		const float t = tw * PI / 180.f;
		float prev = 0.f;
		for (int i = 0; i <= 7200; ++i)
		{
			const float h = (-180.f + i * 0.05f) * PI / 180.f;
			const float fin = t + twist_delta(h, t, tp.share_min, tp.share_max, tp.fade_start, tp.fade_end, tp.weight);
			if (i > 0 && _abs(fin - prev) > worst)
			{
				worst = _abs(fin - prev);
				worst_h = h;
				worst_t = t;
			}
			prev = fin;
		}
		// -180 and +180 are the same roll
		const float a = t + twist_delta(-PI, t, tp.share_min, tp.share_max, tp.fade_start, tp.fade_end, tp.weight);
		const float b = t + twist_delta(PI, t, tp.share_min, tp.share_max, tp.fade_start, tp.fade_end, tp.weight);
		if (_abs(a - b) > worst)
		{
			worst = _abs(a - b);
			worst_h = PI;
			worst_t = t;
		}
	}
	printf("twist sweep: largest step of the twist bone's roll per 0.05 deg of hand roll: %.3f deg (hand %.1f, "
	       "twist %.1f)\n", worst * 180.f / PI, worst_h * 180.f / PI, worst_t * 180.f / PI);
	std::sort(lifes.begin(), lifes.end());
	if (!lifes.empty())
	{
		const size_t n = lifes.size();
		size_t near_max = 0;
		for (float v : lifes)
			if (v > 0.9f * life_max * 180.f / PI)
				++near_max;
		printf("finger life (base joint, deg): p50 %.2f p90 %.2f p99 %.2f max %.2f; over 90%% of life_max in %.2f%% of "
		       "frames\n", lifes[n / 2], lifes[n * 9 / 10], lifes[n * 99 / 100], lifes[n - 1],
		       100.0 * near_max / n);
	}
	printf("motions %d, frames %lld, layer cost per frame (both arms, twist + 30 finger joints): %.2f us\n", nm,
	       work_n, work_s / double(work_n) * 1e6);
	return 0;
}
