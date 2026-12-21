-- The wrist watch's screen (src/xrGame/player_hud_watch.h): the face UI the game draws each frame into $user$ui_watch,
-- as the 3D PDA's screen (pda_overlay) shows $user$ui.
function normal   (shader, t_base, t_second, t_detail)
	shader:begin  ("pda_overlay","watch_screen")
		: fog			(false)
		: zb			(true,false)
		: blend			(true,blend.srcalpha,blend.invsrcalpha)
		: aref			(true,0)
		: sorting		(2,true)
		: distort		(true)
	shader:dx10texture	("s_base",	t_base)
	shader:dx10texture	("s_watchscreen",	"$user$ui_watch")
	shader:dx10sampler	("smp_base")
end
