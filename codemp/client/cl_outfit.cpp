/*
===========================================================================
Copyright (C) 2026, OpenJK contributors

This file is part of the OpenJK source code.

OpenJK is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2 as
published by the Free Software Foundation.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, see <http://www.gnu.org/licenses/>.
===========================================================================
*/

// cl_outfit.cpp -- /hood, /cloak and /mask: hood up or down, cloak or robe on or off, mask or helmet
// on or off, each look one of the character's presets, linked together in the presets' window (/outfits).
//
// A hood is part of the cloak, or on its own; a mask on its own, or goes with the cloak or the hood.
// What goes with something needs it on, and comes off with it.
//
// The preset worn is all there is to know: nothing else is kept or sent about who wears what. A
// command plays a gesture, the arms going to the hood, the collar or the face, and the preset is put
// on as the hands get there, its holster with it. So everyone sees the change, and those with this
// client the gesture too, sent through C1B3R as
//
//   cmd:outfit/<client>/<gesture>/<1 on, 0 off>: <model/skin it changes to>
//
// The change goes by the server, and comes when it comes: it's asked for a ping before the hands are
// there, and they wait for it (OF_WAIT_MS at most). The gesture is drawn on a copy of the body, as
// custom emotes are (cl_animmanager.cpp), made anew each frame from the body as it is, so the new
// skin, a new body to the game, goes on with it.
//
// What comes off, or goes on, moves: the robe opens and slides down, the hood rolls over the head. The
// two presets' skins say what it is (shown in one, not in the other, and named as one: hips_robe), and
// it's drawn over the body as a model of its own, whose points the renderer moves (rd-common/tr_garment.h).
// Nothing of it apart from the body in the skins, or a renderer without it: the skin just changes.
//
// The gestures' arm poses, and the ways the garments move, are from Vytorin's "Hood MP" mod for OpenJK
// (GPLv2), made for RPMod's players.

#include "client.h"
#include "ghoul2/G2.h"
#include "cl_outfit.h"
#include "cl_presence.h"

#define OF_FILE				"outfits.txt"
#define OF_WAIT_MS			1200		// the hands wait this long for the new skin
#define OF_AGAIN_MS			3000		// a change the server let drop (it takes 3 in 6 seconds) sent again
#define OF_DEFER_MS			1500		// cg_deferPlayers is put back this long after the last gesture
#define OF_ASK_MS			100			// a change is asked for this much over a ping ahead: a server frame, and loading it
#define OF_LEAD_MS			120			// before the arms move
#define OF_BLEND_MS			150			// into the standing pose the gestures are made on, and out of it
#define OF_STILL			20.0f		// standing still
#define OF_ARM_BONES		4
#define OF_KEYS				9
#define OF_PIECES			48			// a garment's surfaces

enum {
	OG_HOOD, OG_MASK, OG_HELMET, OG_CLOAK, OG_CLOAK_NECK, OG_CLOAK_SHOULDERS, OG_ROBE, OG_SCARF, OG_BLINDFOLD, OG_NUM
};

// swap: how far into taking it off (the hood: putting it up) the skin changes, as the hands have it
static const struct {
	int			ms;
	float		swap;
} ofGestures[OG_NUM] = {
	{ 1540, 0.50f }, { 1540, 0.42f }, { 1540, 0.45f }, { 1540, 0.45f }, { 1540, 0.45f }, { 1540, 0.45f },
	{ 1725, 0.45f }, { 1540, 0.50f }, { 1540, 0.45f }
};

// what's chosen in the window, and the gesture each is
static const struct {
	const char	*word, *title;
	int			gesture;
	const char	*noun, *command;				// what the looks and the messages call it
} ofCloaks[] = {
	{ "robe", "Robe", OG_ROBE, "robe", "/robe" }, { "cloak", "Cloak", OG_CLOAK, "cloak", "/cloak" },
	{ "neck", "Cloak, neck clasp", OG_CLOAK_NECK, "cloak", "/cloak" }, { "shoulders", "Cloak, shoulders", OG_CLOAK_SHOULDERS, "cloak", "/cloak" },
}, ofMasks[] = {
	{ "mask", "Mask", OG_MASK, "mask", "/mask" }, { "helmet", "Helmet", OG_HELMET, "helmet", "/helmet" },
	{ "scarf", "Scarf", OG_SCARF, "scarf", "/mask" }, { "blindfold", "Blindfold", OG_BLINDFOLD, "blindfold", "/mask" },
};

// what a hood or a mask goes with, as the file has it
static const struct {
	const char	*word;
	int			bit;
} ofLinks[] = {
	{ "own", 0 }, { "cloak", OF_CLOAK }, { "hood", OF_HOOD },
};

static_assert( OG_HOOD + 1 == GARMENT_HOOD && OG_CLOAK_NECK + 1 == GARMENT_CLOAK_NECK && OG_ROBE + 1 == GARMENT_ROBE && OG_NUM == GARMENT_BLINDFOLD, "tr_types.h's garments" );

typedef struct {
	int			character;						// whose presets they are (C1B3R's id), 0 none's
	char		looks[OF_LOOKS][9];				// by OF_HOOD | OF_CLOAK | OF_MASK: a preset's id, "" not set
	int			cloak, mask;					// in ofCloaks, ofMasks
	int			hoodWith, maskWith;				// in ofLinks: what has to be on for it, 0 on its own (a hood: never 2)
} ofOutfit_t;

static ofOutfit_t	ofOutfits[OF_MAX];
static int			ofNum;
static qboolean		ofLoaded;
static int			ofLastOutfit, ofLastBits;	// put on last: which, when two looks are the same

static int			ofNext;						// asked for while one plays: done after it, 0 none

// cg_deferPlayers (on in the base game) shows someone whose skin changed as somebody else until the
// scoreboard's looked at: off while others' gestures play, as their new skin is loaded by then
static char			ofDefer[16];				// what it was, "" left alone
static int			ofDeferTime;

// your last change, till the server has it
static struct {
	int			tries, time;
	char		from[MAX_QPATH], to[MAX_QPATH];
} ofSent;

// a gesture playing, by client
static struct {
	qboolean	active;
	int			gesture;
	qboolean	on;
	float		ms, waited;
	char		from[MAX_QPATH], to[MAX_QPATH];
	qboolean	asked;							// yours: the preset put on
	char		preset[9], before[9];			// yours: it, and the one worn before
} ofPlay[MAX_CLIENTS];

// the garment of a gesture playing, by client: those of the look with it that aren't in the one without
static struct {
	qboolean		there, shown;				// it has one; it's on its way now
	CGhoul2Info_v	*g2;						// the look with it, all but it left out
	qhandle_t		skin;
	const void		*body;						// this frame's body it's drawn over
	float			pull;
	int				num;
	char			names[OF_PIECES][MAX_QPATH];
	int				numLow;						// the hood's: it lowered, in the look without
	char			low[8][MAX_QPATH];
} ofCloth[MAX_CLIENTS];

