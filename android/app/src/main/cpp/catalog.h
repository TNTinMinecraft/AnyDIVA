#ifndef ANYDIVA_ANDROID_CATALOG_H_
#define ANYDIVA_ANDROID_CATALOG_H_

#include <memory>
#include <string>

#include "resources/rom.h"

namespace anydiva::android {
struct Catalog {
  std::shared_ptr<const CpkFiles> files;
  Rom rom;
  std::string language, notice;
  int packages{}, dlc_files{};
  bool dlc{};
};

void PickDirectory();
Catalog LoadCatalog(const std::string& language, bool dlc);
}  // namespace anydiva::android

#endif
