/*
* Descent 3MASTERED
* Copyright (C) 2024 SaladBadger
*
* This program is free software: you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation, either version 3 of the License, or
* (at your option) any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/
#include "gl_local.h"
#include "gameloop.h"
#include "args.h"
#include "SceneSamples.h"
#include <string>

static GLuint fbVAOName;
static GLuint fbVBOName;

static void GLFramebufferPerfGpuDrain(const char* marker_name)
{
	(void)marker_name;
}

static void GLFramebufferPerfResolveState(const char* kind, uint32_t width, uint32_t height,
	uint32_t requested_samples, uint32_t actual_samples)
{
	if (!Perf_markers_enabled)
		return;

	char marker[96];
	snprintf(marker, sizeof(marker), "State.Resolve.%s %ux%u req=%u actual=%u",
		kind, (unsigned)width, (unsigned)height,
		(unsigned)requested_samples, (unsigned)actual_samples);
	PerfMarkersRecordDuration(marker, PerfMarkersNow(), 0.0);
}

static const float framebuffer_buffer[] = { -1.0f, -1.0f, 0.0f, 0.0f,
					  3.0f, -1.0f, 2.0f, 0.0f,
					  -1.0f, 3.0f, 0.0f, 2.0f };

void GL_InitFramebufferVAO()
{
	if (fbVAOName)
		return;

	glGenVertexArrays(1, &fbVAOName);
	glGenBuffers(1, &fbVBOName);

	glBindVertexArray(fbVAOName);
	glBindBuffer(GL_ARRAY_BUFFER, fbVBOName);
	glBufferData(GL_ARRAY_BUFFER, sizeof(framebuffer_buffer), framebuffer_buffer, GL_STATIC_DRAW);

	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 4, 0);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(float) * 4, (GLvoid*)(sizeof(float) * 2));

	glBindBuffer(GL_ARRAY_BUFFER, 0);
	rend_RestoreLegacy();
	//glBindVertexArray(0);
}

void GL_DestroyFramebufferVAO()
{
	glDeleteBuffers(1, &fbVBOName);
	glDeleteVertexArrays(1, &fbVAOName);
	fbVBOName = fbVAOName = 0;
}

//Returns the framebuffer fullscreen-triangle VAO, initialising it lazily.
//Exposed so post-processing passes that draw a fullscreen triangle without
//also clearing the destination (AO apply pass) can reuse it.
GLuint GL_GetFramebufferVAO()
{
	if (!fbVAOName)
		GL_InitFramebufferVAO();
	return fbVAOName;
}

void GL_BindFramebufferTexture(GLuint texture, int unit, GLenum filter)
{
	glActiveTexture(GL_TEXTURE0 + unit);
	glBindTexture(GL_TEXTURE_2D, texture);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

void GL_UnbindFramebufferTextures()
{
	GLint old_active_texture = GL_TEXTURE0;
	GLint max_units = 1;
	glGetIntegerv(GL_ACTIVE_TEXTURE, &old_active_texture);
	glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &max_units);
	if (max_units < 1)
		max_units = 1;
	if (max_units > 32)
		max_units = 32;

	for (int unit = 0; unit < max_units; unit++)
	{
		glActiveTexture(GL_TEXTURE0 + unit);
		glBindTexture(GL_TEXTURE_2D, 0);
		if (glTexImage2DMultisample != nullptr)
			glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, 0);
	}

	glActiveTexture(old_active_texture);
	glBindRenderbuffer(GL_RENDERBUFFER, 0);
	rend_ClearBoundTextures();
}

static void GL_SetEnabledState(GLenum cap, GLboolean enabled)
{
	if (enabled)
		glEnable(cap);
	else
		glDisable(cap);
}

static void GL_RestoreFramebufferTextureState()
{
	for (int unit = 3; unit >= 1; unit--)
	{
		glActiveTexture(GL_TEXTURE0 + unit);
		glBindTexture(GL_TEXTURE_2D, 0);
	}

	glActiveTexture(GL_TEXTURE0);
	rend_ClearBoundTextures();
}

static void GL_DrawFramebufferQuadInternal(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h,
	bool clear_target)
{
	GLboolean blend_enabled = glIsEnabled(GL_BLEND);
	GLboolean depth_enabled = glIsEnabled(GL_DEPTH_TEST);
	GLboolean cull_enabled = glIsEnabled(GL_CULL_FACE);
	GLboolean scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
	GLboolean color_mask[4];
	GLboolean depth_mask;
	glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);
	glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);

	glDisable(GL_BLEND);
	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE);
	glDisable(GL_SCISSOR_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDepthMask(GL_TRUE);

	glBindVertexArray(fbVAOName);
	GLint oldviewport[4];
	glGetIntegerv(GL_VIEWPORT, oldviewport);
	glViewport(x, y, w, h);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

	if (clear_target)
	{
		glClearColor(0.0, 0.0, 0.0, 1.0);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	}

	rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
	glDrawArrays(GL_TRIANGLES, 0, 3);

	glViewport(oldviewport[0], oldviewport[1], oldviewport[2], oldviewport[3]);

	GL_SetEnabledState(GL_BLEND, blend_enabled);
	GL_SetEnabledState(GL_DEPTH_TEST, depth_enabled);
	GL_SetEnabledState(GL_CULL_FACE, cull_enabled);
	GL_SetEnabledState(GL_SCISSOR_TEST, scissor_enabled);
	glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
	glDepthMask(depth_mask);
	GL_RestoreFramebufferTextureState();
	rend_RestoreLegacy();
}

void GL_DrawFramebufferQuad(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h)
{
	GL_DrawFramebufferQuadInternal(target, x, y, w, h, true);
}

void GL_DrawFramebufferQuadNoClear(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h)
{
	GL_DrawFramebufferQuadInternal(target, x, y, w, h, false);
}

void ColorFramebuffer::Update(int width, int height, GLint internal_format, GLenum format, GLenum type)
{
	if (width <= 0 || height <= 0)
	{
		Destroy();
		return;
	}

	if ((uint32_t)width == m_width && (uint32_t)height == m_height &&
		internal_format == m_internal_format && m_name != 0 && m_colorname != 0)
		return;

	Destroy();

	m_width = (uint32_t)width;
	m_height = (uint32_t)height;
	m_internal_format = internal_format;

	glGenFramebuffers(1, &m_name);
	glGenTextures(1, &m_colorname);

	glBindTexture(GL_TEXTURE_2D, m_colorname);
	glTexImage2D(GL_TEXTURE_2D, 0, internal_format, width, height, 0, format, type, nullptr);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

	glBindFramebuffer(GL_FRAMEBUFFER, m_name);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_colorname, 0);
	glDrawBuffer(GL_COLOR_ATTACHMENT0);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
#ifndef _NDEBUG
	GLenum fbstatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (fbstatus != GL_FRAMEBUFFER_COMPLETE)
		Error("ColorFramebuffer::Update: Framebuffer object is incomplete!");
#endif

	rend_ClearBoundTextures();
}

void ColorFramebuffer::Destroy()
{
	glDeleteFramebuffers(1, &m_name);
	glDeleteTextures(1, &m_colorname);
	m_colorname = 0;
	m_name = 0;
	m_width = 0;
	m_height = 0;
	m_internal_format = 0;
}

void Framebuffer::SwapStorage(Framebuffer& other)
{
	using std::swap;
	swap(m_name,other.m_name); swap(m_subname,other.m_subname);
	swap(m_colorname,other.m_colorname); swap(m_subcolorname,other.m_subcolorname);
	swap(m_color_format,other.m_color_format);
	swap(m_stencil,other.m_stencil); swap(m_requested_stencil,other.m_requested_stencil);
	swap(m_sampled,other.m_sampled); swap(m_shown,other.m_shown);
	swap(m_depthname,other.m_depthname); swap(m_subdepthname,other.m_subdepthname);
	swap(m_width,other.m_width); swap(m_height,other.m_height);
	swap(m_samples,other.m_samples); swap(m_requested_samples,other.m_requested_samples);
	swap(m_subcolor_dirty,other.m_subcolor_dirty); swap(m_subdepth_dirty,other.m_subdepth_dirty);
}

bool Framebuffer::SwapColorStorage(Framebuffer& other)
{
	if (this == &other || !m_name || !other.m_name || !m_colorname || !other.m_colorname || m_shown || other.m_shown ||
		m_samples >= 2 || other.m_samples >= 2 || m_width != other.m_width ||
		m_height != other.m_height || m_color_format != other.m_color_format)
		return false;
	GLint draw;
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
	std::swap(m_colorname,other.m_colorname);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER,m_name);
	glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,m_colorname,0);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER,other.m_name);
	glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,other.m_colorname,0);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
	return true;
}

Framebuffer::Framebuffer()
{
	m_width = m_height = 0;
	m_name = m_subname = m_colorname = m_subcolorname = m_depthname = m_subdepthname = 0;
	m_samples = 0;
	m_requested_samples = 0;
	m_subcolor_dirty = true;
	m_subdepth_dirty = true;
}

int GL_GetSupportedMsaaSamples(int requested_samples)
{
	if (requested_samples < 2)
		return 0;

	GLint max_samples = 0;
	GLint max_color_samples = 0;
	GLint max_depth_samples = 0;
	glGetIntegerv(GL_MAX_SAMPLES, &max_samples);
	glGetIntegerv(GL_MAX_COLOR_TEXTURE_SAMPLES, &max_color_samples);
	glGetIntegerv(GL_MAX_DEPTH_TEXTURE_SAMPLES, &max_depth_samples);

	if (max_color_samples > 0 && max_color_samples < max_samples)
		max_samples = max_color_samples;
	if (max_depth_samples > 0 && max_depth_samples < max_samples)
		max_samples = max_depth_samples;

	for (int samples : { 8, 4, 2 })
	{
		if (requested_samples >= samples && max_samples >= samples)
			return samples;
	}

	return 0;
}

static void ClearFramebufferAllocationErrors()
{
	while (glGetError() != GL_NO_ERROR)
	{
	}
}

void Framebuffer::Update(int width, int height, int msaa_samples, GLint color_format, bool stencil, bool sampled)
{
	if (width <= 0 || height <= 0)
	{
		Destroy();
		return;
	}

	msaa_samples = GL_GetSupportedMsaaSamples(msaa_samples);

	if (width == m_width && height == m_height && (uint32_t)msaa_samples == m_requested_samples &&
		m_color_format == color_format && m_requested_stencil == stencil && m_sampled == sampled && m_name != 0)
		return;

	int attempts[4] = { 0, 0, 0, 0 };
	int attempt_count = 0;
	for (int samples : { msaa_samples, 4, 2, 0 })
	{
		if (samples > msaa_samples)
			continue;
		bool duplicate = false;
		for (int i = 0; i < attempt_count; i++)
		{
			if (attempts[i] == samples)
				duplicate = true;
		}
		if (!duplicate)
			attempts[attempt_count++] = samples;
	}

	for (int i = 0; i < attempt_count; i++)
	{
		int samples = attempts[i];
		glBindFramebuffer(GL_FRAMEBUFFER, 0);
		Destroy();
		bool allocated = Allocate(width,height,samples,color_format,stencil,sampled);
		if (!allocated && stencil) {
			// Coverage acceleration is optional: never reduce MSAA quality just
			// because this device rejects the wider depth/stencil attachment.
			ClearFramebufferAllocationErrors(); Destroy();
			allocated = Allocate(width,height,samples,color_format,false,sampled);
		}
		if (allocated)
		{
			m_requested_samples = msaa_samples;
			m_requested_stencil = stencil;
			if (samples != msaa_samples)
				mprintf((0, "Framebuffer::Update: falling back from %dx MSAA to %dx MSAA for %dx%d framebuffer.\n",
					msaa_samples, samples, width, height));
			return;
		}

		mprintf((0, "Framebuffer::Update: %dx MSAA framebuffer incomplete for %dx%d, trying lower sample count.\n",
			samples, width, height));
		ClearFramebufferAllocationErrors();
	}

	Destroy();
	Error("Framebuffer::Update: Framebuffer object is incomplete!");
}

void DepthFramebuffer::Update(uint32_t w,uint32_t h) {
    if (w == width && h == height && framebuffer) return;
    Destroy();
    if (!w || !h) return;
    width = w; height = h;
    glGenTextures(1,&texture);
    glBindTexture(GL_TEXTURE_2D,texture);
    glTexImage2D(GL_TEXTURE_2D,0,GL_DEPTH_COMPONENT32F,w,h,0,GL_DEPTH_COMPONENT,GL_FLOAT,nullptr);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1,&framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER,framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,texture,0);
    glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        Error("Depth-only product is incomplete");
    rend_ClearBoundTextures();
}

void DepthFramebuffer::Destroy() {
    glDeleteFramebuffers(1,&framebuffer); glDeleteTextures(1,&texture);
    framebuffer = texture = width = height = 0;
}

void DepthFramebuffer::BlitDepthTo(GLuint target,unsigned x,unsigned y,unsigned w,unsigned h) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER,framebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,target);
    glBlitFramebuffer(0,0,width,height,x,y,x+w,y+h,GL_DEPTH_BUFFER_BIT,GL_NEAREST);
}

bool Framebuffer::Allocate(int width, int height, int msaa_samples, GLint color_format, bool stencil, bool sampled)
{
	bool msaa = msaa_samples > 1;

	m_width = width;
	m_height = height;
	m_samples = msaa_samples;
	m_color_format = color_format;

	glGenFramebuffers(1, &m_name);

	GLenum textureType = msaa ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
	m_stencil = stencil;
	m_sampled = sampled;

	if (msaa)
	{
		if (sampled) glGenTextures(1, &m_colorname); else glGenRenderbuffers(1, &m_colorname);
		glGenTextures(1, &m_depthname);
		glGenTextures(1, &m_subcolorname);
		glGenTextures(1, &m_subdepthname);
		glGenFramebuffers(1, &m_subname);

		if (sampled) {
			glBindTexture(GL_TEXTURE_2D_MULTISAMPLE,m_colorname);
			glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE,msaa_samples,color_format,width,height,GL_TRUE);
		} else {
			glBindRenderbuffer(GL_RENDERBUFFER,m_colorname);
			glRenderbufferStorageMultisample(GL_RENDERBUFFER,msaa_samples,color_format,width,height);
		}

		glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, m_depthname);
		glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, msaa_samples,
			m_stencil ? GL_DEPTH32F_STENCIL8 : GL_DEPTH_COMPONENT32F, width, height, GL_TRUE);

		glBindTexture(GL_TEXTURE_2D, m_subcolorname);
		glTexImage2D(GL_TEXTURE_2D, 0, color_format, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glBindTexture(GL_TEXTURE_2D, m_subdepthname);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, width, height, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glBindFramebuffer(GL_FRAMEBUFFER, m_subname);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_subcolorname, 0);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, m_subdepthname, 0);

		GLenum fbstatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
		if (fbstatus != GL_FRAMEBUFFER_COMPLETE)
		{
			mprintf((0, "Framebuffer::Update: sub framebuffer status 0x%x.\n", fbstatus));
			return false;
		}
	}
	else
	{
		glActiveTexture(GL_TEXTURE0);
		glGenTextures(1, &m_colorname);
		glGenTextures(1, &m_depthname);

		glBindTexture(GL_TEXTURE_2D, m_colorname);
		glTexImage2D(GL_TEXTURE_2D, 0, color_format, width, height, 0, GL_RGBA, GL_FLOAT, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glBindTexture(GL_TEXTURE_2D, m_depthname);
		glTexImage2D(GL_TEXTURE_2D, 0, stencil ? GL_DEPTH32F_STENCIL8 : GL_DEPTH_COMPONENT32F, width, height, 0,
			stencil ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT,
			stencil ? GL_FLOAT_32_UNSIGNED_INT_24_8_REV : GL_FLOAT, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	}

	rend_ClearBoundTextures();
	glBindRenderbuffer(GL_RENDERBUFFER, 0);

	glBindFramebuffer(GL_FRAMEBUFFER, m_name);
	if (msaa && !sampled) glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_RENDERBUFFER,m_colorname);
	else glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, textureType, m_colorname, 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, textureType, m_depthname, 0);
	if (m_stencil) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_STENCIL_ATTACHMENT, textureType, m_depthname, 0);
	GLenum fbstatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (fbstatus != GL_FRAMEBUFFER_COMPLETE)
	{
		mprintf((0, "Framebuffer::Update: framebuffer status 0x%x.\n", fbstatus));
		return false;
	}
	mprintf((0, "Framebuffer::Allocate: fbo=%u color=%u depth=%u subfbo=%u subcolor=%u subdepth=%u %dx%d samples=%d.\n",
		(unsigned)m_name, (unsigned)m_colorname, (unsigned)m_depthname,
		(unsigned)m_subname, (unsigned)m_subcolorname, (unsigned)m_subdepthname,
		width, height, msaa_samples));
	return true;
}

void Framebuffer::ClearAlphaToZero()
{
	if (m_name == 0)
		return;

	GLboolean color_mask[4];
	GLboolean scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
	GLfloat clear_color[4];
	GLint old_draw = 0;
	GLint old_draw_buffer = 0;
	glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);
	glGetFloatv(GL_COLOR_CLEAR_VALUE, clear_color);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
	glGetIntegerv(GL_DRAW_BUFFER, &old_draw_buffer);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_name);
	glDrawBuffer(GL_COLOR_ATTACHMENT0);
	if (scissor_enabled)
		glDisable(GL_SCISSOR_TEST);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE);
	glClearColor(0.0f, 0.0f, 0.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
	glClearColor(clear_color[0], clear_color[1], clear_color[2], clear_color[3]);
	if (scissor_enabled)
		glEnable(GL_SCISSOR_TEST);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw);
	glDrawBuffer(old_draw_buffer);
	MarkColorDirty();
}

void Framebuffer::ClearAll(bool transparent)
{
	if (m_name == 0)
		return;

	GLboolean color_mask[4];
	GLboolean depth_mask;
	GLboolean scissor_enabled = glIsEnabled(GL_SCISSOR_TEST);
	GLfloat clear_color[4];
	GLdouble clear_depth = 1.0;
	GLint old_draw = 0;
	GLint old_draw_buffer = 0;
	glGetBooleanv(GL_COLOR_WRITEMASK, color_mask);
	glGetBooleanv(GL_DEPTH_WRITEMASK, &depth_mask);
	glGetFloatv(GL_COLOR_CLEAR_VALUE, clear_color);
	glGetDoublev(GL_DEPTH_CLEAR_VALUE, &clear_depth);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
	glGetIntegerv(GL_DRAW_BUFFER, &old_draw_buffer);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_name);
	glDrawBuffer(GL_COLOR_ATTACHMENT0);
	if (scissor_enabled)
		glDisable(GL_SCISSOR_TEST);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDepthMask(GL_TRUE);
	glClearColor(0.0f, 0.0f, 0.0f, transparent ? 0.0f : 1.0f);
	glClearDepth(1.0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	glColorMask(color_mask[0], color_mask[1], color_mask[2], color_mask[3]);
	glDepthMask(depth_mask);
	glClearColor(clear_color[0], clear_color[1], clear_color[2], clear_color[3]);
	glClearDepth(clear_depth);
	if (scissor_enabled)
		glEnable(GL_SCISSOR_TEST);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw);
	if ((GLuint)old_draw != m_name)
		glDrawBuffer(old_draw_buffer);
	MarkAllDirty();
}

void Framebuffer::Destroy()
{
	glDeleteFramebuffers(1, &m_name);
	glDeleteFramebuffers(1, &m_subname);
	for (auto& shader : m_depth_resolve_shaders) shader.Destroy();
	m_depth_copy_shader.Destroy();
	m_stencil = m_requested_stencil = false;
	if (m_samples >= 2 && !m_sampled) glDeleteRenderbuffers(1,&m_colorname);
	else glDeleteTextures(1, &m_colorname);
	glDeleteTextures(1, &m_depthname);
	glDeleteTextures(1, &m_subcolorname);
	glDeleteTextures(1, &m_subdepthname);
	m_sampled = m_shown = false;
	m_name = m_colorname = m_depthname = 0;
	m_subname = m_subcolorname = m_subdepthname = 0;
	m_width = m_height = 0;
	m_samples = 0;
	m_requested_samples = 0;
	m_subcolor_dirty = true;
	m_subdepth_dirty = true;
}

namespace {
// Resolve is a resource operation, not a legacy game draw. Restore the small
// set of GL bindings it owns so all callers see the same pass state afterward.
struct SampleResolveScope {
    GLint read, draw, viewport[4], vao, active, textures[3], textures_2d[3], depth_function;
    GLboolean depth, depth_mask, cull, scissor, stencil, clip, blend[2], color_mask[2][4];
    ShaderProgram* shader;
    SampleResolveScope() : shader(ShaderProgram::Current()) {
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read); glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
        glGetIntegerv(GL_VIEWPORT,viewport); glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
        glGetIntegerv(GL_ACTIVE_TEXTURE,&active); glGetIntegerv(GL_DEPTH_FUNC,&depth_function);
        depth = glIsEnabled(GL_DEPTH_TEST); cull = glIsEnabled(GL_CULL_FACE); scissor = glIsEnabled(GL_SCISSOR_TEST);
        stencil = glIsEnabled(GL_STENCIL_TEST); clip = glIsEnabled(GL_CLIP_DISTANCE0);
        glDisable(GL_STENCIL_TEST); glDisable(GL_CLIP_DISTANCE0);
        glGetBooleanv(GL_DEPTH_WRITEMASK,&depth_mask);
        for (int i = 0; i < 3; ++i) {
            glActiveTexture(GL_TEXTURE0+i); glGetIntegerv(GL_TEXTURE_BINDING_2D_MULTISAMPLE,&textures[i]);
            glGetIntegerv(GL_TEXTURE_BINDING_2D,&textures_2d[i]);
        }
        for (int i = 0; i < 2; ++i) {
            blend[i] = glIsEnabledi(GL_BLEND,i); glGetBooleani_v(GL_COLOR_WRITEMASK,i,color_mask[i]);
            glDisablei(GL_BLEND,i); glColorMaski(i,GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        }
        glDisable(GL_DEPTH_TEST); glDepthMask(GL_FALSE); glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST);
        glBindVertexArray(GL_GetFramebufferVAO());
    }
    ~SampleResolveScope() {
        glBindFramebuffer(GL_READ_FRAMEBUFFER,read); glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]); glBindVertexArray(vao);
        glDepthFunc(depth_function); glDepthMask(depth_mask);
        GL_SetEnabledState(GL_DEPTH_TEST,depth); GL_SetEnabledState(GL_CULL_FACE,cull); GL_SetEnabledState(GL_SCISSOR_TEST,scissor);
        GL_SetEnabledState(GL_STENCIL_TEST,stencil); GL_SetEnabledState(GL_CLIP_DISTANCE0,clip);
        for (int i = 0; i < 2; ++i) {
            if (blend[i]) glEnablei(GL_BLEND,i); else glDisablei(GL_BLEND,i);
            glColorMaski(i,color_mask[i][0],color_mask[i][1],color_mask[i][2],color_mask[i][3]);
        }
        for (int i = 0; i < 3; ++i) {
            glActiveTexture(GL_TEXTURE0+i); glBindTexture(GL_TEXTURE_2D_MULTISAMPLE,textures[i]);
            glBindTexture(GL_TEXTURE_2D,textures_2d[i]);
        }
        glActiveTexture(active);
        if (shader) shader->Use(); else ShaderProgram::ClearBinding();
    }
};
}

void Framebuffer::PrepareDepthResolve() {
    if (m_samples < 2) return;
    auto& m_depth_resolve_shader = m_depth_resolve_shaders[m_samples == 8 ? 2 : m_samples == 4 ? 1 : 0];
    if (!m_depth_resolve_shader.Handle()) {
        extern const char* blitVertexSrc;
        const bool dynamic_samples = FindArg("-capture-frame") && FindArg("-scene-dynamic-samples-reference");
        const auto fragment = d3scene::sampleResolveGlsl(dynamic_samples ? 0 : m_samples)+R"GLSL(
uniform sampler2DMS source_depth;
void main() {
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    float nearest;
    nearestDepthSample(source_depth,pixel,nearest);
    gl_FragDepth = nearest;
}
)GLSL";
        m_depth_resolve_shader.AttachSource(blitVertexSrc,fragment.c_str());
    }
}

void Framebuffer::ResolveDepth() {
    SampleResolveScope scope;
    PrepareDepthResolve();
    auto& m_depth_resolve_shader = m_depth_resolve_shaders[m_samples == 8 ? 2 : m_samples == 4 ? 1 : 0];
    m_depth_resolve_shader.Use();
    glUniform1i(m_depth_resolve_shader.FindUniform("source_depth"),0);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D_MULTISAMPLE,m_depthname);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,m_subname); glDrawBuffer(GL_NONE);
    glViewport(0,0,m_width,m_height);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); glDepthMask(GL_TRUE);
    glDrawArrays(GL_TRIANGLES,0,3); rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
    glDrawBuffer(GL_COLOR_ATTACHMENT0);
}

void Framebuffer::ShowColor(ShaderProgram& program) {
    if (m_samples < 2 && !m_subname) {
        // One sample is its own resolve, until a picture is made of it.
        glGenTextures(1,&m_subcolorname); glGenFramebuffers(1,&m_subname);
        GLint bound, draw; glGetIntegerv(GL_TEXTURE_BINDING_2D,&bound); glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
        glBindTexture(GL_TEXTURE_2D,m_subcolorname);
        glTexImage2D(GL_TEXTURE_2D,0,m_color_format,m_width,m_height,0,GL_RGBA,GL_FLOAT,nullptr);
        for (GLenum way : {GL_TEXTURE_MIN_FILTER,GL_TEXTURE_MAG_FILTER}) glTexParameteri(GL_TEXTURE_2D,way,GL_NEAREST);
        for (GLenum way : {GL_TEXTURE_WRAP_S,GL_TEXTURE_WRAP_T}) glTexParameteri(GL_TEXTURE_2D,way,GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,m_subname);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,m_subcolorname,0);
        if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Error("The finished picture's framebuffer is incomplete");
        glBindTexture(GL_TEXTURE_2D,bound); glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
    }
    SampleResolveScope scope;
    program.Use();
    glActiveTexture(GL_TEXTURE0); glBindTexture(m_samples >= 2 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D,m_colorname);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,m_subname); glDrawBuffer(GL_COLOR_ATTACHMENT0);
    glViewport(0,0,m_width,m_height);
    glDrawArrays(GL_TRIANGLES,0,3); rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
    m_subcolor_dirty = false; m_shown = true;
}

void Framebuffer::SubFramebufferBlit(GLbitfield mask)
{
	if (m_samples < 2)
	{
		glBindFramebuffer(GL_READ_FRAMEBUFFER, m_shown && (mask & GL_COLOR_BUFFER_BIT) ? m_subname : m_name);
		return;
	}

	//Skip resolve bits whose sub texture already mirrors the MSAA contents.
	GLbitfield to_resolve = 0;
	if ((mask & GL_COLOR_BUFFER_BIT) && m_subcolor_dirty)
		to_resolve |= GL_COLOR_BUFFER_BIT;
	if ((mask & GL_DEPTH_BUFFER_BIT) && m_subdepth_dirty)
		to_resolve |= GL_DEPTH_BUFFER_BIT;

	if (to_resolve != 0)
	{
		if ((to_resolve & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)) == (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT))
			GLFramebufferPerfResolveState("ColorDepth", m_width, m_height, m_requested_samples, m_samples);
		else if (to_resolve & GL_COLOR_BUFFER_BIT)
			GLFramebufferPerfResolveState("Color", m_width, m_height, m_requested_samples, m_samples);
		else if (to_resolve & GL_DEPTH_BUFFER_BIT)
			GLFramebufferPerfResolveState("Depth", m_width, m_height, m_requested_samples, m_samples);

		glBindFramebuffer(GL_READ_FRAMEBUFFER, m_name);
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_subname);
		if (to_resolve & GL_COLOR_BUFFER_BIT)
			glBlitFramebuffer(0,0,m_width,m_height,0,0,m_width,m_height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
		if (to_resolve & GL_DEPTH_BUFFER_BIT) ResolveDepth();
		if ((to_resolve & (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT)) == (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT))
			GLFramebufferPerfGpuDrain("GPU.Resolve.ColorDepth");
		else if (to_resolve & GL_COLOR_BUFFER_BIT)
			GLFramebufferPerfGpuDrain("GPU.Resolve.Color");
		else if (to_resolve & GL_DEPTH_BUFFER_BIT)
			GLFramebufferPerfGpuDrain("GPU.Resolve.Depth");

#ifdef _DEBUG
		GLenum err = glGetError();
		if (err != GL_NO_ERROR)
		{
			mprintf((0, "Error resolving multisampling: %d\n", err));
		}
#endif

		if (to_resolve & GL_COLOR_BUFFER_BIT)
			m_subcolor_dirty = false;
		if (to_resolve & GL_DEPTH_BUFFER_BIT)
			m_subdepth_dirty = false;
	}

	//Leave the sub color buffer bound for reading by BlitToRaw.
	glBindFramebuffer(GL_READ_FRAMEBUFFER, m_subname);
}

void Framebuffer::BlitToRaw(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h, GLenum filter)
{
	SubFramebufferBlit(GL_COLOR_BUFFER_BIT);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);

#ifdef _DEBUG
	GLenum err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((0, "Error unbinding draw framebuffer: %d\n", err));
	}
#endif

	glClearColor(0.0, 0.0, 0.0, 1.0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	glBlitFramebuffer(0, 0, m_width, m_height,
		x, y, x + w, y + h, GL_COLOR_BUFFER_BIT, filter);
}

void Framebuffer::BlitDepthTo(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h)
{
	CopyDepthRegionTo(target,0,0,m_width,m_height,x,y,w,h);

#ifdef _DEBUG
	GLenum err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((0, "Error blitting depth: %d\n", err));
	}
#endif
}

void Framebuffer::CopyDepthRegionTo(GLuint target,int sx,int sy,int sw,int sh,int x,int y,int w,int h)
{
    SubFramebufferBlit(GL_DEPTH_BUFFER_BIT);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,target);
    if (!m_stencil || m_samples >= 2) {
        // Plain D32F (including our explicit MSAA resolve) can use a depth blit.
        glBlitFramebuffer(sx,sy,sx+sw,sy+sh,x,y,x+w,y+h,GL_DEPTH_BUFFER_BIT,GL_NEAREST);
        return;
    }
    // Packed D32F/S8 cannot be depth-blitted into D32F. Convert in the existing
    // copy operation; never alias the immutable opaque snapshot to raster depth.
    SampleResolveScope scope;
    if (!m_depth_copy_shader.Handle()) {
        extern const char* blitVertexSrc;
        m_depth_copy_shader.AttachSource(blitVertexSrc,R"GLSL(#version 450 core
uniform sampler2D source_depth;
uniform vec4 source_rect, target_rect;
void main() {
    vec2 pixel = source_rect.xy + (gl_FragCoord.xy-target_rect.xy)*source_rect.zw/target_rect.zw;
    gl_FragDepth = texelFetch(source_depth,ivec2(pixel),0).r;
}
)GLSL");
    }
    m_depth_copy_shader.Use();
    glUniform1i(m_depth_copy_shader.FindUniform("source_depth"),0);
    glUniform4f(m_depth_copy_shader.FindUniform("source_rect"),float(sx),float(sy),float(sw),float(sh));
    glUniform4f(m_depth_copy_shader.FindUniform("target_rect"),float(x),float(y),float(w),float(h));
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,m_depthname);
    glViewport(x,y,w,h);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); glDepthMask(GL_TRUE);
    glColorMaski(0,GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE);
    glColorMaski(1,GL_FALSE,GL_FALSE,GL_FALSE,GL_FALSE);
    glDrawArrays(GL_TRIANGLES,0,3); rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
}

void Framebuffer::BlitTo(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h, bool linear_filter)
{
	SubFramebufferBlit(GL_COLOR_BUFFER_BIT);

#ifdef _DEBUG
	GLenum err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((0, "Error leaving sub color blit: %d\n", err));
	}
#endif

	glBindVertexArray(fbVAOName);
	GLint oldviewport[4];
	GLboolean blend_enabled = glIsEnabled(GL_BLEND);
	glGetIntegerv(GL_VIEWPORT, oldviewport);
	glViewport(x, y, w, h);
	glDisable(GL_BLEND);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

#ifdef _DEBUG
	err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((0, "Error binding framebuffers: %d\n", err));
	}
#endif


	rend_ClearBoundTextures();
	glActiveTexture(GL_TEXTURE0);

	GLuint sourcename = ReadsSubColor() ? m_subcolorname : m_colorname;
	glBindTexture(GL_TEXTURE_2D, sourcename);
	GLint filter = linear_filter ? GL_LINEAR : GL_NEAREST;
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);

#ifdef _DEBUG
	err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((0, "Error unbinding draw framebuffer: %d\n", err));
	}
#endif

	glClearColor(0.0, 0.0, 0.0, 1.0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	GLFramebufferPerfGpuDrain("GPU.FramebufferBlitTo");

	glViewport(oldviewport[0], oldviewport[1], oldviewport[2], oldviewport[3]);
	GL_SetEnabledState(GL_BLEND, blend_enabled);

	rend_RestoreLegacy();
}

void Framebuffer::DownsampleTo(GLuint target, unsigned int x, unsigned int y, unsigned int w, unsigned int h,
	GLint gamma_uniform, float gamma, GLint dest_origin_uniform,
	GLint source_visible_origin_uniform, GLint source_visible_size_uniform,
	int source_visible_x, int source_visible_y, int source_visible_w, int source_visible_h,
	int output_origin_x, int output_origin_y)
{
	PERF_MARKER_SCOPE("Post.DownsampleTo");
	const bool measure = AutomatedCapturePending();
	GLuint timings[3] = {};
	if(measure) AutomatedCaptureLog("image reduction gamma=%.9g",gamma);
	if (measure) { glGenQueries(3,timings); glQueryCounter(timings[0],GL_TIMESTAMP); }
	SubFramebufferBlit(GL_COLOR_BUFFER_BIT);
	if (measure) glQueryCounter(timings[1],GL_TIMESTAMP);

#ifdef _DEBUG
	GLenum err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((0, "Error leaving sub color blit: %d\n", err));
	}
#endif

	glBindVertexArray(fbVAOName);
	GLint oldviewport[4];
	GLboolean blend_enabled = glIsEnabled(GL_BLEND);
	glGetIntegerv(GL_VIEWPORT, oldviewport);
	glViewport(x, y, w, h);
	glDisable(GL_BLEND);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);

	if (gamma_uniform != -1)
		glUniform1f(gamma_uniform, gamma);
	if (dest_origin_uniform != -1)
		glUniform2i(dest_origin_uniform, (int)x - output_origin_x, (int)y - output_origin_y);
	if (source_visible_origin_uniform != -1)
		glUniform2i(source_visible_origin_uniform, source_visible_x, source_visible_y);
	if (source_visible_size_uniform != -1)
		glUniform2i(source_visible_size_uniform, source_visible_w, source_visible_h);

#ifdef _DEBUG
	err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((0, "Error binding framebuffers: %d\n", err));
	}
#endif

	rend_ClearBoundTextures();
	glActiveTexture(GL_TEXTURE0);

	GLuint sourcename = ReadsSubColor() ? m_subcolorname : m_colorname;
	glBindTexture(GL_TEXTURE_2D, sourcename);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

#ifdef _DEBUG
	err = glGetError();
	if (err != GL_NO_ERROR)
	{
		mprintf((0, "Error binding downsample source: %d\n", err));
	}
#endif

	glClearColor(0.0, 0.0, 0.0, 1.0);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

	rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	GLFramebufferPerfGpuDrain("GPU.FramebufferDownsampleTo");
	if (measure) {
		glQueryCounter(timings[2],GL_TIMESTAMP);
		GLuint64 ticks[3];
		for (int i = 0; i < 3; ++i) glGetQueryObjectui64v(timings[i],GL_QUERY_RESULT,&ticks[i]);
		AutomatedCaptureLog("image reduction GPU input=%ux%u output=%ux%u samples=%u resolve_ms=%.6f filter_ms=%.6f",
			m_width,m_height,w,h,m_samples,double(ticks[1]-ticks[0])*1.e-6,double(ticks[2]-ticks[1])*1.e-6);
		glDeleteQueries(3,timings);
	}

	glViewport(oldviewport[0], oldviewport[1], oldviewport[2], oldviewport[3]);
	GL_SetEnabledState(GL_BLEND, blend_enabled);

	rend_RestoreLegacy();
}

void SceneSurfaceResources::Update(uint32_t new_width, uint32_t new_height, uint32_t msaa_samples, uint32_t resolve_scale)
{
	if (new_width == 0 || new_height == 0)
	{
		Destroy();
		return;
	}

	msaa_samples = GL_GetSupportedMsaaSamples(msaa_samples);
	if (!resolve_scale || new_width%resolve_scale || new_height%resolve_scale)
		Error("Surface export must have an integral raster-to-consumer scale");
	if (width == new_width && height == new_height && samples == msaa_samples && read_scale == resolve_scale && velocity_texture != 0)
		return;

	Destroy();

	width = new_width;
	height = new_height;
	samples = msaa_samples;
	read_scale = resolve_scale;

	glGenTextures(1, &velocity_texture);
	if (samples >= 2)
	{
		glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, velocity_texture);
		glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, samples, GL_RGBA16F, width, height, GL_TRUE);

		glGenTextures(1, &object_id_texture);
		glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, object_id_texture);
		glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, samples, GL_R32UI, width, height, GL_TRUE);
	}
	else {
		glBindTexture(GL_TEXTURE_2D,velocity_texture);
		glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA16F,width,height,0,GL_RGBA,GL_FLOAT,nullptr);
		glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
		glGenTextures(1,&object_id_texture);
		glBindTexture(GL_TEXTURE_2D,object_id_texture);
		glTexImage2D(GL_TEXTURE_2D,0,GL_R32UI,width,height,0,GL_RED_INTEGER,GL_UNSIGNED_INT,nullptr);
		glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
	}
	if (NeedsResolve()) {
		glGenTextures(1, &resolved_texture);
		glBindTexture(GL_TEXTURE_2D, resolved_texture);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, ReadWidth(), ReadHeight(), 0, GL_RGBA, GL_FLOAT, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glGenFramebuffers(1, &resolve_framebuffer);
		glBindFramebuffer(GL_FRAMEBUFFER, resolve_framebuffer);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, resolved_texture, 0);

		glGenTextures(1, &object_id_resolved_texture);
		glBindTexture(GL_TEXTURE_2D, object_id_resolved_texture);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_R32UI, ReadWidth(), ReadHeight(), 0, GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, object_id_resolved_texture, 0);
		glDrawBuffer(GL_COLOR_ATTACHMENT0);
		glReadBuffer(GL_COLOR_ATTACHMENT0);
	}
	else
	{
		glGenFramebuffers(1, &resolve_framebuffer);
		glBindFramebuffer(GL_FRAMEBUFFER, resolve_framebuffer);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, velocity_texture, 0);
		glDrawBuffer(GL_COLOR_ATTACHMENT0);
		glReadBuffer(GL_COLOR_ATTACHMENT0);

		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, object_id_texture, 0);
		glDrawBuffer(GL_COLOR_ATTACHMENT0);
		glReadBuffer(GL_COLOR_ATTACHMENT0);
	}

	rend_ClearBoundTextures();
	glBindRenderbuffer(GL_RENDERBUFFER, 0);
}

void SceneSurfaceResources::Destroy()
{
	resolve_shader.Destroy();
	glDeleteFramebuffers(1, &resolve_framebuffer);
	glDeleteFramebuffers(1, &surface_framebuffer);
	surface_framebuffer = 0;
	glDeleteTextures(1, &velocity_texture);
	glDeleteTextures(1, &resolved_texture);
	glDeleteTextures(1, &object_id_texture);
	glDeleteTextures(1, &object_id_resolved_texture);
	velocity_texture = 0;
	resolved_texture = 0;
	resolve_framebuffer = 0;
	object_id_texture = 0;
	object_id_resolved_texture = 0;
	width = height = samples = 0;
	read_scale = 1;
	velocity_resolve_valid = false;
	object_id_resolve_valid = false;
}

void SceneSurfaceResources::AttachToFramebuffer(GLuint framebuffer)
{
	if (velocity_texture == 0)
		return;

	GLenum texture_type = samples >= 2 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, texture_type, velocity_texture, 0);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT4, texture_type, object_id_texture, 0);
	glDrawBuffer(GL_COLOR_ATTACHMENT0);
	glReadBuffer(GL_COLOR_ATTACHMENT0);

	GLenum fbstatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (fbstatus != GL_FRAMEBUFFER_COMPLETE)
	{
		mprintf((0, "SceneSurfaceResources::AttachToFramebuffer: disabling motion vectors, framebuffer status 0x%x.\n",
			fbstatus));
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, texture_type, 0, 0);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT4, texture_type, 0, 0);
		Destroy();
	}
}

void SceneSurfaceResources::ClearAttached(GLuint framebuffer)
{
	if (velocity_texture == 0)
		return;

	GLint old_draw = 0;
	GLint old_draw_buffer = 0;
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
	glGetIntegerv(GL_DRAW_BUFFER, &old_draw_buffer);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
	GLenum draw_buffer = GL_COLOR_ATTACHMENT1;
	glDrawBuffers(1, &draw_buffer);
	const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	glClearBufferfv(GL_COLOR, 0, zero);
	draw_buffer = GL_COLOR_ATTACHMENT4;
	glDrawBuffers(1, &draw_buffer);
	const GLuint zero_id[4] = { 0u, 0u, 0u, 0u };
	glClearBufferuiv(GL_COLOR, 0, zero_id);
	glDrawBuffer(GL_COLOR_ATTACHMENT0);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw);
	glDrawBuffer(old_draw_buffer);
	MarkDirty();
}

void SceneSurfaceResources::PrepareSurfaceTarget(GLuint depth_texture)
{
    if (samples || !depth_texture) Error("Surface prepass requires single-sample owned depth");
    if (!surface_framebuffer) glGenFramebuffers(1,&surface_framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER,surface_framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT1,GL_TEXTURE_2D,velocity_texture,0);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT4,GL_TEXTURE_2D,object_id_texture,0);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,depth_texture,0);
    glDrawBuffer(GL_NONE); glReadBuffer(GL_NONE);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        Error("Surface prepass target is incomplete");
    const auto scissor = glIsEnabled(GL_SCISSOR_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    const GLfloat clear_depth = 1;
    glClearBufferfv(GL_DEPTH,0,&clear_depth);
    ClearAttached(surface_framebuffer);
    if (scissor) glEnable(GL_SCISSOR_TEST);
}

void SceneSurfaceResources::MarkDirty()
{
	velocity_resolve_valid = false;
	object_id_resolve_valid = false;
}

void SceneSurfaceResources::WriteStationaryRectangle(d3scene::Rect rectangle)
{
    if (!velocity_texture || rectangle.width <= 0 || rectangle.height <= 0) return;
    // Metadata may live at logical resolution while scene color is supersampled
    // and multisampled. Write its own images, never assume color's attachments.
    GLint framebuffer, scissor_box[4]; GLboolean mask[4];
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&framebuffer);
    glGetIntegerv(GL_SCISSOR_BOX,scissor_box);
    glGetBooleani_v(GL_COLOR_WRITEMASK,0,mask);
    const auto scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (!surface_framebuffer) {
        glGenFramebuffers(1,&surface_framebuffer);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,surface_framebuffer);
        const GLenum type = samples >= 2 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT1,type,velocity_texture,0);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT4,type,object_id_texture,0);
    } else glBindFramebuffer(GL_DRAW_FRAMEBUFFER,surface_framebuffer);
    glEnable(GL_SCISSOR_TEST);
    glScissor(rectangle.x,rectangle.y,rectangle.width,rectangle.height);
    glColorMaski(0,GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    GLenum attachment = GL_COLOR_ATTACHMENT1; glDrawBuffers(1,&attachment);
    const GLfloat stationary[4] = {0,0,1,0}; glClearBufferfv(GL_COLOR,0,stationary);
    attachment = GL_COLOR_ATTACHMENT4; glDrawBuffers(1,&attachment);
    const GLuint identity[4] = {}; glClearBufferuiv(GL_COLOR,0,identity);
    glDrawBuffer(GL_NONE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,framebuffer);
    glColorMaski(0,mask[0],mask[1],mask[2],mask[3]);
    glScissor(scissor_box[0],scissor_box[1],scissor_box[2],scissor_box[3]);
    if (!scissor) glDisable(GL_SCISSOR_TEST);
    MarkDirty();
}

void SceneSurfaceResources::Resolve(GLuint source_framebuffer, GLuint output_depth)
{
    if (!NeedsResolve() || !velocity_texture || (velocity_resolve_valid && object_id_resolve_valid)) return;
    SampleResolveScope scope;
    glBindFramebuffer(GL_READ_FRAMEBUFFER,source_framebuffer);
    GLint depth = 0, type = 0;
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,&type);
    glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,&depth);
    if (type != GL_TEXTURE || depth == 0) Error("Motion resolve requires the scene's multisample depth texture");
    if (!resolve_shader.Handle()) {
        extern const char* blitVertexSrc;
        const bool dynamic_samples = FindArg("-capture-frame") && FindArg("-scene-dynamic-samples-reference");
        const auto fragment = d3scene::sampleResolveGlsl(dynamic_samples ? 0 : samples)+
            (samples >= 2 ? "\n#define MULTISAMPLE\n" : "\n")+R"GLSL(
#ifdef MULTISAMPLE
uniform sampler2DMS source_depth, source_velocity;
uniform usampler2DMS source_identity;
#else
uniform sampler2D source_depth, source_velocity;
uniform usampler2D source_identity;
#endif
uniform int read_scale;
layout(location=0) out vec4 velocity;
layout(location=1) out uint identity;
void main() {
    // Match a nearest logical-resolution depth blit: select the central raster
    // texel, then select ONE nearest MSAA surface for all categorical fields.
    ivec2 pixel = ivec2(gl_FragCoord.xy*float(read_scale));
#ifdef MULTISAMPLE
    float nearest;
    int selected = nearestDepthSample(source_depth,pixel,nearest);
#else
    int selected = 0;
#endif
    velocity = texelFetch(source_velocity,pixel,selected);
    identity = texelFetch(source_identity,pixel,selected).r;
#ifdef MULTISAMPLE
    gl_FragDepth = nearest;
#else
    gl_FragDepth = texelFetch(source_depth,pixel,selected).r;
#endif
}
)GLSL";
        resolve_shader.AttachSource(blitVertexSrc,fragment.c_str());
    }
    resolve_shader.Use();
    glUniform1i(resolve_shader.FindUniform("source_depth"),0);
    glUniform1i(resolve_shader.FindUniform("source_velocity"),1);
    glUniform1i(resolve_shader.FindUniform("source_identity"),2);
    glUniform1i(resolve_shader.FindUniform("read_scale"),read_scale);
    const GLenum texture_type = samples >= 2 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
    glActiveTexture(GL_TEXTURE0); glBindTexture(texture_type,depth);
    glActiveTexture(GL_TEXTURE1); glBindTexture(texture_type,velocity_texture);
    glActiveTexture(GL_TEXTURE2); glBindTexture(texture_type,object_id_texture);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,resolve_framebuffer);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,output_depth,0);
    if (output_depth) { glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); glDepthMask(GL_TRUE); }
    const GLenum targets[2] = {GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2,targets);
    if (glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) Error("Motion sample product is incomplete");
    glViewport(0,0,ReadWidth(),ReadHeight());
    glDrawArrays(GL_TRIANGLES,0,3); rend_RecordDrawCall(RENDERER_DRAW_CALL_POSTPROCESS);
    velocity_resolve_valid = object_id_resolve_valid = true;
}

GLuint SceneSurfaceResources::TextureForRead(GLuint source_framebuffer)
{
    if (!velocity_texture) return 0;
    Resolve(source_framebuffer);
    return NeedsResolve() ? resolved_texture : velocity_texture;
}

GLuint SceneSurfaceResources::ObjectIdTextureForRead(GLuint source_framebuffer)
{
    if (!object_id_texture) return 0;
    Resolve(source_framebuffer);
    return NeedsResolve() ? object_id_resolved_texture : object_id_texture;
}

void GL_VerifySceneSampleResolve()
{
    SampleResolveScope scope;
    GLint blend_src_rgb, blend_dst_rgb, blend_src_alpha, blend_dst_alpha, blend_rgb, blend_alpha;
    glGetIntegeri_v(GL_BLEND_SRC_RGB,0,&blend_src_rgb); glGetIntegeri_v(GL_BLEND_DST_RGB,0,&blend_dst_rgb);
    glGetIntegeri_v(GL_BLEND_SRC_ALPHA,0,&blend_src_alpha); glGetIntegeri_v(GL_BLEND_DST_ALPHA,0,&blend_dst_alpha);
    glGetIntegeri_v(GL_BLEND_EQUATION_RGB,0,&blend_rgb); glGetIntegeri_v(GL_BLEND_EQUATION_ALPHA,0,&blend_alpha);
    const auto blend3 = glIsEnabledi(GL_BLEND,3);
    GLboolean mask3[4]; glGetBooleani_v(GL_COLOR_WRITEMASK,3,mask3);
    const auto sample_shading = glIsEnabled(GL_SAMPLE_SHADING);
    const auto multisample = glIsEnabled(GL_MULTISAMPLE);
    GLfloat minimum; glGetFloatv(GL_MIN_SAMPLE_SHADING_VALUE,&minimum);
    Framebuffer target;
    target.Update(1,1,4);
    if (target.Samples() < 2) Error("Scene sample test requires multisample storage");
    SceneSurfaceResources motion;
    motion.Update(1,1,target.Samples());
    motion.AttachToFramebuffer(target.Handle());
    glDisablei(GL_BLEND,3); glColorMaski(3,GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    const GLenum outputs[5] = {GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1,GL_NONE,GL_NONE,GL_COLOR_ATTACHMENT4};
    glDrawBuffers(5,outputs);
    glViewport(0,0,1,1);
    glEnable(GL_MULTISAMPLE); glEnable(GL_SAMPLE_SHADING); glMinSampleShading(1);
    glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glDepthFunc(GL_ALWAYS);
    extern const char* blitVertexSrc;
    ShaderProgram shader;
    shader.AttachSource(blitVertexSrc,R"GLSL(#version 450 core
layout(location=0) out vec4 color;
layout(location=1) out vec4 velocity;
layout(location=4) out uint identity;
void main() {
    int sample_index = gl_SampleID;
    gl_FragDepth = sample_index == 1 || sample_index == 2 ? .2 : .8;
    color = vec4(2,.5,.125,1);
    velocity = vec4(sample_index,10+sample_index,sample_index == 1 ? 1 : 0,(sample_index+2)/255.0);
    identity = uint(100+sample_index);
}
)GLSL");
    shader.Use(); glBindVertexArray(GL_GetFramebufferVAO());
    glDrawArrays(GL_TRIANGLES,0,3);
    target.MarkAllDirty(); motion.MarkDirty();
    target.DepthTextureForRead();
    float resolved_depth = 0;
    glReadPixels(0,0,1,1,GL_DEPTH_COMPONENT,GL_FLOAT,&resolved_depth);
    target.ColorTextureForRead();
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    float radiance[4] = {};
    glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,radiance);
    if (radiance[0] != 2 || radiance[1] != .5f || radiance[2] != .125f)
        Error("Scene radiance was clipped or corrupted by MSAA resolve: %g,%g,%g",radiance[0],radiance[1],radiance[2]);
    motion.Resolve(target.Handle());
    glBindFramebuffer(GL_READ_FRAMEBUFFER,motion.resolve_framebuffer);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    float velocity[4] = {};
    glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,velocity);
    glReadBuffer(GL_COLOR_ATTACHMENT1);
    GLuint identity = 0;
    glReadPixels(0,0,1,1,GL_RED_INTEGER,GL_UNSIGNED_INT,&identity);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    if (fabsf(resolved_depth-.2f) > .00001f || velocity[0] != 1 || velocity[1] != 11 || velocity[2] != 1 ||
        int(velocity[3]*255+.5f) != 3 || identity != 101)
        Error("Scene sample resolve mixed surfaces: depth=%g velocity=%g,%g identity=%u",resolved_depth,velocity[0],velocity[1],identity);
    motion.WriteStationaryRectangle({0,0,1,1});
    motion.Resolve(target.Handle());
    glBindFramebuffer(GL_READ_FRAMEBUFFER,motion.resolve_framebuffer);
    glReadBuffer(GL_COLOR_ATTACHMENT0); glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,velocity);
    glReadBuffer(GL_COLOR_ATTACHMENT1); glReadPixels(0,0,1,1,GL_RED_INTEGER,GL_UNSIGNED_INT,&identity);
    if (velocity[0] != 0 || velocity[1] != 0 || velocity[2] != 1 || identity != 0)
        Error("Multisample stationary layer lost explicit velocity validity");
    // The AO prepass has an independent logical-resolution target, not an
    // attachment borrowed from the supersampled color framebuffer.
    SceneSurfaceResources logical;
    Framebuffer logical_depth;
    logical.Update(2,2,0); logical_depth.Update(2,2,0);
    logical.PrepareSurfaceTarget(logical_depth.DepthTextureRaw());
    const GLenum logical_outputs[5] = {GL_NONE,GL_COLOR_ATTACHMENT1,GL_NONE,GL_NONE,GL_COLOR_ATTACHMENT4};
    glDrawBuffers(5,logical_outputs);
    glViewport(0,0,2,2); glDisable(GL_MULTISAMPLE);
    glEnable(GL_DEPTH_TEST); glDepthFunc(GL_ALWAYS); glDepthMask(GL_TRUE);
    shader.Use(); glDrawArrays(GL_TRIANGLES,0,3);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,logical.surface_framebuffer);
    glReadBuffer(GL_COLOR_ATTACHMENT1); glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,velocity);
    glReadBuffer(GL_COLOR_ATTACHMENT4); glReadPixels(0,0,1,1,GL_RED_INTEGER,GL_UNSIGNED_INT,&identity);
    glReadPixels(0,0,1,1,GL_DEPTH_COMPONENT,GL_FLOAT,&resolved_depth);
    if (fabsf(resolved_depth-.8f) > .00001f || velocity[1] != 10 || identity != 100 || logical.ReadWidth() != 2)
        Error("Logical surface prepass lost its owned depth/motion/identity");
    logical.WriteStationaryRectangle({1,0,1,1});
    glBindFramebuffer(GL_READ_FRAMEBUFFER,logical.surface_framebuffer);
    glReadBuffer(GL_COLOR_ATTACHMENT1); glReadPixels(1,0,1,1,GL_RGBA,GL_FLOAT,velocity);
    glReadBuffer(GL_COLOR_ATTACHMENT4); glReadPixels(1,0,1,1,GL_RED_INTEGER,GL_UNSIGNED_INT,&identity);
    if (velocity[0] != 0 || velocity[1] != 0 || velocity[2] != 1 || identity != 0)
        Error("Logical stationary layer lost explicit velocity validity");
    glReadBuffer(GL_COLOR_ATTACHMENT1); glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,velocity);
    if (velocity[1] != 10) Error("Stationary layer changed motion outside its rectangle");
    logical.Destroy(); logical_depth.Destroy();
    shader.Destroy(); motion.Destroy(); target.Destroy();
    Framebuffer storage_a,storage_b;
    storage_a.Update(1,1,0); storage_b.Update(2,1,0);
    const GLuint first_storage = storage_a.Handle(), second_storage = storage_b.Handle();
    glBindFramebuffer(GL_FRAMEBUFFER,storage_a.Handle()); glDrawBuffer(GL_COLOR_ATTACHMENT0);
    const float stored_color[4] = {2,.25f,.5f,1};
    glClearBufferfv(GL_COLOR,0,stored_color);
    storage_a.SwapStorage(storage_b);
    if (storage_a.Handle() != second_storage || storage_b.Handle() != first_storage ||
        storage_a.Width() != 2 || storage_b.Width() != 1)
        Error("Compositor storage swap lost resource identity or dimensions");
    storage_b.ColorTextureForRead(); glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,radiance);
    if (radiance[0] != 2 || radiance[1] != .25f || radiance[2] != .5f || radiance[3] != 1)
        Error("Compositor storage swap corrupted radiance");
    storage_b.Destroy();
    if (!glIsFramebuffer(storage_a.Handle())) Error("Compositor storage swap aliased ownership");
    storage_a.Destroy();
    storage_a.Update(1,1,0,GL_RGBA8); storage_b.Update(2,1,0,GL_RGBA8);
    if (storage_a.SwapColorStorage(storage_b)) Error("Color ownership accepted incompatible extents");
    storage_b.Update(1,1,0,GL_RGBA8);
    const GLuint color_owner_a=storage_a.Handle(),color_owner_b=storage_b.Handle();
    const float color_a[4]={1,0,0,1},color_b[4]={0,0,1,1};
    const float depth_a=.25f,depth_b=.75f;
    glBindFramebuffer(GL_FRAMEBUFFER,color_owner_a);
    glClearBufferfv(GL_COLOR,0,color_a); glClearBufferfv(GL_DEPTH,0,&depth_a);
    glBindFramebuffer(GL_FRAMEBUFFER,color_owner_b);
    glClearBufferfv(GL_COLOR,0,color_b); glClearBufferfv(GL_DEPTH,0,&depth_b);
    if (!storage_a.SwapColorStorage(storage_b) || storage_a.Handle()!=color_owner_a ||
        storage_b.Handle()!=color_owner_b) Error("Color transfer moved framebuffer ownership");
    float color_depth=0;
    glBindFramebuffer(GL_READ_FRAMEBUFFER,color_owner_a); glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,radiance);
    glReadPixels(0,0,1,1,GL_DEPTH_COMPONENT,GL_FLOAT,&color_depth);
    if (radiance[0]!=0 || radiance[2]!=1 || color_depth!=depth_a)
        Error("Color transfer changed scene depth or lost display color");
    glBindFramebuffer(GL_READ_FRAMEBUFFER,color_owner_b); glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,radiance);
    glReadPixels(0,0,1,1,GL_DEPTH_COMPONENT,GL_FLOAT,&color_depth);
    if (radiance[0]!=1 || radiance[2]!=0 || color_depth!=depth_b)
        Error("Color transfer changed destination depth or lost scene color");
    storage_a.Destroy();
    if (!glIsTexture(storage_b.ColorTextureRaw())) Error("Color transfer aliased texture ownership");
    storage_b.Destroy();
    glBlendFuncSeparatei(0,blend_src_rgb,blend_dst_rgb,blend_src_alpha,blend_dst_alpha);
    glBlendEquationSeparatei(0,blend_rgb,blend_alpha);
    if (blend3) glEnablei(GL_BLEND,3); else glDisablei(GL_BLEND,3);
    glColorMaski(3,mask3[0],mask3[1],mask3[2],mask3[3]);
    glMinSampleShading(minimum);
    GL_SetEnabledState(GL_SAMPLE_SHADING,sample_shading); GL_SetEnabledState(GL_MULTISAMPLE,multisample);
    AutomatedCaptureLog("scene sample resolve verified: nearest sample=1 depth=0.2 velocity=1,11 validity=1 class=3 identity=101");
    AutomatedCaptureLog("scene radiance resolve verified: unclipped RGB=2,0.5,0.125");
    AutomatedCaptureLog("scene logical surface prepass verified: owned depth, motion and identity");
    AutomatedCaptureLog("scene stationary layers verified: multisample and independent logical metadata, bounded rectangle, no fake identity");
    AutomatedCaptureLog("scene compositor storage verified: identity, extent, radiance and independent destruction");
}

void PostProtectionMaskResources::Update(uint32_t new_width, uint32_t new_height, uint32_t msaa_samples)
{
	if (new_width == 0 || new_height == 0)
	{
		Destroy();
		return;
	}

	msaa_samples = GL_GetSupportedMsaaSamples(msaa_samples);
	if (width == new_width && height == new_height && samples == msaa_samples && mask_texture != 0)
		return;

	Destroy();

	width = new_width;
	height = new_height;
	samples = msaa_samples;
	msaa_renderbuffer_storage = samples >= 2;
	// Keep a capture-only storage reference without changing the scalar contract.
	const GLenum mask_format = FindArg("-capture-frame") && FindArg("-scene-mask-rgba-reference") ? GL_RGBA8 : GL_R8;

	if (samples >= 2)
	{
		glGenRenderbuffers(1, &mask_texture);
		glBindRenderbuffer(GL_RENDERBUFFER, mask_texture);
		glRenderbufferStorageMultisample(GL_RENDERBUFFER, samples, mask_format, width, height);
	}
	else
	{
		glGenTextures(1, &mask_texture);
		glBindTexture(GL_TEXTURE_2D, mask_texture);
		glTexImage2D(GL_TEXTURE_2D, 0, mask_format, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	}

	if (samples >= 2)
	{
		glGenTextures(1, &resolved_texture);
		glBindTexture(GL_TEXTURE_2D, resolved_texture);
		glTexImage2D(GL_TEXTURE_2D, 0, mask_format, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glGenFramebuffers(1, &resolve_framebuffer);
		glBindFramebuffer(GL_FRAMEBUFFER, resolve_framebuffer);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, resolved_texture, 0);
		glDrawBuffer(GL_COLOR_ATTACHMENT0);
		glReadBuffer(GL_COLOR_ATTACHMENT0);
	}

	rend_ClearBoundTextures();
}

void PostProtectionMaskResources::Destroy()
{
	glDeleteFramebuffers(1, &resolve_framebuffer);
	if (msaa_renderbuffer_storage)
		glDeleteRenderbuffers(1, &mask_texture);
	else
		glDeleteTextures(1, &mask_texture);
	glDeleteTextures(1, &resolved_texture);
	mask_texture = 0;
	resolved_texture = 0;
	resolve_framebuffer = 0;
	width = height = samples = 0;
	msaa_renderbuffer_storage = false;
	resolve_valid = false;
}

void PostProtectionMaskResources::AttachToFramebuffer(GLuint framebuffer)
{
	// Zero explicitly detaches the old image when the consumer is disabled.
	glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
	if (msaa_renderbuffer_storage)
		glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_RENDERBUFFER, mask_texture);
	else
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, mask_texture, 0);
	UseSceneDrawBuffers(framebuffer);

	GLenum fbstatus = glCheckFramebufferStatus(GL_FRAMEBUFFER);
	if (fbstatus != GL_FRAMEBUFFER_COMPLETE)
	{
		mprintf((0, "PostProtectionMaskResources::AttachToFramebuffer: disabling post protection mask, framebuffer status 0x%x.\n",
			fbstatus));
		if (msaa_renderbuffer_storage)
			glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_RENDERBUFFER, 0);
		else
			glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, 0, 0);
		Destroy();
		glDrawBuffer(GL_COLOR_ATTACHMENT0);
		glReadBuffer(GL_COLOR_ATTACHMENT0);
	}
}

void PostProtectionMaskResources::ClearAttached(GLuint framebuffer)
{
	if (mask_texture == 0)
		return;

	GLint old_draw = 0;
	GLint old_draw_buffer = 0;
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);
	glGetIntegerv(GL_DRAW_BUFFER, &old_draw_buffer);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
	resolve_valid = false;
	GLenum draw_buffer = GL_COLOR_ATTACHMENT2;
	glDrawBuffers(1, &draw_buffer);
	const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	glClearBufferfv(GL_COLOR, 0, zero);
	UseSceneDrawBuffers(framebuffer);

	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw);
	if ((GLuint)old_draw != framebuffer)
		glDrawBuffer(old_draw_buffer);
}

void PostProtectionMaskResources::UseSceneDrawBuffers(GLuint framebuffer, bool include_motion_vectors,
	bool include_motion_object_ids)
{
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
	const GLenum draw_buffers[5] =
	{
		GL_COLOR_ATTACHMENT0,
		static_cast<GLenum>(include_motion_vectors ? GL_COLOR_ATTACHMENT1 : GL_NONE),
		static_cast<GLenum>(mask_texture != 0 ? GL_COLOR_ATTACHMENT2 : GL_NONE),
		GL_NONE,
		static_cast<GLenum>(include_motion_object_ids ? GL_COLOR_ATTACHMENT4 : GL_NONE)
	};
	if (include_motion_object_ids)
		glDrawBuffers(5, draw_buffers);
	else if (mask_texture != 0)
		glDrawBuffers(4, draw_buffers);
	else if (include_motion_vectors)
		glDrawBuffers(2, draw_buffers);
	else
		glDrawBuffer(GL_COLOR_ATTACHMENT0);
	GL_ConfigurePostMaskBlend();
	glColorMaski(2, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void GL_ConfigurePostMaskBlend()
{
	glDisablei(GL_BLEND, 1);
	glBlendEquationi(1, GL_FUNC_ADD);
	glBlendFunci(1, GL_ONE, GL_ZERO);
	glColorMaski(1, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glEnablei(GL_BLEND, 2);
	// Each RGB channel stores independent post-effect coverage.  Compose it as
	// the union of successive translucent layers instead of retaining only the
	// strongest individual layer: src + dst * (1 - src).  The alpha channel is
	// an encoded AO material class rather than coverage, so it remains a direct
	// replacement when writes to that channel are enabled.
	glBlendEquationSeparatei(2, GL_FUNC_ADD, GL_FUNC_ADD);
	glBlendFuncSeparatei(2, GL_ONE, GL_ONE_MINUS_SRC_COLOR, GL_ONE, GL_ZERO);
	glDisablei(GL_BLEND, 3);
	glColorMaski(3, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glDisablei(GL_BLEND, 4);
	glBlendEquationi(4, GL_FUNC_ADD);
	glBlendFunci(4, GL_ONE, GL_ZERO);
	glColorMaski(4, GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

GLuint PostProtectionMaskResources::TextureForRead(GLuint source_framebuffer)
{
	if (mask_texture == 0)
		return 0;

	if (samples < 2)
		return mask_texture;
	if (resolve_valid)
		return resolved_texture;

	GLint old_read = 0, old_draw = 0;
	glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &old_read);
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &old_draw);

	glBindFramebuffer(GL_READ_FRAMEBUFFER, source_framebuffer);
	glReadBuffer(GL_COLOR_ATTACHMENT2);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolve_framebuffer);
	glDrawBuffer(GL_COLOR_ATTACHMENT0);
	glBlitFramebuffer(0, 0, width, height, 0, 0, width, height, GL_COLOR_BUFFER_BIT, GL_NEAREST);
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, old_read);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, old_draw);
	resolve_valid = true;
	return resolved_texture;
}

void Framebuffer::BindForRead()
{
	if (m_samples >= 2)
	{
		SubFramebufferBlit(GL_COLOR_BUFFER_BIT);
		glBindFramebuffer(GL_READ_FRAMEBUFFER, m_subname);
	}
	else
	{
		glBindFramebuffer(GL_READ_FRAMEBUFFER, m_name);
	}
}

GLuint Framebuffer::ColorTextureForRead()
{
	SubFramebufferBlit(GL_COLOR_BUFFER_BIT);
	return ReadsSubColor() ? m_subcolorname : m_colorname;
}

GLuint Framebuffer::DepthTextureForRead()
{
	SubFramebufferBlit(GL_DEPTH_BUFFER_BIT);
	return (m_samples >= 2) ? m_subdepthname : m_depthname;
}

GLuint Framebuffer::ColorTextureRaw() const
{
	return m_colorname;
}

GLuint Framebuffer::DepthTextureRaw() const
{
	return m_depthname;
}

static float ClampBloomSetting(float value)
{
	if (value < 0.0f)
		return 0.0f;
	if (value > 1.0f)
		return 1.0f;
	return value;
}

void BloomResources::InitShaders()
{
	extern const char* blitVertexSrc;
	extern const char* bloomThresholdFragmentSrc;
	extern const char* bloomDownsampleFragmentSrc;
	extern const char* bloomMergeFragmentSrc;
	extern const char* bloomCompositeFragmentSrc;

	std::string threshold_fragment = bloomThresholdFragmentSrc;
	if (FindArg("-capture-frame") && FindArg("-scene-bloom-mask-first-reference"))
		threshold_fragment.insert(threshold_fragment.find('\n')+1,"#define SCENE_BLOOM_MASK_FIRST 1\n");
	thresholdshader.AttachSource(blitVertexSrc,threshold_fragment.c_str());
	thresholdshader.Use();
	GLint threshold_source = thresholdshader.FindUniform("heh");
	GLint threshold_depth = thresholdshader.FindUniform("depth_source");
	GLint threshold_protection_mask = thresholdshader.FindUniform("protection_mask");
	GLint threshold_alpha_occlusion_mask = thresholdshader.FindUniform("alpha_occlusion_mask");
	if (threshold_source != -1)
		glUniform1i(threshold_source, 0);
	if (threshold_depth != -1)
		glUniform1i(threshold_depth, 2);
	if (threshold_protection_mask != -1)
		glUniform1i(threshold_protection_mask, 3);
	if (threshold_alpha_occlusion_mask != -1)
		glUniform1i(threshold_alpha_occlusion_mask, 4);
	threshold_gamma = thresholdshader.FindUniform("gamma");
	threshold_value = thresholdshader.FindUniform("bloom_threshold");
	threshold_past_white = thresholdshader.FindUniform("past_white");
	threshold_shown_range = thresholdshader.FindUniform("shown_range");
	threshold_use_depth_mask = thresholdshader.FindUniform("use_depth_mask");
	threshold_use_protection_mask = thresholdshader.FindUniform("use_protection_mask");
	threshold_use_alpha_occlusion_mask = thresholdshader.FindUniform("use_alpha_occlusion_mask");
	threshold_alpha_occlusion_mask_uv_origin = thresholdshader.FindUniform("alpha_occlusion_mask_uv_origin");
	threshold_alpha_occlusion_mask_uv_scale = thresholdshader.FindUniform("alpha_occlusion_mask_uv_scale");
	if (threshold_gamma == -1 || threshold_value == -1 || threshold_use_depth_mask == -1 ||
		threshold_use_protection_mask == -1 || threshold_use_alpha_occlusion_mask == -1 ||
		threshold_alpha_occlusion_mask_uv_origin == -1 || threshold_alpha_occlusion_mask_uv_scale == -1)
		Error("BloomResources::InitShaders: Failed to find threshold uniforms!");

	downsampleshader.AttachSource(blitVertexSrc, bloomDownsampleFragmentSrc);
	downsampleshader.Use();
	GLint downsample_source = downsampleshader.FindUniform("heh");
	if (downsample_source != -1)
		glUniform1i(downsample_source, 0);

	mergeshader.AttachSource(blitVertexSrc, bloomMergeFragmentSrc);
	mergeshader.Use();
	GLint merge_cur = mergeshader.FindUniform("MergeCur");
	GLint merge_prev = mergeshader.FindUniform("MergePrev");
	if (merge_cur != -1)
		glUniform1i(merge_cur, 0);
	if (merge_prev != -1)
		glUniform1i(merge_prev, 1);
	merge_spread = mergeshader.FindUniform("bloomSpread");
	if (merge_spread == -1)
		Error("BloomResources::InitShaders: Failed to find merge spread uniform!");

	compositeshader.AttachSource(blitVertexSrc, bloomCompositeFragmentSrc);
	compositeshader.Use();
	GLint composite_source = compositeshader.FindUniform("heh");
	GLint composite_bloom = compositeshader.FindUniform("bloom");
	GLint composite_scene_source = compositeshader.FindUniform("scene_source");
	GLint composite_protection_mask = compositeshader.FindUniform("protection_mask");
	if (composite_source != -1)
		glUniform1i(composite_source, 0);
	if (composite_bloom != -1)
		glUniform1i(composite_bloom, 1);
	if (composite_scene_source != -1)
		glUniform1i(composite_scene_source, 2);
	if (composite_protection_mask != -1)
		glUniform1i(composite_protection_mask, 3);
	composite_gamma = compositeshader.FindUniform("gamma");
	composite_dither = compositeshader.FindUniform("dither");
	composite_shown_range = compositeshader.FindUniform("shown_range");
	composite_intensity = compositeshader.FindUniform("bloom_intensity");
	composite_use_alpha_mask = compositeshader.FindUniform("use_alpha_mask");
	composite_use_protection_mask = compositeshader.FindUniform("use_protection_mask");
	composite_uv_origin = compositeshader.FindUniform("uv_origin");
	composite_uv_scale = compositeshader.FindUniform("uv_scale");
	composite_scene_uv_origin = compositeshader.FindUniform("scene_uv_origin");
	composite_scene_uv_scale = compositeshader.FindUniform("scene_uv_scale");
	if (composite_uv_origin != -1)
		glUniform2f(composite_uv_origin, 0.0f, 0.0f);
	if (composite_uv_scale != -1)
		glUniform2f(composite_uv_scale, 1.0f, 1.0f);
	if (composite_scene_uv_origin != -1)
		glUniform2f(composite_scene_uv_origin, 0.0f, 0.0f);
	if (composite_scene_uv_scale != -1)
		glUniform2f(composite_scene_uv_scale, 1.0f, 1.0f);
	if (composite_gamma == -1 || composite_intensity == -1 || composite_use_alpha_mask == -1 ||
		composite_use_protection_mask == -1 ||
		composite_scene_uv_origin == -1 || composite_scene_uv_scale == -1)
		Error("BloomResources::InitShaders: Failed to find composite uniforms!");

	ShaderProgram::ClearBinding();
}

void BloomResources::DestroyShaders()
{
	thresholdshader.Destroy();
	downsampleshader.Destroy();
	mergeshader.Destroy();
	compositeshader.Destroy();
}

void BloomResources::DestroyFramebuffers()
{
	for (int i = 0; i < NUM_BLOOM_FBOS; i++)
		framebuffers[i].Destroy();
}

ColorFramebuffer* BloomResources::Apply(Framebuffer* source, const renderer_preferred_state& pref_state,
	const rendering_state& render_state, float display_gamma, GLuint depth_texture, GLuint protection_mask_texture,
	GLuint alpha_occlusion_mask_texture, float alpha_occlusion_mask_uv_origin_x,
	float alpha_occlusion_mask_uv_origin_y, float alpha_occlusion_mask_uv_scale_x,
	float alpha_occlusion_mask_uv_scale_y)
{
	if (!pref_state.bloom_enabled || source == nullptr)
	{
		if (framebuffers[0].Handle() != 0)
			DestroyFramebuffers();
		return nullptr;
	}

	int source_width = (int)source->Width();
	int source_height = (int)source->Height();
	if (source_width <= 0 || source_height <= 0)
	{
		source_width = render_state.screen_width;
		source_height = render_state.screen_height;
	}
	if (source_width < 16 || source_height < 16)
	{
		if (framebuffers[0].Handle() != 0)
			DestroyFramebuffers();
		return nullptr;
	}
	const int max_downsample_levels = NUM_BLOOM_FBOS / 2;
	int widths[max_downsample_levels] = {};
	int heights[max_downsample_levels] = {};
	int downsample_count = 0;
	int width = source_width / 2;
	int height = source_height / 2;

	while (downsample_count < max_downsample_levels && width >= 8 && height >= 8)
	{
		widths[downsample_count] = width;
		heights[downsample_count] = height;
		downsample_count++;
		width /= 2;
		height /= 2;
	}

	if (downsample_count == 0)
	{
		if (framebuffers[0].Handle() != 0)
			DestroyFramebuffers();
		return nullptr;
	}

	for (int i = 0; i < downsample_count; i++)
		framebuffers[i].Update(widths[i], heights[i], GL_RGBA16F, GL_RGBA, GL_FLOAT);

	int merge_count = downsample_count - 1;
	for (int i = 0; i < merge_count; i++)
	{
		int level = downsample_count - 2 - i;
		framebuffers[downsample_count + i].Update(widths[level], heights[level],
			GL_RGBA16F, GL_RGBA, GL_FLOAT);
	}

	for (int i = downsample_count + merge_count; i < NUM_BLOOM_FBOS; i++)
		framebuffers[i].Destroy();

	thresholdshader.Use();
	glUniform1f(threshold_gamma, display_gamma);
	glUniform1f(threshold_value, ClampBloomSetting(pref_state.bloom_threshold));
	glUniform1f(threshold_past_white, past_white);
	glUniform2f(threshold_shown_range, shown_knee, shown_most);
	glUniform1i(threshold_use_depth_mask, depth_texture != 0);
	glUniform1i(threshold_use_protection_mask, protection_mask_texture != 0);
	glUniform1i(threshold_use_alpha_occlusion_mask, alpha_occlusion_mask_texture != 0);
	glUniform2f(threshold_alpha_occlusion_mask_uv_origin,
		alpha_occlusion_mask_uv_origin_x, alpha_occlusion_mask_uv_origin_y);
	glUniform2f(threshold_alpha_occlusion_mask_uv_scale,
		alpha_occlusion_mask_uv_scale_x, alpha_occlusion_mask_uv_scale_y);
	rend_ClearBoundTextures();
	GL_BindFramebufferTexture(source->ColorTextureForRead(), 0, GL_LINEAR);
	if (depth_texture != 0)
		GL_BindFramebufferTexture(depth_texture, 2, GL_NEAREST);
	if (protection_mask_texture != 0)
		GL_BindFramebufferTexture(protection_mask_texture, 3, GL_NEAREST);
	if (alpha_occlusion_mask_texture != 0)
		GL_BindFramebufferTexture(alpha_occlusion_mask_texture, 4, GL_LINEAR);
	{
		PERF_MARKER_SCOPE("Bloom.Threshold");
		GL_DrawFramebufferQuadNoClear(framebuffers[0].Handle(), 0, 0, widths[0], heights[0]);
	}

	downsampleshader.Use();
	for (int i = 1; i < downsample_count; i++)
	{
		rend_ClearBoundTextures();
		GL_BindFramebufferTexture(framebuffers[i - 1].ColorTextureForRead(), 0, GL_LINEAR);
		{
			PERF_MARKER_SCOPE("Bloom.Downsample");
			GL_DrawFramebufferQuadNoClear(framebuffers[i].Handle(), 0, 0, widths[i], heights[i]);
		}
		downsampleshader.Use();
	}

	float bloom_spread = 0.5f + ClampBloomSetting(pref_state.bloom_spread) * 0.375f;
	int previous_index = downsample_count - 1;
	int output_index = downsample_count;
	for (int level = downsample_count - 2; level >= 0; level--)
	{
		mergeshader.Use();
		glUniform1f(merge_spread, bloom_spread);
		rend_ClearBoundTextures();
		GL_BindFramebufferTexture(framebuffers[level].ColorTextureForRead(), 0, GL_LINEAR);
		GL_BindFramebufferTexture(framebuffers[previous_index].ColorTextureForRead(), 1, GL_LINEAR);
		{
			PERF_MARKER_SCOPE("Bloom.Merge");
			GL_DrawFramebufferQuadNoClear(framebuffers[output_index].Handle(), 0, 0, widths[level], heights[level]);
		}
		previous_index = output_index;
		output_index++;
	}

	return &framebuffers[previous_index];
}
