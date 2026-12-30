#include "platform/directory_picker.h"

#include <stdexcept>

namespace anydiva::platform {

std::optional<std::filesystem::path> PickRomDirectory(
    const std::filesystem::path&) {
  throw std::runtime_error(
      "--choose-rom is unavailable in this build. "
      "Use --rom PATH or --cpk PATH.");
}

}  // namespace anydiva::platform
