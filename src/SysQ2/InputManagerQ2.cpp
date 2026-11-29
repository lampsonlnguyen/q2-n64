// SPDX-License-Identifier: GPL-2.0-or-later
// Controller 1 for the game: the frontend (Q2Frontend.cpp) folds the Q2's buttons,
// wheel and touch controls and any Q2 Devices controller into one N64 pad.
#include "Base/Types.h"

#include "Input/InputManager.h"
#include "SysQ2/Q2Frontend.h"
#include "Ultra/ultra_os.h"

namespace
{
class InputManagerQ2 : public CInputManager
{
public:
	u32 GetNumConfigurations() const override { return 1; }
	const char *GetConfigurationName(u32) const override { return "Q2"; }
	const char *GetConfigurationDescription(u32) const override { return "Q2 controls and Q2 Devices controllers"; }
	void SetConfiguration(u32) override {}
	u32 GetConfigurationFromName(const char *) const override { return 0; }
	bool Initialise() override { return true; }
	void Finalise() override {}
	void GetState(OSContPad pPad[4]) override
	{
		for (u32 i = 0; i < 4; ++i)
		{
			pPad[i].button = 0;
			pPad[i].stick_x = 0;
			pPad[i].stick_y = 0;
		}
		Q2_GetN64Pad(&pPad[0].button, &pPad[0].stick_x, &pPad[0].stick_y);
	}
};
} // namespace

template <> bool CSingleton<CInputManager>::Create()
{
	mpInstance = std::make_shared<InputManagerQ2>();
	return mpInstance->Initialise();
}
