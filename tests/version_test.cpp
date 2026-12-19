#include "game_inventory.h"

#include <cstdlib>

int main() {
#ifdef BULK_REFINE_XBOX_DEBUG
    constexpr bool expected = TEST_REVISION == 4015;
#else
    constexpr bool expected = TEST_REVISION == 4090;
#endif
    const auto image = bulk_refine::CheckImage(GetCurrentProcess());
    // Only the intended version should reach signature checks. A version
    // match alone must never enable inventory access or smithy hooks.
    return image.version_ms == MAKELONG(0, 1) && image.version_ls == TEST_REVISION &&
        (image.base != 0) == expected && !image.supported() ? EXIT_SUCCESS : EXIT_FAILURE;
}
