#ifndef ANYDIVA_SRC_DEBUG_AUDIT_H_
#define ANYDIVA_SRC_DEBUG_AUDIT_H_

#include <filesystem>
#include <string_view>

namespace anydiva {

struct Rom;

/// 无窗口执行资源、谱面或镜头检查。pv 为零时，单曲检查取首曲，批量检查遍历曲库。
/// branch 为 1 时走普通分支，为 2 时走成功分支。返回进程退出码。
int Audit(const Rom& rom, const std::filesystem::path& output_dir,
          std::string_view action, int pv = 0, int branch = 1);

}  // namespace anydiva

#endif  // ANYDIVA_SRC_DEBUG_AUDIT_H_
