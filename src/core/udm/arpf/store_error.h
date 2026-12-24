#pragma once

#include "common/result.h"

namespace gstack::core::udm {

// not_found is the only error of the store that callers of the UDM act on. They would take the
// others for something else (udm/api.h): permission_denied, an unreadable key in the database, for
// a wrong SUCI, and invalid_state for another S-CSCF.
inline Error store_error(const Error& error) {
  return error.code == Errc::not_found ? error : Error{Errc::io_error, error.message};
}

}  // namespace gstack::core::udm
