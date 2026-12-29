//
// Gives a picture's lost units back out of its repair units: a Reed-Solomon
// code on a Cauchy matrix (Bloemer and others, 1995), over the field of 256
// elements with the polynomial 0x11D. PROTOCOL.md, 11.
#pragma once

#include "bytes.h"

namespace Repair {

// What own unit j counts for in repair unit i, of m repair units.
uint8_t Share(int i, int j, int m);

// `units`: the picture's own k, then the repair ones; empty what did not come,
// all others of one length. Fills in the missing own ones; false where too few came.
bool Mend(std::vector<Bytes> &units, size_t k);

} // namespace Repair
