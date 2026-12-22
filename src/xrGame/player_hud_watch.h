// The wrist watch instead of the HUD (https://app.notion.com/p/43dd89dbf39d81a1b81ae7d7ae3f5179):
//  - a short press of the watch key ("custom19") is a glance: the weapon moves up, the left hand with the watch comes
//    close to the eye, shots spread more; a press held past tap_time is the full mode: the weapon goes away, the watch
//    comes to the middle, the right hand's fingers go onto its buttons, the mouse wheel and the left button go to the
//    watch's UI (Lua), walking only;
//  - both arms are posed over whatever the hands play: an IK layer on the hands' bone callbacks reaches the watch
//    pose given in configs\coop_watch.ltx (no new animations, the same for every weapon and every hands model);
//  - the watch itself is a script attachment on the left forearm (Lua, coop_watch.script); its screen samples
//    $user$ui_watch, a picture of the face UI (Lua window) drawn each frame before the scene like the 3D PDA's.
// Everything tunable is in configs\coop_watch.ltx: watch_reload re-reads it in the running game.
#pragma once

class player_hud;
class IKinematicsAnimated;

namespace hud_watch
{
enum EMode
{
	eOff = 0,
	eGlance,
	eFull,
};

// player_hud::load / unload of the hands models: hooks the IK on the arm bones (after the hands rig)
void on_hands_load(const shared_str& section, IKinematicsAnimated* model, IKinematicsAnimated* model_2);
// debug = true in coop_watch.ltx: a line per frame of a transition, the watch against the hand (after the bones)
void trace(player_hud* hud, const Fmatrix& cam);
void on_hands_unload();

// player_hud::update, before the bones are calculated. cam: the HUD camera (the eye; the watch frames in
// coop_watch.ltx are in its frame). trans: the right model's HUD frame (item 0), trans_2: the
// left one's; the weapon's glance offset is applied to trans here. m_attach_offset(_2): the models' offsets.
void update(player_hud* hud, const Fmatrix& cam, Fmatrix& trans, const Fmatrix& trans_2, const Fmatrix& attach_offset,
	const Fmatrix& attach_offset_2);

// the arms must be drawn even with nothing in the hands
bool arms_visible();

// actor input: true = taken by the watch
bool on_key(int cmd, bool press);
bool on_wheel(int direction);

// gameplay
float dispersion_factor(); // x fire dispersion
bool blocks_sprint();
bool blocks_run(); // walking only
float move_factor(); // x walk speed

// Level::OnRender, before the scene: the face UI into $user$ui_watch
// the face window's Lua update, in the frame (CLevel::OnFrame); render_screen draws it into the target during the render
void frame_screen();
void render_screen();

int mode();
float blend(); // 0..1 the watch's weight on the left arm

void register_console_commands();
void script_register(lua_State* L); // Lua module "hud_watch"
} // namespace hud_watch
