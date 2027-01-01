#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest/doctest.h"

#include "ai/GirlVoiceEffect.h"

int main(int argc, char** argv) {
    const echo::ai::GirlVoiceThreads endsLast;
    // No test uses the voice that whoever runs them may have downloaded.
    echo::ai::GirlVoiceEffect::useForTesting(L"C:\\nowhere\\model.safetensors", L"", true);
    return doctest::Context(argc, argv).run();
}
