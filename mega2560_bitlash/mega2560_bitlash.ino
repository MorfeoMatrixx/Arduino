// Mega 2560 PRO: Bitlash interactive shell on USB serial (57600 baud).
#include "bitlash.h"

void setup(void) { initBitlash(57600); }
void loop(void)  { runBitlash(); }   // no delay() in loop
