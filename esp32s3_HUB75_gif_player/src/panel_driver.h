// Picks the HUB75 output driver for the build: DP3364S panels (default) or
// ICN1065 panels (-DDRIVER_ICN1065, see the waveshare_p2 env in platformio.ini).
#pragma once

#if defined(DRIVER_ICN1065)
#include "hub75_icn1065.h"
using PanelDriver = Icn1065Display;
#else
#include "hub75_dp3364s.h"
using PanelDriver = Dp3364sDisplay;
#endif
