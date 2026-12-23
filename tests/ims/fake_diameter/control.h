#pragma once

#include <string>
#include <string_view>

#include "tests/ims/fake_diameter/node.h"

namespace gstack::fake_diameter {

// Runs one command line and returns the reply, a JSON object with "ok" and, if that is false,
// "error":
//   peers                                      "peers": connected CSCFs
//   sessions                                   "sessions": id and framed_ip of every AF session
//   asr <session-id> [<abort-cause>]           ASR; the cause defaults to 0, BEARER_RELEASED
//   rtr <private-identity> [<reason-code> [<text>]]
//   answer <AAR|STR|UAR|MAR|SAR|LIR> experimental|result <code>
//   answer <command> normal
//   dpr <peer> [<disconnect-cause>]
//   drop <peer>                                closes the TCP connection
std::string run_command(Node& node, std::string_view line);

}  // namespace gstack::fake_diameter
