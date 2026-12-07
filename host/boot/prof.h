// Sampling profiler for hp3_boot. Output: "base <image addr> slide <slide>", followed by
// "g|r pc ret1 ret2 ..." per sample (g = guest thread, r = render thread gl_cs.c).
// Analyze with tools/probe/prof.py and tools/probe/profsplit.py.
#pragma once

// path: output profile file; samples collected from after_s to after_s + for_s seconds (for_s <= 0 -> until exit).
// Call before spawning the guest thread.
void prof_init(const char *path, double after_s, double for_s);
void prof_guest_thread(void);  // call from guest main thread to register it
void prof_dump(void);          // flush profile if not already written