// each key's left humerus, left radius, right humerus and right radius, from standing (BOTH_STAND1)
static const float ofPoses[OG_NUM][OF_KEYS][OF_ARM_BONES * 3] = {
	{	// hood
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -5.3f, 14.6f, -32.3f, 89.8f, 23.1f, 23.0f, -7.7f, -14.6f, 30.7f, 80.6f, -0.5f, -0.6f },
		{ 22.1f, -45.7f, -35.0f, 119.7f, -0.4f, 0.0f, 13.0f, 44.1f, 39.2f, 116.4f, 0.3f, 0.2f },
		{ -4.1f, -115.1f, -107.6f, 137.9f, -0.3f, 0.1f, -45.5f, 93.6f, 117.6f, 138.4f, 0.2f, 0.1f },
		{ 24.4f, -102.8f, -116.3f, 112.8f, -0.4f, -0.1f, -2.2f, 79.1f, 120.6f, 113.0f, 0.4f, 0.2f },
		{ 43.2f, -84.1f, -107.5f, 93.5f, -1.5f, -1.2f, 18.1f, 62.9f, 109.6f, 93.1f, 2.0f, 1.9f },
		{ 48.8f, -54.6f, -72.3f, 100.5f, -0.6f, -0.3f, 28.0f, 47.8f, 82.9f, 98.7f, 0.8f, 0.7f },
		{ 3.0f, -5.0f, -35.1f, 101.9f, -0.6f, -0.2f, -2.9f, 4.2f, 35.0f, 95.1f, 1.2f, 1.1f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
	{	// mask
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -5.3f, 14.6f, -32.3f, 89.8f, 23.1f, 23.0f, -7.7f, -14.6f, 30.7f, 80.6f, -0.5f, -0.6f },
		{ 31.2f, -3.1f, -38.7f, 117.9f, -0.4f, 0.0f, 19.9f, 0.6f, 50.8f, 111.5f, 0.4f, 0.3f },
		{ 55.0f, -44.5f, -74.2f, 119.8f, -0.4f, 0.0f, 35.9f, 35.5f, 86.2f, 116.5f, 0.3f, 0.2f },
		{ 56.2f, -26.5f, -60.6f, 75.5f, 0.1f, 0.4f, 36.7f, 27.0f, 78.8f, 71.4f, -0.2f, -0.3f },
		{ 54.0f, -2.6f, -44.5f, 48.6f, 0.0f, 0.2f, 39.8f, 11.4f, 67.9f, 42.1f, 0.0f, -0.1f },
		{ 36.6f, 25.2f, -22.7f, 40.5f, 0.0f, 0.1f, 34.9f, -16.1f, 42.1f, 28.8f, 0.0f, -0.1f },
		{ 2.4f, 32.8f, -28.8f, 66.1f, 0.0f, 0.3f, 2.8f, -30.7f, 30.6f, 54.4f, -0.1f, -0.1f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
	{	// helmet
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -5.3f, 14.6f, -32.3f, 89.8f, 23.1f, 23.0f, -7.7f, -14.6f, 30.7f, 80.6f, -0.5f, -0.6f },
		{ 25.3f, -11.4f, -37.8f, 123.5f, -0.4f, 0.0f, 14.0f, 6.5f, 46.9f, 117.7f, 0.3f, 0.2f },
		{ 47.3f, -81.4f, -108.6f, 132.1f, -0.3f, 0.1f, 29.2f, 59.7f, 115.9f, 130.7f, 0.3f, 0.1f },
		{ 31.0f, -97.7f, -127.2f, 71.4f, 0.1f, 0.3f, 6.5f, 69.9f, 126.0f, 72.4f, -0.2f, -0.3f },
		{ 40.9f, -79.9f, -131.6f, 27.6f, 0.0f, 0.1f, 16.2f, 49.8f, 125.2f, 31.0f, 0.0f, -0.1f },
		{ 39.1f, 16.0f, -28.9f, 52.2f, 0.0f, 0.2f, 33.4f, -7.7f, 48.1f, 42.9f, 0.0f, -0.1f },
		{ 2.4f, 32.8f, -28.8f, 66.1f, 0.0f, 0.3f, 2.8f, -30.7f, 30.6f, 54.4f, -0.1f, -0.1f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
	{	// cloak
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -5.3f, 14.6f, -32.3f, 89.8f, 23.1f, 23.0f, -7.7f, -14.6f, 30.7f, 80.6f, -0.5f, -0.6f },
		{ 25.7f, 4.3f, -36.5f, 117.9f, -0.4f, 0.0f, 15.8f, -7.2f, 47.6f, 110.6f, 0.4f, 0.3f },
		{ 53.8f, 0.6f, -42.1f, 128.1f, -0.4f, 0.1f, 40.1f, -1.2f, 62.0f, 121.5f, 0.3f, 0.2f },
		{ -12.9f, -32.1f, -58.4f, 128.4f, -0.4f, 0.1f, -4.2f, 22.6f, 40.2f, 125.6f, 0.3f, 0.1f },
		{ -35.2f, -46.1f, -36.1f, 96.1f, -0.9f, -0.6f, -28.0f, 42.0f, 3.7f, 106.8f, 0.4f, 0.3f },
		{ -40.0f, -55.4f, -32.9f, 72.5f, 0.1f, 0.3f, -36.3f, 30.6f, -23.7f, 90.8f, 6.9f, 6.8f },
		{ -58.0f, -50.3f, 20.0f, 97.6f, -0.8f, -0.5f, -35.9f, 0.2f, -16.1f, 77.7f, -0.4f, -0.5f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
	{	// cloak, clasp at the neck
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -5.3f, 14.6f, -32.3f, 89.8f, 23.1f, 23.0f, -7.7f, -14.6f, 30.7f, 80.6f, -0.5f, -0.6f },
		{ 28.1f, 20.7f, -29.6f, 110.8f, -0.4f, -0.1f, 6.5f, -18.2f, 38.4f, 97.3f, 0.9f, 0.8f },
		{ 36.2f, 25.8f, -25.8f, 119.3f, -0.4f, 0.0f, 30.0f, -19.1f, 43.7f, 108.7f, 0.4f, 0.3f },
		{ 29.1f, 13.5f, -32.0f, 110.7f, -0.4f, -0.1f, 27.3f, -3.5f, 50.3f, 106.1f, 0.5f, 0.3f },
		{ -9.8f, -29.3f, -54.3f, 110.4f, -0.4f, -0.1f, -21.6f, 33.5f, 22.6f, 119.8f, 0.3f, 0.2f },
		{ -36.5f, -48.0f, -34.2f, 81.3f, 0.3f, 0.6f, -36.3f, 30.6f, -23.7f, 90.8f, 6.9f, 6.8f },
		{ -58.0f, -50.3f, 20.0f, 97.6f, -0.8f, -0.5f, -35.9f, 0.2f, -16.1f, 77.7f, -0.4f, -0.5f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
	{	// cloak, at the shoulders
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -5.3f, 14.6f, -32.3f, 89.8f, 23.1f, 23.0f, -7.7f, -14.6f, 30.7f, 80.6f, -0.5f, -0.6f },
		{ 13.1f, 5.6f, -33.3f, 118.5f, -0.4f, 0.0f, -4.2f, -12.3f, 34.7f, 91.2f, 4.9f, 4.8f },
		{ 13.0f, 1.2f, -33.7f, 124.7f, -0.4f, 0.0f, 3.8f, -8.5f, 37.7f, 112.9f, 0.4f, 0.2f },
		{ 11.6f, -23.6f, -35.2f, 110.0f, -0.4f, -0.1f, 5.3f, -6.3f, 38.5f, 117.2f, 0.3f, 0.2f },
		{ -25.1f, -38.1f, -50.9f, 105.5f, -0.5f, -0.2f, -21.6f, 33.5f, 22.6f, 119.8f, 0.3f, 0.2f },
		{ -36.5f, -48.0f, -34.2f, 81.3f, 0.3f, 0.6f, -36.3f, 30.6f, -23.7f, 90.8f, 6.9f, 6.8f },
		{ -58.0f, -50.3f, 20.0f, 97.6f, -0.8f, -0.5f, -35.9f, 0.2f, -16.1f, 77.7f, -0.4f, -0.5f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
	{	// robe with sleeves
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -26.9f, 9.3f, -21.8f, 56.9f, 0.0f, 0.2f, -19.5f, -3.7f, 10.1f, 45.7f, 0.0f, -0.1f },
		{ -36.4f, -16.3f, -30.7f, 52.3f, 0.0f, 0.2f, -33.0f, 19.9f, 7.8f, 46.7f, 0.0f, -0.1f },
		{ -48.3f, -38.8f, -21.5f, 48.3f, 0.0f, 0.2f, -39.9f, 54.7f, -9.5f, 40.2f, 0.0f, -0.1f },
		{ -58.6f, 55.5f, -34.0f, 42.4f, 0.0f, 0.1f, -51.1f, -13.1f, -9.8f, 31.9f, 0.0f, -0.1f },
		{ -39.0f, 47.4f, -9.5f, 29.4f, 0.0f, 0.1f, -27.4f, -42.3f, -7.3f, 10.8f, 0.0f, 0.0f },
		{ -30.0f, 22.6f, -15.1f, 42.7f, 0.0f, 0.1f, -27.0f, -38.4f, -6.2f, 27.2f, 0.0f, -0.1f },
		{ -15.0f, 19.1f, -14.0f, 38.8f, 0.0f, 0.1f, -2.4f, -9.3f, 15.4f, 23.3f, 0.0f, 0.0f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
	{	// scarf
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -9.2f, 24.8f, -40.8f, 94.8f, -1.1f, -0.8f, -8.9f, -33.3f, 42.7f, 75.7f, -0.3f, -0.4f },
		{ 24.9f, 4.5f, -36.3f, 124.4f, -0.4f, 0.0f, 17.0f, -21.8f, 44.2f, 99.8f, 0.7f, 0.6f },
		{ 53.5f, 15.9f, -32.0f, 135.6f, -0.3f, 0.1f, 34.6f, -19.6f, 48.5f, 106.2f, 0.5f, 0.3f },
		{ 28.9f, -6.9f, -39.8f, 103.9f, -0.5f, -0.2f, 37.2f, -22.8f, 47.4f, 89.9f, -49.7f, -49.9f },
		{ 11.2f, -13.4f, -40.4f, 72.2f, 0.1f, 0.3f, 18.3f, -24.7f, 33.9f, 77.5f, -0.4f, -0.5f },
		{ -3.2f, 0.4f, -33.0f, 54.4f, 0.0f, 0.2f, 0.6f, -36.8f, 29.5f, 52.4f, -0.1f, -0.1f },
		{ -7.3f, 43.5f, -32.8f, 49.2f, 0.0f, 0.2f, -9.0f, -57.9f, 30.0f, 49.1f, -0.1f, -0.1f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
	{	// blindfold
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
		{ -3.8f, 29.2f, -41.0f, 85.4f, 0.8f, 1.1f, -9.8f, -25.6f, 40.3f, 80.6f, -0.5f, -0.6f },
		{ 25.6f, -9.1f, -39.2f, 117.1f, -0.4f, 0.0f, 14.9f, 6.1f, 48.0f, 111.2f, 0.4f, 0.3f },
		{ 48.9f, -66.5f, -96.3f, 116.8f, -0.4f, 0.0f, 28.4f, 49.8f, 102.3f, 114.9f, 0.3f, 0.2f },
		{ 54.6f, -34.9f, -68.5f, 86.6f, 1.1f, 1.4f, 34.3f, 31.4f, 82.7f, 83.1f, -0.7f, -0.8f },
		{ 55.4f, 9.3f, -34.1f, 65.2f, 0.0f, 0.3f, 40.3f, 4.9f, 61.6f, 59.4f, -0.1f, -0.2f },
		{ 23.1f, 24.7f, -25.5f, 70.5f, 0.1f, 0.3f, 19.4f, -13.0f, 40.1f, 51.5f, -0.1f, -0.1f },
		{ -10.1f, 52.6f, -35.6f, 67.2f, 0.0f, 0.3f, 2.9f, -30.7f, 30.6f, 45.0f, 0.0f, -0.1f },
		{ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
	},
};

/*
===============================================================================

THE OUTFITS

===============================================================================
*/

// a look that can be: the hood and the mask with what they go with
static qboolean OF_Possible( const ofOutfit_t *o, int bits ) {
	const int hood = ofLinks[o->hoodWith].bit, mask = ofLinks[o->maskWith].bit;

	return (qboolean)( !( ( bits & OF_HOOD ) && ( bits & hood ) != hood ) && !( ( bits & OF_MASK ) && ( bits & mask ) != mask ) );
}

// a look's name, the cloak and the mask called what they are
static const char *OF_LookName( const ofOutfit_t *o, int bits ) {
	const char *body;

	switch ( bits & ( OF_HOOD | OF_CLOAK ) ) {
	case OF_HOOD:				body = "Hood up"; break;
	case OF_CLOAK:				body = va( "%c%s on", toupper( ofCloaks[o->cloak].noun[0] ), ofCloaks[o->cloak].noun + 1 ); break;
	case OF_HOOD | OF_CLOAK:	body = o->hoodWith ? "Hood up" : va( "%c%s on, hood up", toupper( ofCloaks[o->cloak].noun[0] ), ofCloaks[o->cloak].noun + 1 ); break;
	default:					body = "Base"; break;
	}
	return ( bits & OF_MASK ) ? va( "%s + %s", body, ofMasks[o->mask].noun ) : body;
}

// a player model's name as the model cvar has it, and nothing that would leave models/players
static qboolean OF_GoodModel( const char *model ) {
	int slashes = 0;

	if ( !model[0] || strlen( model ) >= MAX_QPATH || strstr( model, ".." ) )
		return qfalse;
	for ( const char *p = model; *p; p++ ) {
		const unsigned char c = (unsigned char)*p;

		if ( c == '/' )
			slashes++;
		else if ( !( ( c >= 'a' && c <= 'z' ) || ( c >= 'A' && c <= 'Z' ) || ( c >= '0' && c <= '9' ) || strchr( " _-+.|()[]'!&", c ) ) )
			return qfalse;
	}
	return (qboolean)( slashes <= 1 && model[0] != '/' );
}

// "kyle" and "kyle/default" are the same
static qboolean OF_SameModel( const char *a, const char *b ) {
	char full[2][MAX_QPATH + 16];

	Com_sprintf( full[0], sizeof( full[0] ), "%s%s", a, strchr( a, '/' ) ? "" : "/default" );
	Com_sprintf( full[1], sizeof( full[1] ), "%s%s", b, strchr( b, '/' ) ? "" : "/default" );
	return (qboolean)!Q_stricmp( full[0], full[1] );
}

// the skin's path, as cgame loads it; qfalse when it isn't here
static qboolean OF_SkinPath( const char *model, char *glm, char *skin, int size ) {
	char name[MAX_QPATH], *slash;
	const char *part = "default";

	Q_strncpyz( name, model, sizeof( name ) );
	slash = strchr( name, '/' );
	if ( slash ) {
		*slash = '\0';
		if ( slash[1] )
			part = slash + 1;
	}
	Com_sprintf( glm, size, "models/players/%s/model.glm", name );
	if ( FS_ReadFile( glm, NULL ) <= 0 )
		return qfalse;
	if ( strchr( part, '|' ) ) {
		Com_sprintf( skin, size, "models/players/%s/|%s", name, part );
		return qtrue;
	}
	Com_sprintf( skin, size, "models/players/%s/model_%s.skin", name, part );
	return (qboolean)( FS_ReadFile( skin, NULL ) > 0 );
}

// whether a skin shows a surface: a line "surface,shader", the shader not *off or such
static qboolean OF_Shown( const char *text, const char *name ) {
	const int len = (int)strlen( name );

	for ( const char *line = text; line && *line; line = strchr( line, '\n' ) ? strchr( line, '\n' ) + 1 : NULL ) {
		const char *p = line;

		while ( *p == ' ' || *p == '\t' )
			p++;
		if ( Q_stricmpn( p, name, len ) )
			continue;
		for ( p += len; *p == ' ' || *p == '\t'; p++ ) {
		}
		if ( *p != ',' )
			continue;
		for ( p++; *p == ' ' || *p == '\t'; p++ ) {
		}
		return (qboolean)( (unsigned char)*p > ' ' && Q_stricmpn( p, "*off", 4 ) && Q_stricmpn( p, "nodraw", 6 ) && Q_stricmpn( p, "*nodraw", 7 ) );
	}
	return qfalse;
}

// a skin's text, a head|torso|lower one's three together
static void OF_SkinText( const char *model, char *out, int size ) {
	char name[MAX_QPATH], parts[MAX_QPATH], *part;
	char *slash;

	out[0] = '\0';
	Q_strncpyz( name, model, sizeof( name ) );
	slash = strchr( name, '/' );
	if ( slash )
		*slash = '\0';
	Q_strncpyz( parts, slash && slash[1] ? slash + 1 : "default", sizeof( parts ) );
	for ( part = parts; part; ) {
		char *bar = strchr( part, '|' ), *buf;

		if ( bar )
			*bar = '\0';
		if ( FS_ReadFile( va( strchr( slash ? model : "", '|' ) ? "models/players/%s/%s.skin" : "models/players/%s/model_%s.skin", name, part ), (void **)&buf ) > 0 && buf ) {
			Q_strcat( out, size, buf );
			Q_strcat( out, size, "\n" );
			FS_FreeFile( buf );
		}
		part = bar ? bar + 1 : NULL;
	}
}

static qboolean OF_Named( const char *name, const char *const *words, int num ) {
	for ( int i = 0; i < num; i++ ) {
		if ( Q_stristr( name, words[i] ) )
			return qtrue;
	}
	return qfalse;
}

// a surface that goes with a gesture, by its name: those of a skin that differ are more than it (the
// body under a robe, the hair a hood hides)
static qboolean OF_IsPiece( int gesture, const char *name ) {
	static const char *const robes[] = { "robe", "cloak", "cape", "hood", "mantle", "parka", "cowl", "capuch", "poncho", "shawl", "coat" };
	static const char *const hoods[] = { "hood", "capuch", "cowl", "head_robe", "head_cloak", "head_cape" };
	static const char *const noHoods[] = { "nohood", "down", "neck", "face" };
	static const char *const masks[] = { "mask", "helm", "respir", "visor", "goggle", "scarf", "blindfold", "headband", "bandana" };
	static const char *const bare[] = { "hair", "nomask", "nohelm" };

	if ( OF_Named( name, bare, ARRAY_LEN( bare ) ) )
		return qfalse;
	if ( gesture == OG_HOOD )
		return (qboolean)( OF_Named( name, hoods, ARRAY_LEN( hoods ) ) && !OF_Named( name, noHoods, ARRAY_LEN( noHoods ) ) );
	if ( gesture == OG_CLOAK || gesture == OG_CLOAK_NECK || gesture == OG_CLOAK_SHOULDERS || gesture == OG_ROBE )
		return OF_Named( name, robes, ARRAY_LEN( robes ) );
	return OF_Named( name, masks, ARRAY_LEN( masks ) );
}

// loaded before it's worn, its textures in the background, so the change doesn't stall or show grey
static void OF_Preload( const char *model ) {
	char glm[MAX_QPATH * 2], skin[MAX_QPATH * 2];

	if ( !OF_SkinPath( model, glm, skin, sizeof( glm ) ) || strlen( glm ) >= MAX_QPATH || strlen( skin ) >= MAX_QPATH )
		return;
	re->RegisterModel( glm );
	re->RegisterSkin( skin );
}

static void OF_Save( void ) {
	const fileHandle_t f = FS_FOpenFileWrite( OF_FILE );

	if ( !f ) {
		Com_Printf( S_COLOR_YELLOW "Couldn't write " OF_FILE "\n" );
		return;
	}
	FS_Printf( f, "// Outfits (/outfits): a character's looks, each the id of a preset. Its number: 1 the hood up, 2 the cloak on, 4 the mask on, added up\n" );
	for ( int i = 0; i < ofNum; i++ ) {
		FS_Printf( f, "outfit\n{\n\tcharacter \"%i\"\n\tcloak \"%s\"\n\tmask \"%s\"\n\thoodwith \"%s\"\n\tmaskwith \"%s\"\n", ofOutfits[i].character,
			ofCloaks[ofOutfits[i].cloak].word, ofMasks[ofOutfits[i].mask].word, ofLinks[ofOutfits[i].hoodWith].word, ofLinks[ofOutfits[i].maskWith].word );
		for ( int k = 0; k < OF_LOOKS; k++ ) {
			if ( ofOutfits[i].looks[k][0] )
				FS_Printf( f, "\tlook%i \"%s\"\n", k, ofOutfits[i].looks[k] );
		}
		FS_Printf( f, "}\n" );
	}
	FS_FCloseFile( f );
}

// the hood made part of the cloak: hooded presets put down as a hood without it are its hood up
static void OF_LinkHood( ofOutfit_t *o ) {
	o->hoodWith = 1;
	for ( int mask = 0; mask <= OF_MASK; mask += OF_MASK ) {
		char *alone = o->looks[mask | OF_HOOD], *both = o->looks[mask | OF_HOOD | OF_CLOAK];

		if ( alone[0] && !both[0] ) {
			Q_strncpyz( both, alone, sizeof( o->looks[0] ) );
			alone[0] = '\0';
		}
	}
}

static void OF_Load( void ) {
	char *buf;
	const char *p;

	if ( ofLoaded )
		return;
	ofLoaded = qtrue;
	ofNum = 0;
	if ( FS_ReadFile( OF_FILE, (void **)&buf ) <= 0 || !buf )
		return;
	p = buf;
	COM_BeginParseSession( OF_FILE );
	while ( ofNum < OF_MAX ) {
		const char *token = COM_ParseExt( &p, qtrue );
		ofOutfit_t *o = &ofOutfits[ofNum];

		if ( !token[0] )
			break;
		if ( Q_stricmp( token, "outfit" ) )
			continue;
		if ( strcmp( COM_ParseExt( &p, qtrue ), "{" ) )
			break;
		memset( o, 0, sizeof( *o ) );
		o->hoodWith = -1;
		for ( ;; ) {
			char key[32];

			token = COM_ParseExt( &p, qtrue );
			if ( !token[0] || !strcmp( token, "}" ) )
				break;
			Q_strncpyz( key, token, sizeof( key ) );
			token = COM_ParseExt( &p, qfalse );
			if ( !Q_stricmp( key, "character" ) )
				o->character = atoi( token );
			for ( int k = 0; k < (int)ARRAY_LEN( ofCloaks ); k++ ) {
				if ( !Q_stricmp( key, "cloak" ) && !Q_stricmp( token, ofCloaks[k].word ) )
					o->cloak = k;
			}
			for ( int k = 0; k < (int)ARRAY_LEN( ofMasks ); k++ ) {
				if ( !Q_stricmp( key, "mask" ) && !Q_stricmp( token, ofMasks[k].word ) )
					o->mask = k;
			}
			for ( int k = 0; k < (int)ARRAY_LEN( ofLinks ); k++ ) {
				if ( !Q_stricmp( key, "hoodwith" ) && !Q_stricmp( token, ofLinks[k].word ) && ofLinks[k].bit != OF_HOOD )
					o->hoodWith = k;
				if ( !Q_stricmp( key, "maskwith" ) && !Q_stricmp( token, ofLinks[k].word ) )
					o->maskWith = k;
			}
			if ( !Q_stricmpn( key, "look", 4 ) && key[4] >= '0' && key[4] < '0' + OF_LOOKS && !key[5] )
				Q_strncpyz( o->looks[key[4] - '0'], token, sizeof( o->looks[0] ) );
		}
		// from before links: on its own if that's how it was used, a hood with no cloak and none with it
		if ( o->hoodWith < 0 ) {
			o->hoodWith = 0;
			if ( o->looks[OF_CLOAK][0] || !o->looks[OF_HOOD][0] )
				OF_LinkHood( o );
		}
		ofNum++;
	}
	FS_FreeFile( buf );
}

int CL_Outfit_Count( void ) {
	OF_Load();
	return ofNum;
}

// one of the character played's; all of them while none is
qboolean CL_Outfit_Mine( int i ) {
	const int active = CL_Characters_ActiveId();

	return (qboolean)( i >= 0 && i < ofNum && ( !active || ofOutfits[i].character == active ) );
}

const char *CL_Outfit_LookName( int i, int look ) {
	return i >= 0 && i < ofNum ? OF_LookName( &ofOutfits[i], look ) : "";
}

qboolean CL_Outfit_Possible( int i, int look ) {
	return (qboolean)( i >= 0 && i < ofNum && OF_Possible( &ofOutfits[i], look ) );
}

// how a look is come to, under its name
const char *CL_Outfit_LookHow( int i, int look ) {
	const ofOutfit_t *o = &ofOutfits[i];
	const char *cloak, *mask;

	if ( i < 0 || i >= ofNum )
		return "";
	cloak = ofCloaks[o->cloak].command;
	mask = ofMasks[o->mask].command;
	if ( look & OF_MASK )
		return va( "the same, with %s", mask );
	switch ( look ) {
	case OF_HOOD:				return va( "/hood, no %s", ofCloaks[o->cloak].noun );
	case OF_CLOAK:				return va( "%s, hood down", cloak );
	case OF_HOOD | OF_CLOAK:	return o->hoodWith ? va( "%s, then /hood", cloak ) : va( "%s and /hood", cloak );
	default:					return va( "no %s, hood down", ofCloaks[o->cloak].noun );
	}
}

// what the commands do with it, in a line
const char *CL_Outfit_Help( int i ) {
	const ofOutfit_t *o = &ofOutfits[i];
	const char *noun, *hood;

	if ( i < 0 || i >= ofNum )
		return "";
	noun = ofCloaks[o->cloak].noun;
	hood = o->hoodWith ? va( "/hood raises and lowers its hood, the %s stays on. %s again takes off both", noun, ofCloaks[o->cloak].command )
		: va( "/hood raises and lowers the hood, with the %s or without", noun );
	return va( "%s puts the %s on. %s. %s: the %s", ofCloaks[o->cloak].command, noun, hood, ofMasks[o->mask].command, ofMasks[o->mask].noun );
}

// a look's preset, "" not set or deleted since
const char *CL_Outfit_Look( int i, int look ) {
	if ( i < 0 || i >= ofNum || look < 0 || look >= OF_LOOKS || CL_Presets_Find( ofOutfits[i].looks[look] ) < 0 )
		return "";
	return ofOutfits[i].looks[look];
}

static qboolean OF_WearsLook( int i, int look, qboolean skinOnly ) {
	const char *preset;

	if ( !CL_Outfit_Mine( i ) || !OF_Possible( &ofOutfits[i], look ) )
		return qfalse;
	preset = CL_Outfit_Look( i, look );
	return skinOnly ? (qboolean)( preset[0] && OF_SameModel( Cvar_VariableString( "model" ), CL_Presets_Model( preset ) ) ) : CL_Presets_Wears( preset );
}

// the character played's outfit, and the look of it, worn now: the whole preset, else its skin, with
// sabers or colours changed by hand
static qboolean OF_Find( int *outfit, int *bits ) {
	CL_Outfit_Count();
	CL_Presets_Count();
	for ( int pass = 0; pass < 2; pass++ ) {
		// put on last, still worn: it, should another look be the same
		if ( OF_WearsLook( ofLastOutfit, ofLastBits, (qboolean)pass ) ) {
			*outfit = ofLastOutfit;
			*bits = ofLastBits;
			return qtrue;
		}
		for ( int i = 0; i < ofNum; i++ ) {
			for ( int k = 0; k < OF_LOOKS; k++ ) {
				if ( OF_WearsLook( i, k, (qboolean)pass ) ) {
					*outfit = i;
					*bits = k;
					return qtrue;
				}
			}
		}
	}
	return qfalse;
}

// the look worn of it, -1 none
int CL_Outfit_WornLook( int i ) {
	int outfit, bits;

	return OF_Find( &outfit, &bits ) && outfit == i ? bits : -1;
}

// the outfit of the character played a preset is linked in, and its look there; qfalse none
qboolean CL_Outfit_Linked( const char *preset, int *outfit, int *look ) {
	CL_Outfit_Count();
	for ( int i = 0; preset[0] && i < ofNum; i++ ) {
		for ( int k = 0; k < OF_LOOKS && CL_Outfit_Mine( i ); k++ ) {
			if ( OF_Possible( &ofOutfits[i], k ) && !strcmp( ofOutfits[i].looks[k], preset ) ) {
				*outfit = i;
				*look = k;
				return qtrue;
			}
		}
	}
	return qfalse;
}

// where a preset is linked first, whoever's it is
static qboolean OF_FirstLink( const char *preset, int *outfit, int *look ) {
	CL_Outfit_Count();
	for ( int i = 0; preset[0] && i < ofNum; i++ ) {
		for ( int k = 0; k < OF_LOOKS; k++ ) {
			if ( OF_Possible( &ofOutfits[i], k ) && !strcmp( ofOutfits[i].looks[k], preset ) ) {
				*outfit = i;
				*look = k;
				return qtrue;
			}
		}
	}
	return qfalse;
}

// linked presets share a card, their base's (the first look there is without one). A base in two outfits
// has both's: each step goes to an earlier look or an earlier outfit, so it ends
const char *CL_Outfit_Card( const char *preset ) {
	int outfit, look;

	while ( OF_FirstLink( preset, &outfit, &look ) ) {
		int k = 0;

		while ( k < look && !( OF_Possible( &ofOutfits[outfit], k ) && CL_Outfit_Look( outfit, k )[0] ) )
			k++;
		if ( k == look )
			break;
		preset = ofOutfits[outfit].looks[k];
	}
	return preset;
}

int CL_Outfit_CardLooks( const char *card, const char **ids, const char **names, int max ) {
	int num = 0, outfit, look;

	CL_Outfit_Count();
	for ( int i = 0; i < ofNum; i++ ) {
		for ( int k = 0; k < OF_LOOKS && num < max; k++ ) {
			const char *id = CL_Outfit_Look( i, k );

			if ( !OF_FirstLink( id, &outfit, &look ) || outfit != i || look != k || strcmp( CL_Outfit_Card( id ), card ) )
				continue;
			ids[num] = id;
			names[num++] = OF_LookName( &ofOutfits[i], k );
		}
	}
	return num;
}

void CL_Outfit_SetLook( int i, int look, const char *preset ) {
	if ( i < 0 || i >= ofNum || look < 0 || look >= OF_LOOKS )
		return;
	Q_strncpyz( ofOutfits[i].looks[look], preset, sizeof( ofOutfits[i].looks[look] ) );
	OF_Save();
}

// a new one of the character played, nothing linked yet; its number, -1 when there are enough
int CL_Outfit_New( void ) {
	if ( CL_Outfit_Count() >= OF_MAX )
		return -1;
	memset( &ofOutfits[ofNum], 0, sizeof( ofOutfits[0] ) );
	ofOutfits[ofNum].character = CL_Characters_ActiveId();
	ofOutfits[ofNum].hoodWith = 1;
	ofNum++;
	return ofNum - 1;
}

void CL_Outfit_Delete( int i ) {
	if ( i < 0 || i >= ofNum )
		return;
	memmove( &ofOutfits[i], &ofOutfits[i + 1], ( ofNum - i - 1 ) * sizeof( ofOutfits[0] ) );
	ofNum--;
	ofLastOutfit = ofLastBits = 0;
	OF_Save();
}

// those nothing was linked in left out
void CL_Outfit_Tidy( void ) {
	for ( int i = CL_Outfit_Count() - 1; i >= 0; i-- ) {
		qboolean any = qfalse;

		for ( int k = 0; k < OF_LOOKS; k++ )
			any = (qboolean)( any || ofOutfits[i].looks[k][0] );
		if ( !any )
			CL_Outfit_Delete( i );
	}
}

// what the hood, or the mask, goes with
const char *CL_Outfit_With( int i, qboolean mask ) {
	int with;

	if ( i < 0 || i >= ofNum )
		return "";
	with = mask ? ofOutfits[i].maskWith : ofOutfits[i].hoodWith;
	return !with ? "on its own" : ofLinks[with].bit == OF_HOOD ? "with the hood" : va( mask ? "with the %s" : "part of the %s", ofCloaks[ofOutfits[i].cloak].noun );
}

void CL_Outfit_NextWith( int i, qboolean mask ) {
	if ( i < 0 || i >= ofNum )
		return;
	if ( mask )
		ofOutfits[i].maskWith = ( ofOutfits[i].maskWith + 1 ) % (int)ARRAY_LEN( ofLinks );
	else if ( ofOutfits[i].hoodWith )
		ofOutfits[i].hoodWith = 0;
	else
		OF_LinkHood( &ofOutfits[i] );
	OF_Save();
}

const char *CL_Outfit_Kind( int i, qboolean mask ) {
	if ( i < 0 || i >= ofNum )
		return "";
	return mask ? ofMasks[ofOutfits[i].mask].title : ofCloaks[ofOutfits[i].cloak].title;
}

void CL_Outfit_NextKind( int i, qboolean mask ) {
	if ( i < 0 || i >= ofNum )
		return;
	if ( mask )
		ofOutfits[i].mask = ( ofOutfits[i].mask + 1 ) % (int)ARRAY_LEN( ofMasks );
	else
		ofOutfits[i].cloak = ( ofOutfits[i].cloak + 1 ) % (int)ARRAY_LEN( ofCloaks );
	OF_Save();
}

int CL_Outfit_Worn( void ) {
	int outfit, bits;

	return OF_Find( &outfit, &bits ) ? outfit : -1;
}

/*
===============================================================================

THE GESTURE

===============================================================================
*/

// 0 to 1 through it: taking it off forwards, putting it on backwards (the hood's was made going up)
static float OF_Pose( int gesture, qboolean on, float ms ) {
	const float t = Com_Clamp( 0.0f, 1.0f, ( ms - OF_LEAD_MS ) / ofGestures[gesture].ms );

	return ( on != qfalse ) == ( gesture == OG_HOOD ) ? t : 1.0f - t;
}

// how far off the garment is (tr_garment.h), by how far the hands are; 0 or less, or 1 or more, it isn't
// on its way: worn, or off. The hood the other way about, up at 1
static float OF_Pull( int gesture, qboolean on, float pose ) {
	switch ( gesture ) {
	case OG_HOOD:				return ( pose - 0.358f ) / 0.32f;
	case OG_ROBE:				return !on ? ( pose > 0.035f ? pose : 0.0f ) : pose < 0.71f ? ( pose > 0.037f ? pose / 0.71f * 0.675f : 0.0f ) : 1.0f;
	case OG_CLOAK:				return ( pose - 0.36f ) / 0.56f;
	case OG_CLOAK_NECK:
	case OG_CLOAK_SHOULDERS:	return ( pose - 0.29f ) / 0.66f;
	case OG_SCARF:
	case OG_BLINDFOLD:			return ( pose - 0.355f ) / 0.505f;
	default:					return ( pose - 0.36f ) / 0.41f;
	}
}

// where the skin changes with a garment to move: as it starts to come off, so it's the body under it that
// shows; a hood's once it's over the head, which often is another in the hooded skin
static float OF_ClothSwap( int gesture ) {
	return gesture == OG_HOOD ? 0.55f : gesture == OG_ROBE ? 0.036f : gesture == OG_CLOAK_NECK || gesture == OG_CLOAK_SHOULDERS ? 0.29f
		: gesture == OG_SCARF || gesture == OG_BLINDFOLD ? 0.355f : 0.36f;
}

// when the skin changes, ms into it
static float OF_SwapMs( int client ) {
	const int gesture = ofPlay[client].gesture;
	const qboolean on = ofPlay[client].on;
	const float swap = ofCloth[client].there ? OF_ClothSwap( gesture ) : ofGestures[gesture].swap;

	return OF_LEAD_MS + ofGestures[gesture].ms * ( ( on != qfalse ) == ( gesture == OG_HOOD ) ? swap : 1.0f - swap );
}

static float OF_EndMs( int gesture ) {
	return (float)( OF_LEAD_MS + ofGestures[gesture].ms );
}

static void OF_ClothEnd( int client ) {
	CL_G2_FreeLater( &ofCloth[client].g2 );
	ofCloth[client].there = ofCloth[client].shown = qfalse;
	ofCloth[client].body = NULL;
}

// the garment of a gesture that starts, found and made
static void OF_ClothStart( int client ) {
	static char with[32768], without[32768];
	const int gesture = ofPlay[client].gesture;
	const char *look = ofPlay[client].on ? ofPlay[client].to : ofPlay[client].from, *other = ofPlay[client].on ? ofPlay[client].from : ofPlay[client].to;
	const int dir = (int)strcspn( look, "/" );
	const qboolean same = (qboolean)( dir == (int)strcspn( other, "/" ) && !Q_stricmpn( look, other, dir ) );
	char glm[MAX_QPATH * 2], skin[MAX_QPATH * 2];
	char names[256][MAX_QPATH];
	int num = 0;

	OF_ClothEnd( client );
	if ( !re->ext.GarmentPose || !OF_GoodModel( look ) || !OF_GoodModel( other ) || !OF_SkinPath( look, glm, skin, sizeof( glm ) )
		|| strlen( glm ) >= MAX_QPATH || strlen( skin ) >= MAX_QPATH )
		return;
	OF_SkinText( look, with, sizeof( with ) );
	OF_SkinText( other, without, sizeof( without ) );
	ofCloth[client].num = 0;
	for ( const char *line = with; line && *line; line = strchr( line, '\n' ) ? strchr( line, '\n' ) + 1 : NULL ) {
		char name[MAX_QPATH];
		int len;

		while ( *line == ' ' || *line == '\t' )
			line++;
		len = (int)strcspn( line, ", \t\r\n" );
		if ( len <= 0 || len >= MAX_QPATH || !Q_stricmpn( line, "tag_", 4 ) || !strchr( ", \t", line[len] ) )
			continue;
		Q_strncpyz( name, line, len + 1 );
		// on another model the names it shares with this one's say nothing
		if ( OF_Shown( with, name ) && !( same && OF_Shown( without, name ) ) && OF_IsPiece( gesture, name ) && ofCloth[client].num < OF_PIECES )
			Q_strncpyz( ofCloth[client].names[ofCloth[client].num++], name, MAX_QPATH );
		else if ( num < (int)ARRAY_LEN( names ) )
			Q_strncpyz( names[num++], name, MAX_QPATH );
		else
			return;
	}
	ofCloth[client].numLow = 0;
	for ( const char *line = without; gesture == OG_HOOD && line && *line; line = strchr( line, '\n' ) ? strchr( line, '\n' ) + 1 : NULL ) {
		char name[MAX_QPATH];
		int len;

		while ( *line == ' ' || *line == '\t' )
			line++;
		len = (int)strcspn( line, ", \t\r\n" );
		if ( len <= 0 || len >= MAX_QPATH || ofCloth[client].numLow >= (int)ARRAY_LEN( ofCloth[0].low ) )
			continue;
		Q_strncpyz( name, line, len + 1 );
		if ( Q_stristr( name, "hood" ) && !Q_stristr( name, "nohood" ) && !Q_stristr( name, "hair" ) && OF_Shown( without, name ) && !OF_Shown( with, name ) )
			Q_strncpyz( ofCloth[client].low[ofCloth[client].numLow++], name, MAX_QPATH );
	}
	Com_DPrintf( "Outfit: %i's gesture %i moves %i surfaces of %s (%s)\n", client, gesture, ofCloth[client].num, look, other );
	if ( !ofCloth[client].num )
		return;
	ofCloth[client].skin = re->RegisterSkin( skin );
	if ( re->G2API_InitGhoul2Model( &ofCloth[client].g2, glm, 0, ofCloth[client].skin, 0, 0, 0 ) < 0 || !ofCloth[client].g2 ) {
		OF_ClothEnd( client );
		return;
	}
	for ( int i = 0; i < num; i++ )
		re->G2API_SetSurfaceOnOff( *ofCloth[client].g2, names[i], G2SURFACEFLAG_OFF );
	ofCloth[client].there = qtrue;
}

// this frame's: stood as the body is, over it as the server has it. The change comes a little before or
// after the hands are there: what's drawn is where they have it all the same
static void OF_ClothFrame( int client, CGhoul2Info_v &g2 ) {
	const int gesture = ofPlay[client].gesture;
	const qboolean on = ofPlay[client].on, hood = (qboolean)( gesture == OG_HOOD );
	const char *model = CL_PlayerInfo( client, "model" );
	const qboolean with = OF_SameModel( model, on ? ofPlay[client].to : ofPlay[client].from );
	const qboolean without = (qboolean)( !with && OF_SameModel( model, on ? ofPlay[client].from : ofPlay[client].to ) );
	qboolean worn, off;

	ofCloth[client].shown = qfalse;
	if ( !ofCloth[client].there || ( !with && !without ) )
		return;
	ofCloth[client].pull = OF_Pull( gesture, on, OF_Pose( gesture, on, ofPlay[client].ms ) );
	worn = (qboolean)( hood ? ofCloth[client].pull >= 1.0f : ofCloth[client].pull <= 0.0f );
	off = (qboolean)( hood ? ofCloth[client].pull <= 0.0f : ofCloth[client].pull >= 1.0f );
	// the body's own does
	if ( ( worn && with ) || ( off && without ) )
		return;
	if ( !re->ext.GarmentPose( *ofCloth[client].g2, g2 ) )
		return;
	for ( int i = 0; i < ofCloth[client].num && with; i++ )
		re->G2API_SetSurfaceOnOff( g2, ofCloth[client].names[i], G2SURFACEFLAG_OFF );
	for ( int i = 0; i < ofCloth[client].numLow && without; i++ )
		re->G2API_SetSurfaceOnOff( g2, ofCloth[client].low[i], G2SURFACEFLAG_OFF );
	if ( off )
		return;
	if ( worn )
		ofCloth[client].pull = -1.0f;		// at rest
	ofCloth[client].body = &g2;
	ofCloth[client].shown = qtrue;
}

// a body just given to the renderer: its garment on its way, over it
void CL_Outfit_Entity( const refEntity_t *ent ) {
	for ( int c = 0; c < MAX_CLIENTS && ent && ent->reType == RT_MODEL && ent->ghoul2; c++ ) {
		refEntity_t cloth;

		if ( !ofPlay[c].active || !ofCloth[c].shown || ofCloth[c].body != ent->ghoul2 || !ofCloth[c].g2 )
			continue;
		cloth = *ent;
		cloth.ghoul2 = ofCloth[c].g2;
		cloth.customSkin = ofCloth[c].skin;
		memset( &cloth.data, 0, sizeof( cloth.data ) );
		cloth.data.garment.tag = GARMENT_TAG;
		cloth.data.garment.motion = ofCloth[c].pull >= 0.0f ? ofPlay[c].gesture + 1 : GARMENT_NONE;
		cloth.data.garment.on = ofPlay[c].on;
		cloth.data.garment.pull = ofCloth[c].pull;
		re->AddRefEntityToScene( &cloth );
	}
}

static qboolean OF_Start( int client, int gesture, qboolean on, const char *to ) {
	if ( !CL_AnimManager_GestureStart( client ) )
		return qfalse;
	memset( &ofPlay[client], 0, sizeof( ofPlay[client] ) );
	ofPlay[client].active = qtrue;
	ofPlay[client].gesture = gesture;
	ofPlay[client].on = on;
	Q_strncpyz( ofPlay[client].from, CL_PlayerInfo( client, "model" ), sizeof( ofPlay[client].from ) );
	Q_strncpyz( ofPlay[client].to, to, sizeof( ofPlay[client].to ) );
	OF_Preload( to );
	OF_ClothStart( client );
	return qtrue;
}

// the arms of the body's copy, as the gesture has them now (from cl_animmanager.cpp)
void CL_Outfit_PoseBody( int client, CGhoul2Info_v &g2, int standFrame ) {
	static const char *bones[OF_ARM_BONES] = { "lhumerus", "lradius", "rhumerus", "rradius" };
	const int now = re->G2API_GetTime( 0 );
	float pose, left;
	int key;

	if ( client < 0 || client >= MAX_CLIENTS || !ofPlay[client].active )
		return;
	// the poses are turns from standing: the torso eased into that, and back out as it ends
	left = Q_min( ofPlay[client].ms, OF_EndMs( ofPlay[client].gesture ) - ofPlay[client].ms );
	if ( standFrame >= 0 && left > 0.0f )
		re->G2API_SetBoneAnim( g2, 0, "lower_lumbar", standFrame, standFrame + 1, BONE_ANIM_OVERRIDE_FREEZE | BONE_ANIM_BLEND, 0.001f,
			now - (int)Q_min( left, (float)OF_BLEND_MS ), (float)standFrame, OF_BLEND_MS );
	// empty hands: the hilts held, models 1 and 2, left out (of the copy only)
	for ( int i = 2; i >= 1; i-- ) {
		CGhoul2Info_v *body = &g2;

		if ( re->G2API_HasGhoul2ModelOnIndex( &body, i ) )
			re->G2API_RemoveGhoul2Model( &body, i );
	}
	pose = OF_Pose( ofPlay[client].gesture, ofPlay[client].on, ofPlay[client].ms ) * ( OF_KEYS - 1 );
	key = Com_Clampi( 0, OF_KEYS - 2, (int)pose );
	pose -= key;
	for ( int i = 0; i < OF_ARM_BONES; i++ ) {
		const float ( *k )[OF_ARM_BONES * 3] = ofPoses[ofPlay[client].gesture];
		vec3_t angles;

		// through the keys in one smooth curve (Catmull-Rom)
		for ( int a = 0; a < 3; a++ ) {
			const int c = i * 3 + a;
			const float p0 = k[Q_max( key - 1, 0 )][c], p1 = k[key][c], p2 = k[key + 1][c], p3 = k[Q_min( key + 2, OF_KEYS - 1 )][c];

			angles[a] = p1 + 0.5f * pose * ( ( p2 - p0 ) + pose * ( ( 2 * p0 - 5 * p1 + 4 * p2 - p3 ) + pose * ( 3 * ( p1 - p2 ) + p3 - p0 ) ) );
		}
		re->G2API_SetBoneAngles( g2, 0, bones[i], angles, BONE_ANGLES_POSTMULT, POSITIVE_X, NEGATIVE_Y, NEGATIVE_Z, NULL, 0, now );
	}
	OF_ClothFrame( client, g2 );
}

// yours: the preset put on, once
static void OF_Ask( int client ) {
	if ( ofPlay[client].asked )
		return;
	ofPlay[client].asked = qtrue;
	CL_Presets_Wear( ofPlay[client].preset, ofPlay[client].before );
	ofSent.tries = 2;
	ofSent.time = cls.realtime + OF_AGAIN_MS;
	Q_strncpyz( ofSent.from, ofPlay[client].from, sizeof( ofSent.from ) );
	Q_strncpyz( ofSent.to, ofPlay[client].to, sizeof( ofSent.to ) );
}

static void OF_DeferOff( void ) {
	ofDeferTime = cls.realtime;
	if ( ofDefer[0] || !Cvar_VariableIntegerValue( "cg_deferPlayers" ) )
		return;
	Q_strncpyz( ofDefer, Cvar_VariableString( "cg_deferPlayers" ), sizeof( ofDefer ) );
	Cvar_Set( "cg_deferPlayers", "0" );
}

static void OF_DeferBack( void ) {
	if ( ofDefer[0] )
		Cvar_Set( "cg_deferPlayers", ofDefer );
	ofDefer[0] = '\0';
}

static void OF_End( int client ) {
	if ( client == clc.clientNum )
		OF_Ask( client );
	ofPlay[client].active = qfalse;
	OF_ClothEnd( client );
	CL_AnimManager_GestureStop( client );
}

// the server still has you as you were, and nothing else was put on since: told again
static void OF_SendAgain( void ) {
	const char *model;

	if ( !ofSent.tries || cls.realtime < ofSent.time )
		return;
	model = CL_PlayerInfo( clc.clientNum, "model" );
	if ( OF_SameModel( ofSent.from, ofSent.to ) || !OF_SameModel( model, ofSent.from ) || !OF_SameModel( Cvar_VariableString( "model" ), ofSent.to ) ) {
		ofSent.tries = 0;
		return;
	}
	Com_DPrintf( "Outfit: the server didn't take the change, sent again\n" );
	ofSent.tries--;
	ofSent.time = cls.realtime + OF_AGAIN_MS;
	cvar_modifiedFlags |= CVAR_USERINFO;
}

static void OF_Toggle( int bit );

void CL_Outfit_Frame( void ) {
	const float dt = Com_Clamp( 0.0f, 200.0f, (float)cls.realFrametime );

	if ( cls.state != CA_ACTIVE )
		return;
	OF_SendAgain();
	for ( int c = 0; c < MAX_CLIENTS; c++ ) {
		const char *model;
		float swap;

		if ( !ofPlay[c].active )
			continue;
		if ( c != clc.clientNum )
			ofDeferTime = cls.realtime;
		if ( !CL_AnimManager_GesturePlaying( c ) ) {
			OF_End( c );		// an emote took its place
			continue;
		}
		swap = OF_SwapMs( c );
		if ( c == clc.clientNum ) {
			// walked off or killed: over, the skin changed all the same
			if ( cl.snap.ps.stats[STAT_HEALTH] <= 0 || VectorLength( cl.snap.ps.velocity ) > OF_STILL * 3 ) {
				OF_End( c );
				continue;
			}
			if ( ofPlay[c].ms >= swap - Com_Clamp( 0.0f, swap, (float)( cl.snap.ping + ( ofCloth[c].there ? OF_ASK_MS : 0 ) ) ) )
				OF_Ask( c );
		}
		model = CL_PlayerInfo( c, "model" );
		if ( !model[0] ) {
			OF_End( c );
			continue;
		}
		// there, and the new skin isn't yet: they wait
		if ( ofPlay[c].ms <= swap && ofPlay[c].ms + dt > swap && ofPlay[c].waited < OF_WAIT_MS
			&& !OF_SameModel( model, ofPlay[c].to ) && !Q_stricmp( model, ofPlay[c].from ) ) {
			ofPlay[c].ms = swap;
			ofPlay[c].waited += dt;
			continue;
		}
		if ( ofPlay[c].ms <= swap && ofPlay[c].ms + dt > swap )
			Com_DPrintf( "Outfit: %i's skin %s after waiting %.0f ms\n", c, OF_SameModel( model, ofPlay[c].to ) ? "there" : "not there", ofPlay[c].waited );
		ofPlay[c].ms += dt;
		if ( ofPlay[c].ms >= OF_EndMs( ofPlay[c].gesture ) )
			OF_End( c );
	}
	if ( cls.realtime - ofDeferTime > OF_DEFER_MS )
		OF_DeferBack();
	if ( ofNext && !ofPlay[clc.clientNum].active )
		OF_Toggle( ofNext );
}

// cmd:outfit/<client>/<gesture>/<on>: <model/skin>
void CL_Outfit_Hook( char **argv, int argc, const char *message ) {
	int c, gesture;

	if ( argc < 3 || !message || CL_Presence_Replaying() || cls.state != CA_ACTIVE )
		return;
	c = atoi( argv[0] );
	gesture = atoi( argv[1] );
	while ( *message == ' ' )
		message++;
	if ( c < 0 || c >= MAX_CLIENTS || c == clc.clientNum || gesture < 0 || gesture >= OG_NUM || ofPlay[c].active || !OF_GoodModel( message ) )
		return;
	if ( OF_Start( c, gesture, (qboolean)( atoi( argv[2] ) != 0 ), message ) )
		OF_DeferOff();
}

/*
===============================================================================

THE COMMANDS

===============================================================================
*/

// why not now, NULL when you can
static const char *OF_CantNow( void ) {
	const playerState_t *ps = &cl.snap.ps;

	if ( ps->pm_type == PM_SPECTATOR || ( ps->pm_flags & PMF_FOLLOW ) || ps->clientNum != clc.clientNum )
		return "Join the game first";
	if ( ps->stats[STAT_HEALTH] <= 0 || ps->pm_type == PM_DEAD )
		return "Not while you're dead";
	if ( ps->m_iVehicleNum )
		return "Not in a vehicle";
	if ( ps->groundEntityNum == ENTITYNUM_NONE || VectorLength( ps->velocity ) > OF_STILL )
		return "Stand still first";
	if ( ps->weapon == WP_SABER ? ps->saberHolstered < 2 : ps->weapon > WP_SABER )
		return "Put your weapon away first";
	return NULL;
}

static void OF_Toggle( int bit ) {
	const char *why, *to, *preset, *before;
	char glm[MAX_QPATH * 2], skin[MAX_QPATH * 2];
	int outfit, bits, want, gesture;
	const ofOutfit_t *o;
	qboolean on;

	if ( cls.state != CA_ACTIVE ) {
		Com_Printf( "Join a server first\n" );
		return;
	}
	if ( ofPlay[clc.clientNum].active ) {
		ofNext = bit;
		return;
	}
	ofNext = 0;
	if ( !OF_Find( &outfit, &bits ) ) {
		Com_Printf( S_COLOR_YELLOW "What you wear isn't linked to anything yet. Link the presets to change between in /outfits\n" );
		CL_Presets_OpenOutfits( qtrue );
		return;
	}
	o = &ofOutfits[outfit];
	want = bits ^ bit;
	on = (qboolean)( ( want & bit ) != 0 );
	if ( on && !OF_Possible( o, want ) ) {
		const int need = ofLinks[bit == OF_HOOD ? o->hoodWith : o->maskWith].bit;

		if ( need == OF_CLOAK )
			Com_Printf( S_COLOR_YELLOW "The %s goes with the %s: put it on first, with %s\n", bit == OF_HOOD ? "hood" : ofMasks[o->mask].noun,
				ofCloaks[o->cloak].noun, ofCloaks[o->cloak].command );
		else
			Com_Printf( S_COLOR_YELLOW "The %s goes with the hood: put it up first, with /hood\n", ofMasks[o->mask].noun );
		return;
	}
	// what goes with it comes off with it: the hood, and then the mask with that
	if ( ( want & OF_HOOD ) && !OF_Possible( o, want & ~OF_MASK ) )
		want &= ~OF_HOOD;
	if ( !OF_Possible( o, want ) )
		want &= ~OF_MASK;
	// the cloak on or off under a hood on its own that's up, and there's no preset of that: the hood goes down
	if ( bit == OF_CLOAK && ( want & OF_HOOD ) && !CL_Outfit_Look( outfit, want )[0] && OF_Possible( o, want & ~OF_HOOD ) )
		want &= ~OF_HOOD;
	// a cloak there's only a preset of with its hood up
	if ( bit == OF_CLOAK && on && o->hoodWith && !CL_Outfit_Look( outfit, want )[0] && CL_Outfit_Look( outfit, want | OF_HOOD )[0] )
		want |= OF_HOOD;
	preset = CL_Outfit_Look( outfit, want );
	before = CL_Outfit_Look( outfit, bits );
	if ( !preset[0] ) {
		Com_Printf( S_COLOR_YELLOW "No preset is linked as \"%s\" yet. Link one in /outfits\n", OF_LookName( o, want ) );
		return;
	}
	to = CL_Presets_Model( preset );
	if ( !OF_SkinPath( to, glm, skin, sizeof( glm ) ) ) {
		Com_Printf( S_COLOR_YELLOW "The skin %s isn't here any more. Link another preset in /outfits\n", to );
		return;
	}
	if ( ( why = OF_CantNow() ) != NULL ) {
		Com_Printf( S_COLOR_YELLOW "%s\n", why );
		return;
	}
	ofLastOutfit = outfit;
	ofLastBits = want;
	gesture = bit == OF_HOOD ? OG_HOOD : bit == OF_CLOAK ? ofCloaks[ofOutfits[outfit].cloak].gesture : ofMasks[ofOutfits[outfit].mask].gesture;
	if ( !OF_Start( clc.clientNum, gesture, on, to ) ) {
		CL_Presets_Wear( preset, before );
		return;
	}
	Q_strncpyz( ofPlay[clc.clientNum].preset, preset, sizeof( ofPlay[0].preset ) );
	Q_strncpyz( ofPlay[clc.clientNum].before, before, sizeof( ofPlay[0].before ) );
	if ( CL_Presence_Session() && CL_Presence_GameLinked() )
		CL_Presence_Hook( -1, va( "cmd:outfit/%i/%i/%i: %s", clc.clientNum, gesture, on ? 1 : 0, to ) );
}

static void OF_Hood_f( void ) {
	OF_Toggle( OF_HOOD );
}

static void OF_Cloak_f( void ) {
	OF_Toggle( OF_CLOAK );
}

static void OF_Mask_f( void ) {
	OF_Toggle( OF_MASK );
}

static void OF_Outfits_f( void ) {
	CL_Presets_OpenOutfits( qfalse );
}

// the renderer is going away, the garments with it
void CL_Outfit_Shutdown( void ) {
	for ( int c = 0; c < MAX_CLIENTS; c++ )
		OF_ClothEnd( c );
}

void CL_Outfit_Disconnect( void ) {
	OF_DeferBack();
	if ( re )
		CL_Outfit_Shutdown();
	memset( ofPlay, 0, sizeof( ofPlay ) );
	memset( &ofSent, 0, sizeof( ofSent ) );
	ofNext = 0;
}

void CL_Outfit_Init( void ) {
	Cmd_AddCommand( "outfits", OF_Outfits_f, "Link the presets /hood, /cloak and /mask change between" );
	Cmd_AddCommand( "hood", OF_Hood_f, "Your hood up or down: the presets linked in /outfits" );
	Cmd_AddCommand( "cloak", OF_Cloak_f, "Your cloak or robe on or off: the presets linked in /outfits" );
	Cmd_AddCommand( "robe", OF_Cloak_f, "The same as /cloak" );
	Cmd_AddCommand( "mask", OF_Mask_f, "Your mask, helmet, scarf or blindfold on or off: the presets linked in /outfits" );
	Cmd_AddCommand( "helmet", OF_Mask_f, "The same as /mask" );
}
