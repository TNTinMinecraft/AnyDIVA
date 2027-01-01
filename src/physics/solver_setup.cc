#include <algorithm>
#include <fstream>
#include <limits>
#include <span>
#include <sstream>
#include <stdexcept>

#include "physics/solver_internal.h"
#include "resources/dsc.h"

namespace anydiva::rig {
using namespace solver;

namespace {
// 无权重辅助链没有逆绑定。只从本件装备中唯一、已由蒙皮表绑定的子链反推，
// 不递归借用其他辅助链的推算结果。局部根旋转使用模型原值，不包含 SKP 姿态角。
void RecoverHeadAnchor(Chain& parent, std::span<const Chain> object) {
  Node* match = nullptr;
  Mat rest{};
  for (const auto& child : object) {
    // 此时只有直接拥有逆绑定并且已执行 Prepare 的头部链设置了 head。
    if (!child.head || child.nodes.empty() || child.anchor.empty() ||
        child.external == parent.external || !Usable(child.nodes.front().rest))
      continue;
    // 与 Resolve 的解析顺序相同。关节名表示原点，链尾名表示沿末节 X 轴推进一段。
    auto node =
        std::find_if(parent.nodes.begin(), parent.nodes.end(),
                     [&](const Node& n) { return n.name == child.anchor; });
    const bool end = node == parent.nodes.end();
    if (end && child.anchor != parent.name)
      continue;
    if (match)
      return;
    match = end ? &parent.nodes.back() : &*node;
    const auto& root = child.nodes.front();
    rest = Mul(root.rest, Inverse(Mul(child.local, root.rotation)));
    if (end)
      rest = Shifted(rest, -match->span);
  }
  if (match && Usable(rest))
    match->rest = rest;
}
}  // namespace

// 裙摆等挂点可能在多件装备里重名。链的绑定优先查当前对象，公共表保留首个绑定。
PhysicsPose Physics::Impl::ReadPalette(const SkinReader& r) {
  PhysicsPose local;
  std::size_t bone_count = r.U32(r.skin + 16),
              inverse_binds = r.U32(r.skin + 4), names = r.U32(r.skin + 8);
  r.Require(bone_count <= 65536, "Invalid skin joint count");
  r.Check(inverse_binds, bone_count, 64);
  r.Check(names, bone_count, 4);
  for (std::size_t j = 0; j < bone_count; ++j) {
    auto key = r.Name(names + j * 4);
    if (key.empty())
      continue;
    auto bind = Inverse(r.Matrix(inverse_binds + j * 64));
    local[key] = bind;
    binds.try_emplace(key, bind);
  }
  return local;
}

// 同级链间的限距约束由符号名连接。全部链加载后再解析成全局粒子序号。
Physics::Impl::SiblingTable Physics::Impl::ReadSiblings(const SkinReader& r) {
  SiblingTable siblings;
  if (std::size_t entry = r.U32(r.extra + 32)) {
    for (unsigned j = 0; j < 65536; ++j, entry += 12) {
      auto key = r.Symbol(entry);
      if (key.empty())
        break;
      siblings[key] = {r.Symbol(entry + 4), r.Number(entry + 8)};
    }
  }
  return siblings;
}

// 读取一条 OSG 的静止段长、初始旋转及同级约束。调用方已检查节点表范围。
void Physics::Impl::ReadNodes(Chain& c, const SkinReader& r, std::size_t block,
                              std::size_t node_table, unsigned first,
                              unsigned size, const PhysicsPose& local,
                              const SiblingTable& siblings) {
  std::size_t angles = r.U32(block + 56);
  if (angles && !r.U32(angles))
    angles = 0;
  c.nodes.resize(size);
  for (unsigned k = 0; k < size; ++k) {
    auto& n = c.nodes[k];
    std::size_t at = node_table + 12 * (first + k);
    n.name = r.Symbol(at);
    n.span = std::clamp(r.Number(at + 4), .0001f, 1.5f);
    n.rotation =
        angles ? Rotation(r.ReadVector(angles + 20 * k + 8)) : Identity();
    n.rest = Deformation(local, n.name, Mat{});
    if (auto it = siblings.find(n.name); it != siblings.end()) {
      n.sibling_name = it->second.first;
      n.spacing = it->second.second;
    }
  }
}

// 以装备为单位建立 OSG 和 CLS 通道。OPD 把所有 OSG 排在前面，随后是各布片
// 去掉固定首行后的节点，因此要等该装备全部块读完才能确定 CLS 的最终偏移。
void Physics::Impl::Read(const Rom& rom,
                         const std::vector<SkinSource>& sources) {
  resources.root = rom.root;
  OsageGroups groups(rom);
  std::size_t nodes = 0, cloth_points = 0;
  for (const auto& src : sources) {
    const auto uid = Lower(src.name);
    SkinReader r(src);
    r.Require(!uid.empty() && uid == r.Name(r.U32(20) + 4 * src.index),
              "Unexpected object UID");
    if (!r.skin)
      continue;
    PhysicsPose local = ReadPalette(r);
    if (!r.extra)
      continue;
    auto source = objects.size();
    auto& object = objects.emplace_back();
    object.object = uid;
    int strand_channels = 0, cloth_channels = 0;
    auto start_grid = sheets.size();
    Parameters params;
    if (uid.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") ==
        uid.npos)
      params.Read(rom.Local("skin_param/ext_skp_" + uid + ".txt"));
    auto siblings = ReadSiblings(r);
    auto count = r.U32(r.extra + 4);
    std::size_t node_table = r.U32(r.extra + 12), entry = r.U32(r.extra + 20);
    r.Require(count <= 65536, "Invalid strand node count");
    r.Check(node_table, count, 12);
    if (!entry)
      continue;
    const auto start_chain = chains.size();
    const auto start_node = nodes;
    const bool head = uid.find("_atam_") != std::string::npos;
    std::vector<std::size_t> unbound;
    for (unsigned j = 0;; ++j, entry += 8) {
      r.Require(j < 16384, "Missing skin block terminator");
      std::size_t block = r.U32(entry + 4);
      if (!block)
        break;
      auto tag = r.Name(entry);
      if (tag == "cls") {
        auto& grid = sheets.emplace_back();
        auto [front, back] = grid.Read(r, block, uid, params);
        grid.source = source;
        // 592CA1 按布片名将发型槽中的指定根改归外衣组。
        grid.follow_group = groups.Bind(uid, grid.name, src.costume_slot).follow;
        grid.track_offset = cloth_channels;
        cloth_channels += int(grid.points.size()) - grid.width;
        cloth_points += grid.points.size();
        r.Require(sheets.size() <= 256 && cloth_points <= 131072,
                  "Too many cloth points");
        cloth[uid + "/" + r.Name(block)] = std::move(front);
        if (!back.points.empty())
          cloth[uid + "/" + r.Name(block + 4)] = std::move(back);
      }
      if (tag != "osg")
        continue;
      auto first = r.U32(block + 40), size = r.U32(block + 44);
      if (!size || size > 256)
        continue;
      r.Require(first <= count && size <= count - first,
                "Invalid OSG node range");
      Chain c;
      c.object = uid;
      c.external = r.Symbol(block + 48);
      if (c.external.empty())
        continue;
      c.source = source;
      c.track_offset = strand_channels;
      const auto binding = groups.Bind(uid, c.external, src.costume_slot);
      c.group = binding.force;
      c.follow_group = binding.follow;
      strand_channels += int(size);
      c.name = r.Symbol(block + 52);
      c.anchor = r.Name(block);
      c.reference = Deformation(local, c.anchor, Mat{});
      Mat root = Mul(Translate(r.ReadVector(block + 4)),
                     Rotation(r.ReadVector(block + 16)));
      ReadNodes(c, r, block, node_table, first, size, local, siblings);
      if (head && std::none_of(c.nodes.begin(), c.nodes.end(),
                               [](const Node& n) { return Usable(n.rest); })) {
        // 子链在文件中可能后出现。暂存原始帧，保留这条链在 OPD 中的既有位置。
        c.local = root;
        unbound.push_back(chains.size());
      } else {
        c.Prepare(root, params);
        if (c.nodes.empty())
          continue;
      }
      c.first = int(nodes);
      nodes += c.nodes.size();
      r.Require(nodes <= 65536 && chains.size() < 4096,
                "Too many strand particles");
      chains.push_back(std::move(c));
    }
    if (!unbound.empty()) {
      // 先收齐所有可验证的挂点，再调用 Prepare。该函数会补齐余下的节点并丢弃无解链。
      const auto members = std::span<const Chain>(chains).subspan(start_chain);
      for (auto index : unbound)
        RecoverHeadAnchor(chains[index], members);
      for (auto index : unbound)
        chains[index].Prepare(chains[index].local, params);
      chains.erase(
          std::remove_if(chains.begin() + start_chain, chains.end(),
                         [](const Chain& c) { return c.nodes.empty(); }),
          chains.end());
      // 压紧运行时粒子编号。OPD 即使没有可用骨骼也占通道，不随此处重排。
      nodes = start_node;
      for (auto i = start_chain; i < chains.size(); ++i) {
        chains[i].first = int(nodes);
        nodes += chains[i].nodes.size();
      }
    }
    object.count = strand_channels + cloth_channels;
    for (auto i = start_grid; i < sheets.size(); ++i)
      sheets[i].track_offset += strand_channels;
  }
  scratch.resize(nodes);
  Resolve();
  Reset();
}

// 收集碰撞体实际引用的关节。胶囊和椭球的第二端可以绑定到另一关节。
void Physics::Impl::RegisterShapes(const Settings& s) {
  for (auto& shape : s.bodies) {
    if (!shape.a.empty())
      body_joints.try_emplace(shape.a);
    if (!shape.b.empty() && (shape.type == 2 || shape.type == 4))
      body_joints.try_emplace(shape.b);
  }
}

// 子链可以挂在父关节原点或末端。按依赖深度分组，保证同层粒子全部预测后
// 才做同级限距和跨链碰撞。环形依赖无法求解，在加载阶段拒绝。
void Physics::Impl::Resolve() {
  std::unordered_map<std::string, int> nodes, ends, by_name;
  std::vector<int> owner(scratch.size()), parents(chains.size(), -1);
  hair_roots.resize(chains.size());
  child_chains.resize(chains.size());
  for (int i = 0; i < int(chains.size()); ++i) {
    auto& c = chains[i];
    std::string prefix = c.object + "/";
    for (int j = 0; j < int(c.nodes.size()); ++j) {
      auto& n = c.nodes[j];
      nodes[prefix + n.name] = c.first + j;
      owner[c.first + j] = i;
      binds.try_emplace(n.name, n.rest);
    }
    if (!c.name.empty())
      ends[prefix + c.name] = c.first + int(c.nodes.size()) - 1;
    by_name[prefix + c.external] = i;
    if (!c.anchor.empty())
      binds.try_emplace(c.anchor, c.reference);
    RegisterShapes(c.settings);
  }
  for (auto& sheet : sheets)
    RegisterShapes(sheet.settings);
  for (int i = 0; i < int(chains.size()); ++i) {
    auto& c = chains[i];
    std::string prefix = c.object + "/", parent = prefix + c.anchor;
    if (nodes.contains(parent))
      c.parent = nodes.at(parent);
    else if (ends.contains(parent)) {
      c.parent = ends.at(parent);
      c.end_parent = true;
      c.parent_end_span = chains[owner[c.parent]].nodes.back().span;
    }
    if (c.parent >= 0) {
      parents[i] = owner[c.parent];
      // 591D20 按真实挂接关系标记上游。后续动作覆盖复制整条链，
      // 参数重新绑定不会改变父子关系，也不用每轮遍历所有下游骨。
      chains[parents[i]].has_children = true;
      child_chains[parents[i]].push_back(i);
    }
    for (auto& node : c.nodes) {
      auto it = nodes.find(prefix + node.sibling_name);
      if (node.spacing > 0 && it != nodes.end())
        node.sibling = it->second;
    }
    auto other = by_name.find(prefix + c.settings.target);
    if (other != by_name.end())
      c.target = other->second;
  }
  for (int i = 0; i < int(chains.size()); ++i) {
    auto& c = chains[i];
    hair_roots[i] = i;
    for (int n = parents[i]; n >= 0; n = parents[n]) {
      if (++c.depth > int(chains.size()))
        throw std::runtime_error("Circular physics chain");
      hair_roots[i] = n;
    }
    if (int(levels.size()) <= c.depth)
      levels.resize(c.depth + 1);
    levels[c.depth].push_back(i);
    if (c.head) {
      if (int(hair_levels.size()) <= c.depth)
        hair_levels.resize(c.depth + 1);
      hair_levels[c.depth].push_back(i);
    }
    if (c.parent >= 0 || !c.head)
      continue;
    for (std::string side : {"l", "r"})
      if (c.nodes.front().name == "j_tail_" + side + "_000_wj") {
        for (std::string part : {"a", "b"}) {
          auto name = "n_tail_" + side + "_" + part + "_wj_ex";
          auto it = binds.find(name);
          if (it == binds.end())
            continue;
          auto limits = kFreeHinge;
          if (part == "a")
            limits[side == "l" ? 2 : 3] = 0;
          ties.push_back(
              {c.first, name, it->second, Inverse(it->second), limits});
        }
      }
  }
  // 592A34 先完成跨链关联，再按装备汇总全表开关。相邻链即使没有自己的碰撞也受此位影响。
  for (auto& c : chains) {
    LinkChain(c);
    objects[c.source].embedded_full |=
        NeedsFullStages(c.settings.collision, false, !c.links.empty(),
                        c.settings.normal_refs > 0);
  }
  for (auto& c : chains)
    c.settings.route.full = objects[c.source].embedded_full;
  LinkDisplayChains(owner);
}

// 把同一装备内的目标链名和 BOC 邻接记录解析为全局索引。
void Physics::Impl::LinkChain(Chain& c) {
  c.links.clear();
  c.target = -1;
  std::unordered_map<std::string_view, int> peers;
  for (int i = 0; i < int(chains.size()); ++i) {
    auto& other = chains[i];
    if (other.source != c.source)
      continue;
    if (other.external == c.settings.target)
      c.target = i;
    if (!c.settings.links.empty() && other.depth == c.depth)
      peers[other.external] = i;
  }
  // 后一次碰撞使用上一次修正过的端点。同一源节点的多个邻接项必须稳定排序。
  for (const auto& link : c.settings.links) {
    auto it = peers.find(link.target);
    if (it == peers.end())
      continue;
    const auto& other = chains[it->second];
    if (link.start < int(c.nodes.size()) && link.end < int(other.nodes.size()))
      c.links.emplace_back(c.first + link.start, other.first + link.end);
  }
  std::stable_sort(c.links.begin(), c.links.end(),
                   [](auto a, auto b) { return a.first < b.first; });
}

// 19AB9EF0 的动作通用项和按动作登记的 PV 备用项在装载时按装备合并。
// 任一成员命中便以整件为准，不能用下一档的同名根补出缺点的发链。
Physics::Impl::Overrides Physics::Impl::ReadProfile(const std::string& key,
                                                    bool allow_performance) {
  Overrides result;
  for (std::size_t i = 0; i < objects.size(); ++i) {
    auto& object = objects[i];
    if (!object.count)
      continue;
    auto text = ReadSettings(resources, key, object.object);
    if (text.empty() && allow_performance && !performance_key.empty())
      text = ReadSettings(resources, performance_key, object.object);
    if (text.empty())
      continue;
    Parameters params;
    std::istringstream in(text);
    params.Parse(in);
    ChainProfile profile;
    const auto garment_start = result.garments.size();
    bool has_hair = false, full = false;
    for (int j = 0; j < int(chains.size()); ++j) {
      const auto& original = chains[j];
      if (original.source != i)
        continue;
      if (original.head) {
        has_hair = true;
      } else if (!params.data.contains(original.external + ".root.force")) {
        continue;
      }
      auto copy = original;
      copy.Prepare(original.local, params);
      LinkChain(copy);
      // 196D0790 在绑定前汇总整件装备的外部记录 +90。衣料、身体与头发
      // 共用这一规则。点数失配回退的发链仍贡献开关，calc_type 取实际根。
      full |=
          NeedsFullStages(copy.settings.collision, true,
                          !copy.links.empty(), copy.settings.normal_refs > 0);
      if (original.head && params.Number(original.external + ".node.length",
                                         -1) != original.nodes.size())
        continue;
      RegisterShapes(copy.settings);
      auto& records = original.head ? profile : result.garments;
      records.emplace_back(j, std::move(copy));
    }
    // 衣料与身体按片段交换参数。先收齐所有邻链，再把本档的对象开关存入交换表。
    for (auto& record : std::span(result.garments).subspan(garment_start))
      record.second.settings.route.full = full;
    if (has_hair) {
      result.chain_count += int(profile.size());
      // 空数组也占独立编号，区分全部退回内置参数的专用表和完全未命中。
      chain_profiles.push_back(std::move(profile));
      const auto id = static_cast<unsigned>(chain_profiles.size());
      if (full)
        object.full_profiles.push_back(id);
      result.bindings.emplace_back(i, id);
    }
    for (int j = 0; j < int(sheets.size()); ++j) {
      auto& g = sheets[j];
      if (g.source != i || !params.data.contains(g.name + ".root.force"))
        continue;
      auto& settings = result.grids.emplace_back(j, Settings{}).second;
      settings.Read(params, g.name, 0);
      RegisterShapes(settings);
    }
  }
  return result;
}

// 衣料 OSG 与 CLS 同步撤销和安装片段覆盖。头发的缺项保留规则不能让上一段已禁用的
// 袖口碰撞延续到下一段。发束另按每件头部装备最近一次有效的查询结果安装。
void Physics::Impl::SwapSettings(Overrides* changes) {
  if (!changes)
    return;
  // ReadProfile 按装备连续存放。先换完该装备的所有根，再同步未被专用档
  // 覆盖的根。逆向交换时，以同样的顺序还原前一档的整件开关。
  auto remaining = std::span(changes->garments);
  while (!remaining.empty()) {
    const auto source = remaining.front().second.source;
    const bool full = remaining.front().second.settings.route.full;
    do {
      auto& [index, chain] = remaining.front();
      std::swap(chains[index], chain);
      remaining = remaining.subspan(1);
    } while (!remaining.empty() && remaining.front().second.source == source);
    for (auto& chain : chains)
      if (chain.source == source)
        chain.settings.route.full = full;
  }
  for (auto& [index, settings] : changes->grids)
    std::swap(sheets[index].settings, settings);
}

// 19AB9EF0 从高到低查首个命中。这里按反向优先级写入稀疏索引，只在查询结束后安装。
// 若某件装备各档均未命中，196D0732 保留上次有效配置。帧 -1 只查通用项。
void Physics::Impl::BindProfile(const Preset& preset, int frame) {
  current.bindings.resize(objects.size());
  const auto merge = [&](const Overrides& overrides) {
    for (const auto& [source, id] : overrides.bindings)
      current.bindings[source] = id;
  };
  merge(object_defaults);
  merge(preset.defaults);
  if (const auto it = preset.by_start.find(frame); it != preset.by_start.end())
    merge(it->second);
  current.profile_frame = frame;
}

// 先交换回内置参数，再装入选中记录。检查点回跳也走这里，避免沿用未来帧的装备设置。
void Physics::Impl::InstallBindings() {
  installed.resize(objects.size());
  const auto exchange = [&](unsigned id) {
    if (id)
      for (auto& [index, chain] : chain_profiles[id - 1])
        std::swap(chains[index], chain);
  };
  for (std::size_t i = 0; i < installed.size(); ++i) {
    const unsigned next = i < current.bindings.size() ? current.bindings[i] : 0;
    if (installed[i] == next)
      continue;
    exchange(installed[i]);
    exchange(next);
    installed[i] = next;
    // 同步本对象全部根，包括部分失配后仍使用内置参数的链。其他演员和装备不受影响。
    const bool full = objects[i].FullStages(next);
    for (auto& chain : chains)
      if (chain.source == i && chain.head)
        chain.settings.route.full = full;
  }
}

// 选择当前动作的事件、OPD 轨与布片覆盖。相同记录不得重复交换。
void Physics::Impl::Activate(Preset* next, int frame) {
  Overrides* start = nullptr;
  if (next && frame >= 0) {
    auto it = next->by_start.find(frame);
    if (it != next->by_start.end())
      start = &it->second;
  }
  if (active == next && active_start == start)
    return;
  SwapSettings(active_start);
  if (active != next) {
    if (active)
      SwapSettings(&active->defaults);
    active = next;
    if (active)
      SwapSettings(&active->defaults);
  }
  active_start = start;
  SwapSettings(active_start);
}

// 在演员装载阶段按本槽脚本预读。未命中的帧不保留空表，OPD 和 MOTHEAD 仍按动作共享。
void Physics::Impl::PrepareProfiles(const OsageProfiles& plan) {
  Activate(nullptr, -1);
  current.bindings.clear();
  current.profile_name.clear();
  current.profile_start = -2;
  current.profile_frame = -1;
  InstallBindings();
  chain_profiles.clear();
  for (auto& object : objects)
    object.full_profiles.clear();
  presets.clear();
  performance_key = plan.performance;
  object_defaults = ReadProfile({}, false);
  for (const auto& [name, frames] : plan.starts) {
    auto& preset = presets[name];
    preset.defaults = ReadProfile(name, true);
    for (int start : frames) {
      auto specific = ReadProfile(OsageProfiles::MotionKey(name, start), false);
      if (!specific.Empty())
        preset.by_start.emplace(start, std::move(specific));
    }
  }
}

// 绑定动作库时才有确切的 motion_id 和帧数。独立姿态测试也可以不经过舞台装载。
Physics::Impl::Preset& Physics::Impl::GetPreset(const MotionLayer& layer) {
  auto [it, created] = presets.try_emplace(layer.name);
  auto& preset = it->second;
  if (preset.ready)
    return preset;
  if (created)
    preset.defaults = ReadProfile(layer.name, true);
  preset.motion = OsageMotion::Load(resources, layer.set, layer.motion_id);
  // 0x41 的局部帧可以不在 DSC 起始帧表里。只处理当前演员真正用到的片段。
  for (const auto& cue : preset.motion.Preparations()) {
    if (preset.by_start.contains(cue.frame))
      continue;
    auto specific =
        ReadProfile(OsageProfiles::MotionKey(layer.name, cue.frame), false);
    if (!specific.Empty())
      preset.by_start.emplace(cue.frame, std::move(specific));
  }
  preset.tracks.resize(objects.size());
  for (std::size_t i = 0; i < objects.size(); ++i) {
    const auto& object = objects[i];
    if (object.count)
      preset.tracks[i] =
          Opd::Load(resources, layer, object.object, object.count);
  }
  preset.ready = true;
  return preset;
}

// 主层决定参数。某件装备若缺任意动作层的 OPD，该装备整组改用实时解算。
void Physics::Impl::Select(std::span<const MotionLayer> layers, bool advance) {
  std::array<Preset*, 33> list{};
  if (layers.size() > list.size())
    throw std::runtime_error("Too many motion layers");
  for (std::size_t i = 0; i < layers.size(); ++i)
    list[i] = &GetPreset(layers[i]);
  // 仅固定步消费请求。显示子帧可以采样 OPD，但不能改写下一步需要继承的绑定状态。
  if (advance) {
    hair_events = {};
    if (!layers.empty()) {
      const auto& layer = layers.front();
      const auto& preset = *list[0];
      if (current.profile_name != layer.name ||
          current.profile_start != layer.skin_frame ||
          float(layer.frame) < current.external.frame) {
        current.profile_name = layer.name;
        current.profile_start = layer.skin_frame;
        BindProfile(preset, layer.skin_frame);
      }
      // 18961066 取事件自己的整数帧。一次跨过多条指令时逐项选择，未命中不抹除前一项。
      hair_events =
          preset.motion.DuePreparations(current.external, layer.frame);
      for (const auto& cue : hair_events)
        BindProfile(preset, cue.frame);
    } else {
      current.profile_name.clear();
      current.profile_start = -2;
      current.profile_frame = -1;
    }
    InstallBindings();
  }
  Activate(list[0], layers.empty() ? -1 : current.profile_frame);
  SelectBoundContacts(layers.empty() ? -1. : layers.front().frame);
  for (std::size_t i = 0; i < objects.size(); ++i) {
    auto& clips = objects[i].clips;
    clips.clear();
    for (std::size_t j = 0; j < layers.size(); ++j) {
      auto* clip = list[j]->tracks[i].get();
      if (!clip) {
        clips.clear();
        break;
      }
      clips.push_back(clip);
    }
  }
}
}  // namespace anydiva::rig
