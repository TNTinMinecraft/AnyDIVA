#ifndef ANYDIVA_SRC_APP_ARCADE_SLIDER_H_
#define ANYDIVA_SRC_APP_ARCADE_SLIDER_H_

#include <cstdint>
#include <filesystem>
#include <vector>

namespace anydiva {

/// 街机控制器由两对摇杆轴传输滑条触点。转换表只读取一次，与 SDL 控制器实例无关。
class ArcadeSlider {
 public:
  /// 读取原始 touch_slider_data.csv。缺失或损坏时仍接受未被摇杆圆形限幅的原始字节。
  bool Load(const std::filesystem::path& root);
  /// 将一组 SDL 有符号轴值还原为该半边滑条的 16 位触点掩码。
  std::uint16_t Contacts(int x, int y) const;

  /// 每只手柄的左右两半各保存一份状态，不能把两只手的触点合并为单个滑动方向。
  struct Half {
    int x{}, y{};
    bool have_x{}, have_y{};
    int center{-1};
    int direction{};
    bool blocked{};

    /// 暂停或失焦后，仍在滑条上的手指必须先离开才能再次触发。
    void Release();
    /// 返回 −1/0/+1 对应左滑、未滑动、右滑。首次接触只记位置。
    int Move(std::uint16_t contacts, bool playing);
  };

 private:
  struct Point {
    int x, y;
    std::uint16_t contacts;
  };

  std::vector<Point> points_;
};

}  // namespace anydiva

#endif  // ANYDIVA_SRC_APP_ARCADE_SLIDER_H_
