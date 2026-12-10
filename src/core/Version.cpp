#include "sonoryta/core/Types.hpp"

namespace sonoryta {

VersionInfo version() noexcept {
    return {SONORYTA_VERSION_MAJOR, SONORYTA_VERSION_MINOR, SONORYTA_VERSION_PATCH, SONORYTA_VERSION_STRING,
            SONORYTA_GIT_COMMIT};
}

} // namespace sonoryta
