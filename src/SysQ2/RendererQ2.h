// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef SYSQ2_RENDERERQ2_H_
#define SYSQ2_RENDERERQ2_H_

#include "HLEGraphics/BaseRenderer.h"

class RendererQ2 : public BaseRenderer
{
public:
	void RestoreRenderStates() override;
	void RenderTriangles(DaedalusVtx *p_vertices, u32 num_vertices, bool disable_zbuffer) override;
	void TexRect(u32 tile_idx, const glm::vec2 &xy0, const glm::vec2 &xy1, TexCoord st0, TexCoord st1) override;
	void TexRectFlip(u32 tile_idx, const glm::vec2 &xy0, const glm::vec2 &xy1, TexCoord st0, TexCoord st1) override;
	void FillRect(const glm::vec2 &xy0, const glm::vec2 &xy1, u32 color) override;
	void Draw2DTexture(f32 x0, f32 y0, f32 x1, f32 y1, f32 u0, f32 v0, f32 u1, f32 v1,
	                   std::shared_ptr<CNativeTexture> texture) override;
	void Draw2DTextureR(f32 x0, f32 y0, f32 x1, f32 y1, f32 x2, f32 y2, f32 x3, f32 y3, f32 s, f32 t,
	                    std::shared_ptr<CNativeTexture> texture) override;

protected:
	void PrepareRenderState(bool disable_zbuffer);
	void DrawQuad(float x0, float y0, float x1, float y1, float depth, const TexCoord uv[4], u32 colour);
};

// The software frame: XRGB8888 colour and 16-bit depth, gQ2Width x gQ2Height.
extern u32 *gQ2Color;
extern u16 *gQ2Depth;
extern int gQ2Width, gQ2Height;
void Q2_AllocateFrameBuffers(int w, int h);
int Q2_TakeTriangleCount();
// Rasterise on one drawing thread (the X2000's second core) or two (both cores, each its
// own 16-row bands). With either, call Q2_RasterFinish() before reading or writing the
// frame outside the renderer.
void Q2_SetThreadedRaster(int workers);   // 0: draw on the emulation thread; 1 or 2 drawing threads
void Q2_RasterFinish();
void Q2_RasterClearColour(u32 xrgb);
void Q2_RasterClearDepth();

#endif
