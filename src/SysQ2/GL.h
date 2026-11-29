// SPDX-License-Identifier: GPL-2.0-or-later
// The few OpenGL calls Daedalus' shared renderer code makes, answered by the
// Q2's software rasteriser (src/SysQ2/RendererQ2.cpp) instead of a GPU.
// Daedalus is built with DAEDALUS_GL so it takes its desktop code paths
// (malloc'd vertex batches, texel 1 in 2-cycle mode, glScissor/glViewport);
// SysGL/GL.h includes this file when DAEDALUS_Q2 is set.
#ifndef SYSQ2_GL_H_
#define SYSQ2_GL_H_

#include "Base/Types.h"

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef unsigned char GLboolean;

#define GL_FALSE 0
#define GL_TRUE 1
#define GL_FRONT 0x0404
#define GL_BACK 0x0405
#define GL_CULL_FACE 0x0B44
#define GL_FOG 0x0B60
#define GL_FOG_START 0x0B63
#define GL_FOG_END 0x0B64
#define GL_FOG_COLOR 0x0B66
#define GL_FLAT 0x1D00
#define GL_SMOOTH 0x1D01
#define GL_PROJECTION 0x1701
#define GL_TEXTURE_2D 0x0DE1
#define GL_RGBA 0x1908
#define GL_UNSIGNED_SHORT_5_5_5_1 0x8034
#define GL_REPEAT 0x2901
#define GL_CLAMP 0x2900
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_MIRRORED_REPEAT 0x8370

void glEnable(GLenum cap);
void glDisable(GLenum cap);
void glCullFace(GLenum mode);
void glShadeModel(GLenum mode);
void glFogf(GLenum pname, GLfloat param);
void glFogfv(GLenum pname, const GLfloat *params);
void glViewport(GLint x, GLint y, GLsizei width, GLsizei height);
void glScissor(GLint x, GLint y, GLsizei width, GLsizei height);
void glTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                  GLint border, GLenum format, GLenum type, const void *pixels);

void sceGuFog(float mn, float mx, u32 col);

enum EGuTextureWrapMode
{
	GU_CLAMP  = GL_CLAMP_TO_EDGE,
	GU_REPEAT = GL_REPEAT,
};

enum EGuMatrixType
{
	GU_PROJECTION = GL_PROJECTION,
};

struct ScePspFMatrix4
{
	float m[16];
};

void sceGuSetMatrix(EGuMatrixType type, const ScePspFMatrix4 *mtx);

#endif // SYSQ2_GL_H_
