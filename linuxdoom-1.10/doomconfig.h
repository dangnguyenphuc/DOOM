//-----------------------------------------------------------------------------
//
// DESCRIPTION:
//	Build-time configuration. Edit these values and rebuild.
//	This replaces the command line options and the ~/.doomrc file.
//
//	Key values are the KEY_* codes from doomdef.h, or a lowercase
//	ASCII character in quotes, e.g. 'w'.
//
//-----------------------------------------------------------------------------

#ifndef __DOOMCONFIG__
#define __DOOMCONFIG__


//
// GAME
//

// The shareware IWAD, relative to the working directory.
#define CFG_WAD_PATH		"wads/doom1.wad"

// Skill at startup:
//  0 = I'm too young to die, 1 = Hey, not too rough,
//  2 = Hurt me plenty, 3 = Ultra-Violence, 4 = Nightmare!
#define CFG_START_SKILL		2

// Map at startup, E1M1..E1M9. "-warp N" on the command line overrides it.
#define CFG_START_MAP		1


//
// DISPLAY
//

// Window scale: 1 = 320x200, 2 = 640x400.
#define CFG_SCREEN_SCALE	2

// 1 = grab the mouse pointer and use it to turn, move and fire.
#define CFG_GRAB_MOUSE		0

// Gamma correction level, 0 (off) .. 4 (brightest). F11 cycles it.
#define CFG_GAMMA		0

// View size, 3 .. 11 (10 = full width with status bar,
//  11 = no status bar). The - and = keys change it.
#define CFG_SCREENBLOCKS	9

// 0 = high detail, 1 = low detail. F5 toggles it.
#define CFG_DETAIL		0

// 1 = show HUD messages ("Picked up a shotgun."). Options menu toggles it.
#define CFG_SHOW_MESSAGES	1


//
// KEYBOARD
//

#define CFG_KEY_UP		KEY_UPARROW	// move forward
#define CFG_KEY_DOWN		KEY_DOWNARROW	// move backward
#define CFG_KEY_LEFT		KEY_LEFTARROW	// turn left
#define CFG_KEY_RIGHT		KEY_RIGHTARROW	// turn right
#define CFG_KEY_STRAFELEFT	','
#define CFG_KEY_STRAFERIGHT	'.'
#define CFG_KEY_FIRE		KEY_RCTRL	// both Ctrl keys
#define CFG_KEY_USE		' '		// open doors, switches
#define CFG_KEY_STRAFE		KEY_RALT	// hold: turn keys strafe
#define CFG_KEY_SPEED		KEY_RSHIFT	// hold: run
#define CFG_KEY_SCREENSHOT	KEY_F12		// saves DOOMnn.pcx


//
// MOUSE (only used when CFG_GRAB_MOUSE is 1)
//

// Buttons: 0 = left, 1 = middle, 2 = right.
#define CFG_MOUSEB_FIRE		0
#define CFG_MOUSEB_STRAFE	1
#define CFG_MOUSEB_FORWARD	2

// Sensitivity, 0 .. 9. Options menu changes it.
#define CFG_MOUSE_SENSITIVITY	5


#endif
