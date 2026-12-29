// Developer utility. Link against diva_core, as for physics_test. From AnyDIVA:
// physics_replay ../Steam_DLC/rom ../divamegamix/physics ../SteamRomLoader/win-x64/audit-physics.csv [new.csv [previous.csv]]
// Use a new output path per run. No renderer, capture, or managed runtime needed.
// Only the first two checks use external references. The last check compares
// native trajectories under alternate time schedules and optionally across builds.
// CSV coordinates are world metres. tick120 is relative to MUSIC_PLAY. Index
// is the flattened PhysicsReport link endpoint (OSG) or grid point (CLS).
// Cross-build deltas are informational. Missing rows or a new order fail the
// comparison because point indices are only meaningful for identical topology.
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

#include "debug/rig_debug.h"
#include "physics/opd.h"
#include "physics/physics_skin.h"
#include "physics/wind.h"
#include "resources/archive.h"

namespace {
using namespace anydiva;
using namespace anydiva::rig;
namespace fs = std::filesystem;

void Require(bool ok, const std::string& message) {
  if (!ok)
    throw std::runtime_error(message);
}

struct Error {
  double squared{}, peak{};
  int count{};

  void Compare(Vec a, Vec b) {
    Vec d = a - b;
    Require(std::isfinite(Length2(d)), "Non-finite position");
    squared += Length2(d);
    peak = std::max(
        peak, double(std::max({std::abs(d.x), std::abs(d.y), std::abs(d.z)})));
    ++count;
  }

  void Print(const char* name) const {
    Require(count > 0, std::string("No samples for ") + name);
    std::cout << "  " << name << " n=" << count << " max_xyz=" << peak
              << " rms_distance=" << std::sqrt(squared / count) << " m\n";
  }
};

void Model(Physics& solver, const Rom& rom, const std::string& set) {
  const auto data =
      ArchiveRead(rom.Local("objset/" + set + ".farc"), set + "_obj.bin");
  physics_detail::SkinReader reader({"", data, 0});
  std::vector<SkinSource> sources;
  for (unsigned i = 0; i < reader.U32(4); ++i)
    sources.push_back({reader.Name(reader.U32(20) + 4 * i), data, i});
  solver.Load(rom, sources);
  Require(solver.NodeCount() != 0, "No physics for " + set);
}

void CheckRecordings(const Rom& rom, const fs::path& audit) {
  // Compare to the *actual* values written by SteamRomLoader/OsageReplayChecks.cs.
  // These are local-space OPD positions, not live world-space joint captures.
  std::map<std::string, Vec> samples;
  const MotionLayer layer{"CMN_MCA00_50_10", 0, 1, 23, 123, "CMN"};
  for (auto [object, n] :
       std::map<std::string, int>{{"mikitm500_atam_atama_00__divskn", 115},
                                  {"lukitm001_joha_outer_01_zzc__divskn", 179},
                                  {"mikitm001_joha_outer_01__divskn", 78}}) {
    auto clip = Opd::Load(rom, layer, object, n);
    Require(bool(clip), "Missing ROM recording " + object);
    for (int i = 0; i < n; ++i)
      for (int f = 0; f < 22; ++f)
        samples.emplace(
            object + "_123_" + std::to_string(i) + "_" + std::to_string(f),
            clip->Tip(i, f));
  }
  std::ifstream input(audit);
  Error diff;
  std::string line;
  while (std::getline(input, line)) {
    if (!line.starts_with("opd_xyz,"))
      continue;
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    std::string label, id, status;
    Vec expected, actual;
    float hit1, hit2, error, tolerance;
    Require(bool(row >> label >> id >> expected.x >> expected.y >> expected.z >>
                 actual.x >> actual.y >> actual.z >> hit1 >> hit2 >> error >>
                 tolerance >> status) &&
                status == "ok",
            "Invalid C# OPD row");
    auto value = samples.extract(id);
    Require(!value.empty(), "Duplicate or unexpected OPD key " + id);
    diff.Compare(value.mapped(), actual);
  }
  Require(input.eof() && samples.empty(),
          "Missing C# OPD audit or incomplete rows");
  diff.Print("C# OPD");
  Require(diff.peak == 0, "C# OPD mismatch");
}

void CheckGrid(const Rom& rom, const fs::path& reference) {
  // The motion has 23 frames, hence a 22-frame OPD period. Two additional
  // synthetic probes in replay.py manually shorten the period to 21.
  Physics solver;
  Model(solver, rom, "lukitm001");
  PhysicsFrame pose;
  pose.layers = {{"CMN_MCA00_50_10", 0, 1, 23, 123, "CMN"}};
  PhysicsReport report;
  std::ifstream input(reference / "cloth" / "replay_nodes.csv");
  std::set<std::pair<double, int>> seen;
  const std::set<double> times{0, .5, 10.25, 21.5};
  std::string line;
  Require(bool(std::getline(input, line)), "Missing replay_nodes.csv");
  if (line.starts_with("\xef\xbb\xbf"))
    line.erase(0, 3);
  Require(
      line.starts_with("frame,limit,row,col,opd_node,anchor,sampled,final,"),
      "Missing or invalid replay_nodes.csv");
  Error diff;
  while (std::getline(input, line)) {
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    double frame;
    int limit, r, c, channel;
    Vec anchor, sampled, final;
    Require(bool(row >> frame >> limit >> r >> c >> channel >> anchor.x >>
                 anchor.y >> anchor.z >> sampled.x >> sampled.y >> sampled.z >>
                 final.x >> final.y >> final.z),
            "Invalid grid row");
    if (limit == 21)
      continue;
    int index = r * 16 + c;
    Require(limit == 22 && times.contains(frame) && r >= 1 && r <= 10 &&
                c >= 0 && c < 16 && channel == index + 3 &&
                seen.emplace(frame, index).second,
            "Invalid grid sample key");
    if (report.points.empty() || pose.layers.front().frame != frame) {
      pose.layers.front().frame = frame;
      pose.skin.clear();
      solver.Sample(0, pose.skin, pose.model, {}, {}, nullptr, pose.layers);
      solver.Inspect(pose, report);
      Require(report.sheets.size() == 1 && report.sheets[0].recorded &&
                  report.points.size() == 176,
              "LUKITM001 did not use OPD");
    }
    diff.Compare(report.points[index], final);
  }
  Require(input.eof() && seen.size() == 640, "Incomplete grid reference");
  diff.Print("CLS replay");
  Require(diff.peak < 2.e-5, "Recorded CLS position mismatch");
}

struct Trace {
  std::ofstream output;
  std::ifstream prior;
  static constexpr auto kHeader = "pv,object,slot,tick120,kind,index,x,y,z";

