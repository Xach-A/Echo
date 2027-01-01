// Echo draws less when its window is hidden behind others.
#include "doctest/doctest.h"

#include "app/WindowCover.h"

using namespace echo;

TEST_CASE("window: hidden only when nothing of it can be seen") {
    const RECT us{100, 100, 900, 700};
    CHECK_FALSE(hiddenBehind(us, {}));
    CHECK(hiddenBehind(us, {{0, 0, 1920, 1080}}));               // a full-screen game
    CHECK(hiddenBehind(us, {{100, 100, 900, 700}}));             // exactly over it
    CHECK_FALSE(hiddenBehind(us, {{100, 100, 899, 700}}));       // one column to see
    CHECK_FALSE(hiddenBehind(us, {{1920, 0, 3840, 1080}}));      // on the other screen
    CHECK(hiddenBehind(us, {{0, 0, 500, 1080}, {500, 0, 1920, 1080}})); // two windows side by side
    CHECK_FALSE(hiddenBehind(us, {{0, 0, 499, 1080}, {500, 0, 1920, 1080}}));
    CHECK_FALSE(hiddenBehind(us, {{0, 0, 1920, 400}, {0, 0, 1920, 500}}));
}
