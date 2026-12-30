#ifndef ANYDIVA_SRC_PLATFORM_PLATFORM_H_
#define ANYDIVA_SRC_PLATFORM_PLATFORM_H_

#include <cstdio>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace anydiva::platform {

/// Configure the process console for UTF-8 where the host requires it.
void ConfigureConsoleUtf8();

/// Return the process command line as UTF-8 strings on every desktop target.
std::vector<std::string> CommandLineUtf8(int argc, char** argv);

/// Treat CLI arguments and manifest entries as UTF-8 on every host.
inline std::filesystem::path Utf8Path(std::string_view name) {
  return std::filesystem::path(std::u8string(name.begin(), name.end()));
}

/// Locate the directory containing the running executable.
std::filesystem::path ExecutableDirectory(int argc, char** argv);

/// Resolve a path from a named environment variable, preserving native Unicode.
std::filesystem::path EnvironmentPath(std::string_view name);

/// Resolve writable storage without creating it. An embedded host supplies its
/// absolute private directory. Android never writes beside the native library.
std::filesystem::path DataDirectory(const std::filesystem::path& installation,
                                    const std::filesystem::path& supplied = {});

/// Flush a temporary file and atomically replace the destination path.
void FlushFile(std::FILE* file);
void AtomicReplaceFile(const std::filesystem::path& temporary,
                       const std::filesystem::path& destination);

}  // namespace anydiva::platform

#endif  // ANYDIVA_SRC_PLATFORM_PLATFORM_H_