  Trace(int argc, char** argv) {
    if (argc > 5) {
      prior.open(argv[5]);
      std::string line;
      Require(bool(std::getline(prior, line)) && line == kHeader,
              "Invalid prior trajectory");
    }
    if (argc > 4) {
      Require(!fs::exists(argv[4]), "Choose a new trajectory output path");
      output.exceptions(std::ios::badbit | std::ios::failbit);
      output.open(argv[4]);
      output << kHeader << '\n'
             << std::setprecision(std::numeric_limits<float>::max_digits10);
    }
  }

  void TransformPoint(const std::string& key, Vec value, Error& change,
                      std::string& worst) {
    if (output.is_open())
      output << key << ',' << value.x << ',' << value.y << ',' << value.z
             << '\n';
    if (!prior.is_open())
      return;
    std::string line;
    Require(bool(std::getline(prior, line)) && line.starts_with(key + ","),
            "Prior trajectory diverges at " + key);
    line.erase(0, key.size() + 1);
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream row(line);
    Vec previous;
    Require(bool(row >> previous.x >> previous.y >> previous.z),
            "Invalid previous position at " + key);
    auto peak = change.peak;
    change.Compare(value, previous);
    if (change.peak > peak)
      worst = key;
  }
};

void Playback(const Rom& rom, Trace& trace, int pv, int slot,
              std::string character, std::string set, int middle, size_t links,
              size_t grid_points) {
  const auto* song = rom.Find(pv);
  Require(song && song->Choose(), "Missing PV " + std::to_string(pv));
  const auto timeline = ChartTimeline::Load(song->Choose()->path);
  MotionPlayer player(rom, *song, timeline, slot, character);
  Physics solver;
  Model(solver, rom, set);
  solver.LoadStage(rom, *song, timeline);
  WindTrack wind(rom, *song, timeline);
  std::array<std::string, 201> names;
  std::array<Mat, 201> inverses;
  for (int i = 0; i < 201; ++i) {
    names[i] = player.Name(i);
    for (char& c : names[i])
      if (c >= 'A' && c <= 'Z')
        c += 'a' - 'A';
    inverses[i] = Inverse(player.rest[i]);
  }
  auto history = [&](double t, PhysicsFrame& frame) {
    if (!player.Sample(t))
      return false;
    frame.model = player.model;
    frame.wind = wind.Sample(timeline, slot, t);
    frame.layers = player.layers;
    for (int i = 0; i < 201; ++i) {
      frame.joints[names[i]] = player.world[i];
      frame.skin[names[i]] = Mul(player.world[i], inverses[i]);
    }
    return true;
  };
  PhysicsReport report;
  auto sample = [&](int tick) {
    double t = tick / 120.;
    PhysicsFrame frame;
    Require(history(t, frame),
            "Hidden performer at tick " + std::to_string(tick));
    solver.Sample(t, frame.skin, frame.model, frame.wind, history,
                  &frame.joints, frame.layers);
    solver.Inspect(frame, report);
    Require(report.links.size() == links && report.points.size() == grid_points,
            "Changed topology for " + set);
    std::vector<Vec> values;
    for (auto& link : report.links)
      values.push_back(link.b);
    values.insert(values.end(), report.points.begin(), report.points.end());
    return values;
  };
  // Sample both sides of placement cuts at half-tick resolution. Then seek
  // backwards, restore a checkpoint, and revisit each stored display pose.
  Error paused, seek;
  std::array<Error, 2> change;
  std::array<std::string, 2> worst;
  std::map<int, std::vector<Vec>> continuous;
  auto compare = [&](int tick, Error& diff) {
    auto values = sample(tick);
    const auto& expected = continuous.at(tick);
    Require(values.size() == expected.size(), "Changed topology");
    for (size_t i = 0; i < values.size(); ++i)
      diff.Compare(values[i], expected[i]);
  };
  int contacts = 0, recorded = 0;
  for (int tick = middle - 12; tick <= middle + 12; ++tick) {
    const auto& points = continuous.emplace(tick, sample(tick)).first->second;
    contacts += report.contacts;
    recorded += report.recorded;
    auto prefix = std::to_string(pv) + "," + set + "," + std::to_string(slot) +
                  "," + std::to_string(tick);
    for (size_t i = 0; i < points.size(); ++i) {
      bool grid = i >= report.links.size();
      auto key = prefix + (grid ? ",CLS," : ",OSG,") +
                 std::to_string(grid ? i - report.links.size() : i);
      trace.TransformPoint(key, points[i], change[grid], worst[grid]);
    }
    compare(tick, paused);
  }
  for (int tick = middle + 12; tick >= middle - 12; tick -= 3)
    compare(tick, seek);
  compare(middle + 12, seek);
  solver.Reset();
  compare(middle, seek);
  std::cout << "PV " << pv << " " << set
            << " 25 samples, contact sum=" << contacts
            << " OPD block sum=" << recorded << '\n';
  paused.Print("paused");
  seek.Print("seek");
  for (int k = 0; k < 2; ++k)
    if (change[k].count) {
      change[k].Print(k ? "CLS vs previous build" : "OSG vs previous build");
      if (!worst[k].empty())
        std::cout << "    peak row " << worst[k] << '\n';
    }
  Require(paused.peak == 0 && seek.peak < 1.e-5,
          "Non-repeatable native trajectory");
}
}  // namespace

int main(int argc, char** argv) try {
  Require(argc >= 4 && argc <= 6,
          "physics_replay ROM PHYSICS AUDIT_CSV [NEW_CSV [PRIOR_CSV]]");
  const auto rom = Rom::Open(argv[1]);
  CheckRecordings(rom, argv[3]);
  CheckGrid(rom, argv[2]);
  Trace trace(argc, argv);
  Playback(rom, trace, 45, 0, "MIK", "mikitm047", 1200, 186, 0);
  Playback(rom, trace, 208, 0, "LUK", "lukitm001", 7951, 19, 176);
  Playback(rom, trace, 619, 0, "RIN", "rinitm026", 5207, 38, 448);
  if (trace.output.is_open())
    trace.output.close();
  if (trace.prior.is_open())
    Require(trace.prior.peek() == EOF && !trace.prior.bad(),
            "Unexpected extra trajectory rows");
  return 0;
} catch (const std::exception& e) {
  std::cerr << e.what() << '\n';
  return 1;
}
