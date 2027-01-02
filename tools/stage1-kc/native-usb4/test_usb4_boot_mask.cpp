/* Host test: board-default USB4 mask and explicit boot-arg override. */
#include <assert.h>
#include <stdio.h>

#include "X1EUsb4Board.h"
#include "X1EUsb4Reservation.h"

int main()
{
    using namespace x1e_usb4;

#if X1E_MACHINE_ASUS_VIVOBOOK_S15
    assert(kBoardPortMask == 0x3u);
    assert(bootPortMaskOrBoardDefault(0u, false) == 0x3u);
    assert(bootPortMaskOrBoardDefault(0u, true) == 0u);
    assert(bootPortMaskOrBoardDefault(1u, true) == 1u);
    assert(bootPortMaskOrBoardDefault(3u, true) == 3u);
    assert(isValidBoardPortMask(0u) && isValidBoardPortMask(3u));
    assert(!isValidBoardPortMask(4u) && !isValidBoardPortMask(7u));
    assert(isBusReservedForUsb4(0x3u, 2u) && isBusReservedForUsb4(0x3u, 3u));
    assert(!isBusReservedForUsb4(0x3u, 1u));
    puts("PASS ASUS USB4 default mask 0x3 and explicit override");
#else
    assert(kBoardPortMask == 0x7u);
    assert(bootPortMaskOrBoardDefault(0u, false) == 0u);
    assert(bootPortMaskOrBoardDefault(7u, true) == 7u);
    assert(isValidBoardPortMask(7u) && !isValidBoardPortMask(8u));
    puts("PASS upstream USB4 remains opt-in with mask validation");
#endif
    return 0;
}
