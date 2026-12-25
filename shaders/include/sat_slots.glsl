// A phone's places for the satellites (sat_orbit.comp -DSAT_SLOTS, sat_slots.comp, SatelliteSim::PhoneSlots).
const uint SLOT_JOB   = 0x20000000u;  // upper bits of a place's satellite: it has a shadow job,
const uint SLOT_NEAR  = 0x40000000u;  // it stands near the eye,
const uint SLOT_BEAM  = 0x80000000u;  // its mirror has a beam
const uint SLOT_HAS   = 0xE0000000u;
const uint SLOT_NONE  = 0xFFFFFFFFu;  // nothing there
const uint SLOT_LISTS = 0xFFFFFFFFu;  // pc.padMask0: the jobs' and beams' turn
const uint SLOT_BLOCK = 256u;         // places a thread of sat_slots.comp goes through
