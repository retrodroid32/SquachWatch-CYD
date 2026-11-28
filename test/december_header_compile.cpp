#include "december.h"
using Observe = void (*)(const DetectionEngine&, uint32_t, bool);
static_assert(December::dateAllows(11,26,true,7), "date policy");
Observe observe = &December::observe;
