// Descent 3MASTERED - GPL-3.0-or-later
#pragma once

// From here on a room's published geometry carries, for each corner of each
// face, the direction it is taken to face for the angle a dynamic light meets
// it at: its own face's on a flat wall or at a real corner, one shared with
// the faces around it on a rounded surface. The directions are worked out
// for the whole level at once, since rounded walls run on from room to room.
void InstallGameRoomShadingNormals();
