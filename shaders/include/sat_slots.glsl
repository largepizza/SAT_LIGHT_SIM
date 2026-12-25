// A phone's places for the satellites (sat_orbit.comp -DSAT_SLOTS writes them, sat_slots.comp makes the lists).
// Keep in step with SatelliteSim::PhoneSlots (SatelliteSim.h).
const uint SLOT_JOB   = 0x20000000u;  // upper bits of a place's satellite: it has a shadow job,
const uint SLOT_NEAR  = 0x40000000u;  // it stands near the eye,
const uint SLOT_BEAM  = 0x80000000u;  // its mirror has a beam
const uint SLOT_HAS   = 0xE0000000u;
const uint SLOT_NONE  = 0xFFFFFFFFu;  // nothing there
const uint SLOT_JOB_ROOM  = 466944u;  // places whose satellites can have a job
const uint SLOT_BEAM_ROOM = 16384u;   // the first satellites with a mirror, behind them: room for a beam each
const uint SLOT_BLOCK     = 256u;     // places a thread of sat_slots.comp goes through

// Where a satellite's beam waits: in that room, or (one just launched, one of a very large fleet) at its own place, which then
// has no shadow job.
uint slotBeamAt(uint i, uint firstMirror, uint slot)
{
    return i - firstMirror < SLOT_BEAM_ROOM ? SLOT_JOB_ROOM + i - firstMirror : slot;
}
