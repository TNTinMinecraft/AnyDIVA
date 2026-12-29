#ifndef ANYDIVA_SRC_ACTORS_MODEL_H_
#define ANYDIVA_SRC_ACTORS_MODEL_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "actors/garment.h"
#include "actors/props.h"
#include "animation/rig_math.h"
#include "physics/physics.h"
#include "scene/scene.h"

namespace anydiva {

struct ModelBone {
  std::string key;
  int id = -1, anchor = -1;
  SceneMatrix inverse_bind = rig::Identity();
};

struct Weight {
  std::array<uint16_t, 4> joint{};
  std::array<float, 4> amount{};
};

struct Part {
  int runtime_part = -1;  ///< PARTS_DISP 对象位置。未映射的衣物只参与批量显隐。
  int edit_blush_id{};  ///< 仅供 EDIT_BLUSH 选中的面部装备使用，普通衣物和道具为零。
  size_t batch{};
  size_t index_count{};
  std::vector<ModelBone> bones;
  std::vector<SceneVertex> rest;
  std::vector<Weight> weights;
  bool transparent{};
  std::vector<SceneMatrix> palette;
  /// 将当前骨骼矩阵应用到绑定姿态，逐顶点写回本批次。alpha 取当前角色可见度。
  void Apply(StageScene&, const std::vector<SceneMatrix>&, float alpha);
};

struct PropGeometry {
  std::vector<Part> parts;
  std::vector<ModelBone> joints;
};
class MotionPlayer;
struct Costume;
struct EditBlushPart;

/// 在一次载入期间独占物件包。演员间只共享不可变贴图，载入完成后由场景持有像素。
class ModelLoader {
  const Rom& rom_;
  StageScene& scene_;
  std::map<uint64_t, int> images_;
  const StageScene* previous_scene_{};
  const std::map<uint64_t, int>* previous_images_{};
  // 旧场景下标反查 ROM 键。键的高位区分 T 恤印花和立方贴图，避免逐材质扫描映射表。
  std::vector<uint64_t> previous_keys_;
  std::vector<size_t>* destinations_{};
  // 先查已准备的图像，再为旧场景中可复用的图像预留空位。负值表示需要实际解码。
  int FindImage(uint64_t key);
  size_t budget_ = 1024ull << 20;
  // 按解码后字节数计量，复用的资源也计入组合后阵容的预算。
  void Reserve(size_t bytes);
  struct Bank;
  struct Selection;
  // 先解析印花与替换表，再按 ROM 纹理键查缓存。缺少可选贴图返回 -1。
  int Texture(const Selection&, std::uint32_t id);
  // 立方体占独立键域，六面解码完成后才登记。
  int CubeTexture(const Selection&, std::uint32_t id);
  // 将新纹理计入限额并登记索引，超限时放弃整次候选装载。
  int StoreImage(std::uint64_t key, SceneImage&& pixels);
  // 把选中的物件拆为可绘制子网格，保留各自的骨骼调色板和纹理映射。
  void Draw(Selection&, std::vector<Part>&, std::vector<ModelBone>* prop_joints,
            const MotionPlayer*, const rig::Physics*, const char* label);

 public:
  /// 借用只读 ROM 与目标场景，二者必须持续到此装载器销毁。
  ModelLoader(const Rom& rom, StageScene& scene) : rom_(rom), scene_(scene) {}

  /// 建立候选阵容的旧资源映射，输入场景、键表和输出映射都由调用方持有。
  void Reuse(const StageScene&, const std::map<uint64_t, int>&,
             std::vector<size_t>&);
  /// 为完整保留的部件登记目标批次，以及它引用的全部材质图像。
  void Retain(const Part&);

  /// 将 ROM 键与最终场景下标移交给演员集合，供下一次试穿反查。
  auto TakeImages() && { return std::move(images_); }

  /// 使用已解析的装备清单装配几何。与测光共用清单，避免切装期间重复读取部件表。
  std::vector<Part> Outfit(const Costume&, const MotionPlayer&, rig::Physics&,
                           GarmentDrivers*,
                           std::span<const EditBlushPart> expressions);

  /// 按完整造型代号读取人体与衣物，绑定原始运动、布料和可选的服装辅助骨。
  std::vector<Part> Outfit(const std::string&, const MotionPlayer&,
                           rig::Physics&, GarmentDrivers* = nullptr,
                           std::span<const EditBlushPart> expressions = {});
  /// 按输入道具轨顺序返回同等数量的几何信息，未找到可绘制部件的结果允许为空。
  std::vector<PropGeometry> Props(const std::vector<PropTrack>&);
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_ACTORS_MODEL_H_
