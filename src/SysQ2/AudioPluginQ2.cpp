// SPDX-License-Identifier: GPL-2.0-or-later
// N64 audio on the Q2: the audio microcode runs as HLE on the emulation thread, and
// each AI buffer the game hands the DAC goes to ALSA through q2_platform's queue.
// Based on HLEAudio/Plugin/SDL/AudioPluginSDL.cpp.
#include "Base/Types.h"

#include "Core/Memory.h"
#include "Core/RSP_HLE.h"
#include "HLEAudio/AudioPlugin.h"
#include "HLEAudio/HLEAudioInternal.h"
#include "Interface/ConfigOptions.h"
#include "SysQ2/q2_platform.h"
#include "Ultra/ultra_R4300.h"

EAudioPluginMode gAudioPluginEnabled = APM_ENABLED_SYNC;

namespace
{
class AudioPluginQ2 : public CAudioPlugin
{
public:
	bool StartEmulation() override { return true; }
	void StopEmulation() override
	{
		Audio_Reset();
		q2_audio_reset();
	}
	void DacrateChanged(int system_type) override
	{
		const u32 clock = (system_type == ST_NTSC) ? VI_NTSC_CLOCK : VI_PAL_CLOCK;
		const u32 dacrate = Memory_AI_GetRegister(AI_DACRATE_REG);
		q2_audio_set_rate(clock / (dacrate + 1));
	}
	void LenChanged() override
	{
		if (gAudioPluginEnabled == APM_DISABLED) return;
		const u32 address = Memory_AI_GetRegister(AI_DRAM_ADDR_REG) & 0xFFFFFF;
		const u32 length = Memory_AI_GetRegister(AI_LEN_REG);
		if (length == 0 || address + length > gRamSize) return;
		q2_audio_write(reinterpret_cast<const s16 *>(g_pu8RamBase + address), length / 4);
	}
	u32 ReadLength() override { return 0; }
	EProcessResult ProcessAList() override
	{
		Memory_SP_SetRegisterBits(SP_STATUS_REG, SP_STATUS_HALT);
		if (gAudioPluginEnabled != APM_DISABLED) Audio_Ucode();
		return PR_COMPLETED;
	}
};
} // namespace

std::unique_ptr<CAudioPlugin> CreateAudioPlugin() { return std::make_unique<AudioPluginQ2>(); }
