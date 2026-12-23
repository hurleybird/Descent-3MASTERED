// Descent 3MASTERED - GPL-3.0-or-later
#pragma once
// A picture for a display that shows more than white has the colours of the
// ordinary one, each point lifted as a whole. This gives the ordinary one back;
// range: where the closing in on the brightest begins, and the brightest.
#define SHOWN_AS_ORDINARY \
	"vec3 Ordinary(vec3 shown,vec2 range) {\n" \
	"    float most = max(shown.r,max(shown.g,shown.b));\n" \
	"    if (range.y <= 1.0 || most <= range.x) return shown;\n" \
	"    return shown*((1.0-(1.0-range.x)*pow(clamp((range.y-most)/(range.y-range.x),0.0,1.0),(range.y-range.x)/(1.0-range.x)))/most);\n" \
	"}\n"
