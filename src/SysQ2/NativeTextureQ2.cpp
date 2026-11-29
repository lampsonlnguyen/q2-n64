// SPDX-License-Identifier: GPL-2.0-or-later
// Textures for the Q2's software rasteriser: the converted texels stay in memory
// (always RGBA8888, as Daedalus' desktop path selects) and RendererQ2 samples them.
// Based on SysGL/Graphics/NativeTextureGL.cpp.
#include "Base/Types.h"
#include "Graphics/NativeTexture.h"
#include "Graphics/NativePixelFormat.h"
#include "Utility/MathUtil.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

static const u32 kPalette4BytesRequired = 16 * sizeof(NativePf8888);
static const u32 kPalette8BytesRequired = 256 * sizeof(NativePf8888);

static u32 GetTextureBlockWidth(u32 dimension, ETextureFormat texture_format)
{
	while (CalcBytesRequired(dimension, texture_format) < 16)
		dimension *= 2;
	return dimension;
}

static inline u32 CorrectDimension(u32 dimension)
{
	return std::max<u32>(GetNextPowerOf2(dimension), 1);
}

std::shared_ptr<CNativeTexture> CNativeTexture::Create(u32 width, u32 height, ETextureFormat texture_format)
{
	return std::make_shared<CNativeTexture>(width, height, texture_format);
}

std::shared_ptr<CNativeTexture> CNativeTexture::CreateFromPng(const std::filesystem::path, ETextureFormat)
{
	return nullptr; // no PNG decoding in the Q2 player (only Daedalus' own UI used it)
}

CNativeTexture::CNativeTexture(u32 w, u32 h, ETextureFormat texture_format)
	: mTextureFormat(texture_format)
	, mWidth(w)
	, mHeight(h)
	, mCorrectedWidth(CorrectDimension(w))
	, mCorrectedHeight(CorrectDimension(h))
	, mTextureBlockWidth(GetTextureBlockWidth(mCorrectedWidth, texture_format))
	, mpData(nullptr)
	, mpPalette(nullptr)
	, mTextureId(1)
{
	size_t data_len = GetBytesRequired();
	mpData = calloc(1, data_len ? data_len : 4);
	if (texture_format == TexFmt_CI4_8888)
		mpPalette = calloc(1, kPalette4BytesRequired);
	else if (texture_format == TexFmt_CI8_8888)
		mpPalette = calloc(1, kPalette8BytesRequired);
}

CNativeTexture::~CNativeTexture()
{
	free(mpData);
	free(mpPalette);
}

bool CNativeTexture::HasData() const { return mpData != nullptr; }

extern void Q2_BindTexture(const CNativeTexture *texture);
void CNativeTexture::InstallTexture() const { Q2_BindTexture(this); }

void CNativeTexture::SetData(void *data, void *palette)
{
	if (data && data != mpData)
		memcpy(mpData, data, GetBytesRequired());
	if (palette && mpPalette)
		memcpy(mpPalette, palette,
		       mTextureFormat == TexFmt_CI4_8888 ? kPalette4BytesRequired : kPalette8BytesRequired);
}

u32 CNativeTexture::GetStride() const { return CalcBytesRequired(mTextureBlockWidth, mTextureFormat); }

u32 CNativeTexture::GetBytesRequired() const { return GetStride() * mCorrectedHeight; }
