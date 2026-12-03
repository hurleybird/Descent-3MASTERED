// Descent 3MASTERED - GPL-3.0-or-later
#pragma once
#include "../renderer/Scene.h"
#include "room.h"

// Trial, off unless asked for (-lamp-lighting, or the detail page). A level's baked light was
// cast from its own faces: a texture carries a light colour, and a face a
// strength to multiply it by. Those faces are the level's lamps, and here
// each group of them that lies in one plane is given a light of its own, so
// that a room can be lit by its lamps rather than by what was baked from them.

// Whether the lamps are to light anything: the trial is asked for, and so
// are the shadows without which a lamp would light through its room's walls.
bool GameFixtureLightsWanted();
// Whether the level's baked light was cast from this face.
bool GameFaceEmits(const face&);
// Adds a light for each lamp near the watcher.
void AppendGameFixtureLights(d3scene::FrameData&);
