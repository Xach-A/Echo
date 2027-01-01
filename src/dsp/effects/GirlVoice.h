// The quick girl voice (GirlVoice.cpp) by itself. The "girl_voice" effect
// (ai/GirlVoiceEffect.h) has it and the realistic one.
#pragma once

#include <memory>

namespace echo {

class Effect;
std::unique_ptr<Effect> makeQuickGirlVoice();

} // namespace echo
