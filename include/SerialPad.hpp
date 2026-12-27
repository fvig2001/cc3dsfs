#ifndef __SERIALPAD_HPP
#define __SERIALPAD_HPP

// Talks to an RP2040 which poses as a Wii Classic Controller, over its USB serial port.
//   "C?"  -> "C <0/1> <polls per second>"   (1 = the controller board is polling it)
//   "S <hex mask> <x> <y>"                  whole controller state
//   "DS <0/1>"                              circle pad acts as the D-pad
// POSIX only (Linux, macOS). Elsewhere create_serial_pad() returns nullptr.

#include "InputRedirection.hpp"

namespace ir {
SerialSink *create_serial_pad();
}

#endif
