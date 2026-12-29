// Developer-only comparison against the local CLS arithmetic fixtures.
// Usage from AnyDIVA (the third argument is an output file):
//   cloth_reference ../Steam_DLC/rom ../divamegamix/physics/cloth/nodes.csv win-x64/checks/reference-06/cloth.csv
//   cloth_reference --contacts ../Steam_DLC/rom ../divamegamix/physics/collision
// 直接链接正式 CLS 解算器，控制单步输入、地面和初始速度。CSV 为局部算例，不是游戏录帧。
#include <charconv>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

#include "physics/cloth.h"
#include "resources/archive.h"
#include "resources/rom.h"

namespace {
using namespace anydiva::rig;
using namespace anydiva::rig::solver;
namespace fs = std::filesystem;

// Independent inputs to the synthetic motion probes. The CSV records starting
// positions and *output* velocities only. These are the input velocities from
// compare.py, reproducible with NumPy default_rng(39).normal(0,.002,(160,3))
// cast to float32, row-major. No NumPy or Python is required by this utility.
constexpr Vec kVelocities[] = {
    {5.10031095e-05f, 0.000589357282f, 0.000365977641f},
    {-0.00173942395f, -0.00233887206f, 0.000688888598f},
    {0.000860970234f, 0.00380789908f, -0.0012221809f},
    {0.000820575224f, 0.000346854504f, -0.000435387105f},
    {-0.00256931083f, -0.0029493568f, 0.00390508841f},
    {-0.000970238936f, 0.00405715499f, 0.00142753718f},
    {-0.00123327528f, 0.000922739098f, -0.00299822097f},
    {-0.000917476777f, 6.50112925e-05f, 0.000677177741f},
    {-0.000978208147f, -0.00199456699f, -0.00026392829f},
    {0.000262524787f, -0.000696644187f, -0.000226632546f},
    {0.00201990083f, 0.00274135941f, 0.00274873711f},
    {-0.00143811223f, -0.000665494823f, 0.001319192f},
    {0.000884086825f, 0.00325751235f, 6.86538115e-05f},
    {0.00201180321f, -0.000828256307f, -0.00111662189f},
    {-0.000549446908f, 0.0024159716f, -0.00354090193f},
    {-0.00111930736f, -0.00224778196f, -0.00026274813f},
    {0.00168601342f, 0.00114751677f, 0.00108751026f},
    {-0.00261116563f, 0.000840320892f, 0.00295975502f},
    {0.000762586889f, 0.00269980589f, -0.00226787128f},
    {0.000620079634f, 0.00217828294f, -0.000121964418f},
    {-0.00233142939f, -0.00278167636f, -0.00183300907f},
    {-0.000141064433f, -0.00220660027f, -0.0013218699f},
    {-0.00253347168f, -0.00142602832f, -0.000447661063f},
    {-0.000619631493f, -7.73527645e-05f, 0.000861089386f},
    {0.00208023563f, 0.00031408816f, -0.00324046426f},
    {0.00135869032f, -0.00113220408f, 0.00124255521f},
    {-0.000447641825f, 0.00152482372f, 0.000828989083f},
    {-0.00183670491f, 0.00249524019f, -0.00111659511f},
    {-0.000469818799f, 0.00196344289f, -0.00136953127f},
    {0.000413897098f, 0.0023542156f, 0.00108463655f},
    {0.00103961304f, 0.00311475853f, 0.00222479459f},
    {0.000307074457f, -0.00057941163f, -0.0006783274f},
    {-0.000109480738f, 0.00349174463f, -0.00147695572f},
    {0.00138370902f, -0.00163183152f, 0.00260414137f},
    {0.00191166135f, 0.00385791413f, -0.00159693358f},
    {0.000953653478f, 0.00165391515f, -0.00219784165f},
    {-0.000465044082f, -0.00121813128f, 0.0015762588f},
    {-0.00148282782f, -0.000517945737f, 0.000361983955f},
    {0.000963906001f, -0.00111420196f, -0.00176724745f},
    {-0.00057071005f, 0.00128677872f, 0.00147618249f},
    {0.00235677371f, -0.000373810588f, 0.00349855889f},
    {-0.00361714675f, -0.00445543556f, -0.000483265263f},
    {-0.000728186104f, 0.00027104636f, 0.000695479044f},
    {0.00125197775f, 0.00286237127f, -0.000810582656f},
    {0.00102009275f, 0.000500463473f, 7.71558643e-06f},
    {-0.000163742108f, 0.00230139308f, -0.00252149347f},
    {-0.000236518536f, 0.00199401448f, -0.00127704581f},
    {-0.000790663995f, -0.00125431828f, -0.00130546209f},
    {-0.00405215425f, 0.00169738906f, -0.00151083851f},
    {0.000656643824f, 0.000313510856f, -0.000899605919f},
    {-0.000494024483f, -0.00104107929f, 0.0015918978f},
    {-0.00171416206f, -0.000297334947f, 0.00176210911f},
    {-0.00200378383f, 0.00153045694f, -0.00234134076f},
    {0.0010314493f, 0.00247691805f, -0.000674099836f},
    {-0.00165544613f, -0.000965893618f, 0.00244286098f},
    {0.00236842642f, 0.000220786649f, -0.000267594354f},
    {-0.000204196243f, 0.00062575948f, 0.00117385585f},
    {0.000956333068f, -0.000779884285f, -0.00208776072f},
    {-0.00331339054f, 0.00430398015f, 0.00045345226f},
    {0.00016804559f, -0.00188282772f, 0.00021695382f},
    {0.000334955985f, 0.000121732199f, 8.66946357e-05f},
    {0.000629326678f, 0.000199187663f, -0.00151569408f},
    {0.000626752037f, -0.00253468077f, -0.00486564171f},
    {0.00308647775f, -0.00194665778f, -0.00157697278f},
    {0.00318108546f, 0.000525529787f, -0.000279504544f},
    {-0.0014171754f, 0.00080439134f, -0.00282979547f},
    {0.000404021528f, 0.000639598991f, -0.00135897845f},
    {-0.00579246832f, 0.00296276389f, 0.000229007841f},
    {0.00111081277f, 0.00225004042f, 0.000626770663f},
    {0.00393203367f, 0.00138345861f, -0.00119873707f},
    {-0.000180723335f, -0.00203288533f, -0.00012354723f},
    {-0.00403946498f, -0.000790931343f, -0.00135334663f},
    {0.000882492808f, 0.000119776356f, 0.00117786147f},
    {-0.00433969731f, -0.00231023529f, 0.00423478056f},
    {0.00263567409f, 5.01928844e-05f, 0.00264454121f},
    {0.000653922034f, 0.00202333299f, -0.00153435243f},
    {0.00133387337f, -0.00164335815f, -0.00049971696f},
    {0.00213139947f, -0.00207153056f, -0.000310295552f},
    {0.00015941821f, 0.000775657594f, 0.000690471381f},
    {-0.00483385567f, -0.00319273793f, -0.00314891851f},
    {0.00115843664f, 0.00295314495f, -0.00046991065f},
    {-0.000181374227f, 0.00342398346f, 0.00093522633f},
    {-0.000781045877f, 0.00260364101f, -0.00328891003f},
    {-0.00171894906f, 0.00460646488f, 0.00169351953f},
    {-0.00196893048f, 0.000562236004f, -0.00108262827f},
    {0.000811304664f, 5.22771152e-05f, 0.000543213217f},
    {-0.000494246371f, -0.00156295567f, -0.00101804046f},
    {0.000426952145f, 0.000364726759f, -0.00062090985f},
    {-0.000384193932f, 0.000619975792f, 0.00211098883f},
    {0.0029964454f, -5.96580794e-05f, 0.000488081423f},
    {-0.00333455624f, -0.00153608841f, 0.00142127508f},
    {0.0013962771f, 0.000170828527f, 0.00137684192f},
    {-0.00205384335f, 0.00387275731f, -0.00327461539f},
    {0.00290500605f, 0.000281038898f, -0.0012640768f},
    {-0.000681470498f, -0.000679967226f, 0.00236090203f},
    {0.00258721923f, -0.00248471182f, 0.000733356981f},
    {-0.00125469291f, 1.55232337e-05f, 0.00161634479f},
    {-0.00112779939f, -0.00155344396f, -0.000799585134f},
    {-1.63789373e-05f, 0.00107281655f, -0.000519200985f},
    {-0.00176312553f, -0.00163046876f, 0.00064861757f},
    {0.00306483009f, 0.000172609885f, 0.00270496891f},
    {-0.00357005652f, -0.000649217516f, 0.0036777521f},
    {0.00043933632f, 0.00198206189f, 0.00128614227f},
    {-0.000327129703f, -0.000221645532f, -0.000142237972f},
    {-0.00127372553f, 0.00137986918f, 0.0026691996f},
    {-0.00132113916f, -0.000253532024f, -0.00218647439f},
    {0.000243213231f, 0.00133907318f, 0.00128649699f},
    {-0.00116829562f, 0.00219052401f, -0.00186601258f},
    {-0.00159201643f, 0.00184322975f, -0.000586918788f},
    {-0.000918129925f, 0.000801262795f, 0.00136990298f},
    {0.00565784052f, 0.00124242879f, -0.00346698007f},
    {0.000783162075f, -0.000257734617f, 0.00254606036f},
    {-0.00382480351f, 0.00214743149f, -0.00312510482f},
    {0.00326096895f, -0.000721274584f, 0.000426549232f},
    {-0.00164364977f, -0.00315888692f, -0.00075404282f},
    {0.00454031583f, -0.000414323236f, -0.00106932921f},
    {-0.00148249406f, 0.0037140986f, 0.00190237421f},
    {1.94704194e-06f, 0.000233215804f, -0.00205624546f},
    {0.000822696253f, 0.00046531015f, -0.0015526067f},
    {-0.00136597094f, 0.00254489249f, 0.0018911236f},
    {2.60650577e-05f, 0.00256429589f, 0.000610207033f},
    {-0.00179576792f, -0.00113142689f, -0.00108590769f},
    {0.00202377001f, 0.00195836904f, 0.00222012796f},
    {-0.000542396854f, 0.00128705543f, 0.00537099084f},
    {-0.00241260091f, 0.00237593916f, -0.000816836371f},
    {0.000765452511f, 0.00272270571f, -0.00234091352f},
    {-0.003097045f, -0.000753653643f, -0.00140375528f},
    {-0.00222728262f, 0.00330971228f, 0.00171816594f},
    {0.00245088129f, 0.000593390898f, 0.0021326025f},
    {-0.00253603002f, 0.00366180064f, 0.00223878957f},
    {0.000170058222f, 0.000423540798f, -0.000432223867f},
    {-0.00353387301f, -1.74421493e-05f, 0.00108711096f},
    {0.000801116053f, -0.00151801156f, 0.000177295617f},
    {-0.00219470635f, 0.000838273321f, -0.00432019308f},
    {-0.000202359486f, 0.000315156591f, -0.000581261527f},
    {-0.00222246489f, 0.00200361805f, -0.000491441402f},
    {0.00107518618f, 0.00192876288f, -0.00140283757f},
    {0.000221155744f, -0.00196051528f, -0.000419117627f},
    {-0.00333396066f, -0.000575958577f, 0.00360366609f},
    {0.00242057582f, -0.00212936779f, -0.00194982055f},
    {-4.25431899e-05f, 0.00109849079f, -0.000667964225f},
    {-0.00246776291f, 0.00137259241f, 0.00172178377f},
    {-0.000234023784f, 0.00221840548f, 0.00363478041f},
    {-0.00140116294f, 0.00167936785f, -5.01942814e-05f},
    {-0.000448003644f, -0.00225499272f, 0.00130169699f},
    {-0.000383349659f, -0.00100212521f, 0.00314856949f},
    {-4.27998566e-05f, -0.00240948354f, 0.000215066189f},
    {0.000989963999f, -2.88735578e-06f, -0.000136796909f},
    {0.00163308484f, 0.00568667613f, -0.00266678561f},
    {-0.00324794301f, 0.00295430981f, -0.000193877597f},
    {0.00191545428f, -0.0006295208f, 0.000617669546f},
    {-0.00398748601f, 0.00045947067f, -0.00258856895f},
    {-0.000716441078f, 0.00138842675f, 0.00314942538f},
    {-0.00204805541f, -0.00140775845f, -0.000771722116f},
    {-0.00217835f, -0.00366205024f, -1.81762243e-05f},
    {-2.92426703e-05f, 0.00030050677f, -0.00147559971f},
    {-0.00326060806f, -0.00101429829f, -0.0013945878f},
    {-0.00179626362f, 0.000788453093f, 8.83802932e-05f},
    {0.00435984647f, -0.00221071462f, 0.00119204028f},
    {0.00240101269f, 0.00108200638f, -0.00531372009f},
};

struct Sample {
  int row{}, col{};
  Vec start, prediction, constrained, position, velocity;
};

using Fixtures =
    std::map<std::pair<std::string, std::string>, std::vector<Sample>>;

Fixtures Read(const fs::path& path) {
  std::ifstream in(path);
  std::string line;
  if (!std::getline(in, line) ||
      line.find(
          "object,case,row,col,start,prediction,row_pass,final,velocity") ==
          line.npos)
    throw std::runtime_error("Expected physics/cloth/nodes.csv");
  Fixtures all;
  while (std::getline(in, line)) {
    if (line.empty())
      continue;
    std::replace(line.begin(), line.end(), ',', ' ');
    std::istringstream stream(line);
    std::string object, kind;
    Sample sample;
    stream >> object >> kind >> sample.row >> sample.col;
    for (Vec* p : {&sample.start, &sample.prediction, &sample.constrained,
                   &sample.position, &sample.velocity})
      stream >> p->x >> p->y >> p->z;
    if (!stream)
      throw std::runtime_error("Invalid cloth fixture");
    all[{object, kind}].push_back(sample);
  }
  return all;
}

Grid Sheet(const anydiva::Rom& rom, const std::string& set) {
  auto bytes = anydiva::ArchiveRead(rom.Local("objset/" + set + ".farc"),
                                    set + "_obj.bin");
  physics_detail::SkinReader r({"", bytes, 0});
  auto object = r.Name(r.U32(20));
  Parameters parameters;
  if (!parameters.Read(rom.Local("skin_param/ext_skp_" + object + ".txt")))
    throw std::runtime_error("Missing SKP for " + object);
  if (r.extra) {
    for (auto it = r.U32(r.extra + 20); it && r.U32(it + 4); it += 8) {
      if (r.Name(it) != "cls")
        continue;
      Grid grid;
      grid.Read(r, r.U32(it + 4), object, parameters);
      return grid;
    }
  }
  throw std::runtime_error("Missing CLS for " + set);
}

struct Errors {
  float prediction{}, constrained{}, position{}, velocity{}, edge{};
  double squares{};
  int count{};

  void Add(float& peak, Vec difference) {
    float d = Length(difference);
    if (!std::isfinite(d))
      throw std::runtime_error("Non-finite cloth result");
    peak = std::max(peak, d);
  }
};

Errors Compare(Grid grid, const std::string& kind,
               const std::vector<Sample>& samples) {
  const bool rest = kind == "rest";
  if (kind == "narrow") {
    // A three-column strip with the original vertical and horizontal spans.
    std::vector<Vec> strip;
    for (int i = 0; i < int(grid.points.size()); ++i)
      if (i % grid.width < 3)
        strip.push_back(grid.points[i].rest);
    grid.width = 3;
    grid.drawn = std::move(strip);
    grid.Prepare("strip/");
  }
  const int w = grid.width, n = int(grid.points.size());
  if (int(samples.size()) != n - w)
    throw std::runtime_error("Unexpected fixture size for " + kind);
  GridState state;
  state.p = grid.drawn;
  state.velocity.resize(n);
  for (int i = w; i < n; ++i) {
    const auto& sample = samples[i - w];
    if (sample.row != i / w || sample.col != i % w)
      throw std::runtime_error("Unexpected node order");
    if (!rest) {
      state.p[i] = sample.start;
      int j = (sample.row - 1) * 16 + sample.col;
      if (j < 0 || j >= int(std::size(kVelocities)))
        throw std::runtime_error("Unexpected velocity index");
      state.velocity[i] = kVelocities[j];
    }
  }
  // Match the specified anchor matrices and treatment of the 0.12 drag.
  // Only the contacts probes supply collision volumes. No character pose
  // or real stage is present in these controlled one-step inputs.
  grid.seam = kind == "seam";
  grid.settings.shapes.clear();
  std::fill(grid.frames.begin(), grid.frames.end(), Identity());
  if (!rest)
    grid.settings.air = 1 - (1 - grid.settings.air) * .88f;
  if (kind == "limits") {
    for (int c = 0; c < w; ++c)
      grid.frames[c] = Mul(RotY(.08f * c), RotZ(.12f - .02f * c));
    grid.settings.hinge_y = 4 * kPi / 180;
    grid.settings.hinge_z = 6 * kPi / 180;
  }
  Stage stage;
  float ground = 1002;
  if (kind == "contacts" || kind == "half_contacts") {
    stage.solids.emplace_back(1, state.p[3 * w + 3] + Vec{.012f, .002f, 0},
                              Vec{}, .021f);
    ground = state.p[n - w].y;
    for (int i = n - w + 1; i < n; ++i)
      ground = std::max(ground, state.p[i].y);
    ground += .002f;
  }
  Errors e;
  auto wind = rest ? Vec{} : Vec{.12f, 0, -.24f};
  auto acceleration =
      kind == "override" ? Vec{.001f, .002f, .002f} : -kUp * kGravity;
  grid.Predict(state, wind, acceleration, kind == "relax");
  for (int i = w; i < n; ++i)
    e.Add(e.prediction, state.p[i] - samples[i - w].prediction);
  grid.Constrain(state.p);
  for (int i = w; i < n; ++i)
    e.Add(e.constrained, state.p[i] - samples[i - w].constrained);
  if (kind == "half_contacts") {
    auto paused = state;
    grid.Project(paused, &stage, ground, 0);
    for (int i = w; i < n; ++i)
      if (Length2(paused.p[i] - samples[i - w].start) != 0 ||
          Length2(paused.velocity[i] - state.velocity[i]) != 0)
        throw std::runtime_error("Zero-duration cloth update changed state");
  }
  float ticks = (kind == "half" || kind == "half_contacts") ? .5f
                : kind == "over"                            ? 1.2f
                                                            : 1.f;
  grid.Project(state, &stage, ground, ticks);
  for (int i = w; i < n; ++i) {
    Vec delta = state.p[i] - samples[i - w].position;
    e.Add(e.position, delta);
    e.Add(e.velocity, state.velocity[i] - samples[i - w].velocity);
    e.squares += Length2(delta);
    // Fractional contact projections can leave a span shorter than its
    // rest length. Compare the span to the actual result of the probe.
    Vec above = i < 2 * w ? state.p[i - w] : samples[i - 2 * w].position;
    float expected = ticks == 1.f ? grid.points[i].length
                                  : Length(samples[i - w].position - above);
    e.edge = std::max(e.edge,
                      std::abs(Length(state.p[i] - state.p[i - w]) - expected));
    ++e.count;
  }
  return e;
}

// 两列挂点独立运动，右列由两根骨合成。去掉外力、碰撞和额外伸长，只观察坐标补偿与差分。
void CheckColumnFollow() {
  Grid grid{};
  grid.width = 2;
  grid.drawn = {{-.3f, 1, 0},  {.3f, 1, 0},    {-.3f, .8f, 0},
                {.3f, .8f, 0}, {-.3f, .6f, 0}, {.3f, .6f, 0}};
  grid.anchors = {{{"left", 1, Identity()}},
                  {{"right", .75f, Identity()}, {"side", .25f, Identity()}}};
  grid.settings.hinge_y = grid.settings.hinge_z = kPi;
  grid.Prepare("probe/");
  auto near = [](Vec a, Vec b, const char* what) {
    if (!(Length(a - b) < 3.e-6f))
      throw std::runtime_error(what);
  };
  const Mat home = Identity();
  const PhysicsPose bind;
  const Frame rest{bind, home, {}, nullptr, {}};
  GridState initial;
  initial.p = grid.drawn;
  initial.velocity.resize(grid.points.size());
  grid.Step(initial, rest, true, false, nullptr, 0, {}, 1);
  if (initial.anchors.size() != 2 || initial.local_position.size() != 4 ||
      initial.local_velocity.size() != 4)
    throw std::runtime_error("CLS cache must skip anchor row");
  for (int i = 2; i < 6; ++i) {
    near(initial.velocity[i], {}, "CLS initial velocity");
    near(initial.local_velocity[i - 2], {}, "CLS initial local velocity");
    near(initial.local_position[i - 2], initial.p[i] - initial.p[i % 2],
         "CLS local origin is not the column anchor");
  }

  // 整列跟随时两列做不同的平移，横向间距缩短，约束不应额外施力。
  const PhysicsPose shift{{"left", Translate({.04f, 0, 0})},
                          {"right", Translate({-.04f, 0, 0})}};
  const Frame moving{shift, home, {}, nullptr, {}};
  auto state = initial;
  grid.Step(state, moving, false, false, nullptr, .5f, {}, 1);
  for (int i = 2; i < 6; ++i) {
    Vec target = initial.p[i] + Vec{i % 2 ? -.03f : .04f, 0, 0};
    near(grid.previous[i], target,
         "CLS compensated point must precede prediction");
    near(state.p[i], target, "CLS column followed another anchor");
    near(state.velocity[i], {}, "CLS full follow injected a velocity");
  }
  grid.Interpolate(state, rest, 0);
  for (int i = 0; i < 6; ++i)
    near(grid.drawn[i], initial.p[i],
         "CLS display leaked compensation into old pose");

  // 只跟随一半向上平移，剩下一半由上边长约束补齐。h=0.5 时，速度只含后半段位移。
  const Mat lift = Translate({0, .08f, 0});
  state = initial;
  grid.Step(state, {bind, lift, {}, nullptr, {}}, false, false, nullptr, .5f,
            {}, .5f);
  for (int i = 2; i < 6; ++i) {
    near(grid.previous[i], initial.p[i] + Vec{0, .04f, 0},
         "CLS partial follow start");
    near(state.p[i], initial.p[i] + Vec{0, .08f, 0},
         "CLS partial follow constraint");
    near(state.velocity[i], {0, .08f, 0},
         "CLS differential used the pre-follow position");
    near(state.local_velocity[i - 2], state.velocity[i],
         "CLS translation entered local velocity");
  }

  // 0x30BCF7 在跟随之后测试 h。重复零步长时仍朝同一局部快照靠近，不更新速度或快照。
  const PhysicsPose rotate{{"left", RotZ(.35f)},
                           {"right", RotX(.4f)},
                           {"side", Translate({0, 0, .08f})}};
  const Frame turn{rotate, home, {}, nullptr, {}};
  state = initial;
  for (int i = 2; i < 6; ++i)
    state.velocity[i] = {.03f, -.04f, .01f};
  for (float weight : {.5f, .75f}) {
    grid.Step(state, turn, false, false, nullptr, 0, {}, .5f);
    for (int i = 2; i < 6; ++i) {
      const Vec p = initial.p[i];
      const Vec target = i % 2 ? TransformPoint(rotate.at("right"), p) * .75f +
                                     TransformPoint(rotate.at("side"), p) * .25f
                               : TransformPoint(rotate.at("left"), p);
      near(state.p[i], Lerp(p, target, weight),
           "CLS zero-step anchor compensation");
      near(state.velocity[i], {.03f, -.04f, .01f},
           "CLS ordinary follow rotated inertia");
      near(state.local_position[i - 2], initial.local_position[i - 2],
           "CLS zero-step changed local cache");
    }
  }

  // 离散换位沿用原有保护，左右骨变化不同。将旧子帧变回原姿态时，不能只反变换骨盆。
  state = initial;
  const Mat jump = Mul(Translate({1, 0, 0}), RotX(.9f));
  grid.Step(state, {rotate, jump, {}, nullptr, {}}, false, false, nullptr, 0,
            {});
  if (!state.transported)
    throw std::runtime_error("CLS missing large placement change");
  grid.Interpolate(state, rest, 0);
  for (int i = 0; i < 6; ++i)
    near(grid.drawn[i], initial.p[i],
         "CLS display used pelvis instead of the column");

  // 预录位置接回实时步时，上一次实时缓存不适用于刚播放的 OPD 端点。
  state = initial;
  state.InvalidateAnchors();
  state.p[2] += {.02f, .01f, .03f};
  const Vec replayed = state.p[2];
  grid.Step(state, moving, false, false, nullptr, 0, {}, 1);
  near(state.p[2], replayed, "CLS reused stale real-time cache after OPD");
  std::cout
      << "CLS column follow, partial step, paused cache, display and OPD handoff passed\n";
}

// For a sudden pitch, adding a world translation to the new placement
// must not change the simulated garment in actor space. No stage or body
// contacts are active here. Check both the preceding subframe and the cut.
float PitchCut(Grid grid) {
  PhysicsPose skin;
  Mat home = Identity();
  Frame initial{skin, home, {}, nullptr, {}};
  GridState rest;
  rest.p = grid.drawn;
  rest.velocity.resize(rest.p.size());
  grid.settings.shapes.clear();
  grid.Step(rest, initial, true, false, nullptr);
  auto pose = [&](float shift) {
    auto state = rest;
    Mat model = Mul(Translate({shift, 0, 0}), RotX(kPi * .5f));
    grid.Step(state, {skin, model, {}, nullptr, {}}, false, false, nullptr);
    PhysicsPose output;
    grid.Draw(state, initial, output, home, .5f, {});
    auto result = grid.drawn;
    Mat local = Inverse(model);
    for (Vec p : state.p)
      result.push_back(TransformPoint(local, p));
    return result;
  };
  auto turn = pose(0), shifted = pose(.25f);
  float peak = 0;
  for (std::size_t i = 0; i < turn.size(); ++i) {
    float d = Length(shifted[i] - turn[i]);
    if (!std::isfinite(d))
      throw std::runtime_error("Non-finite pitch cut result");
    peak = std::max(peak, d);
  }
  return peak;
}

// Exercise each ROM body volume in isolation. Halfway between the two
// foci, a radial probe on a capsule or ellipsoid has a known final radius.
void BodyContacts(const anydiva::Rom& rom) {
  Mat world = Mul(Translate({1, .4f, -.6f}), RotZ(.7f));
  int count = 0;
  float peak = 0;
  for (auto set :
       {"lukitm001", "lukitm017", "meiitm017", "mikitm022", "rinitm026"}) {
    auto grid = Sheet(rom, set);
    auto bodies = grid.settings.bodies;
    if (bodies.empty())
      throw std::runtime_error("Missing cloth body volumes");
    for (const auto& body : bodies) {
      // Distinct bones have distinct origins, even when their local
      // collider coordinates match (e.g. the two thighs in MEI017).
      auto second =
          body.a == body.b ? world : Mul(world, Translate({0, .16f, .12f}));
      PhysicsPose joints{{body.a, world}, {body.b, second}};
      grid.settings.bodies = {body};
      grid.settings.Update(joints);
      if (grid.settings.shapes.size() != 1)
        throw std::runtime_error("Unbound cloth collider");
      Vec a = TransformPoint(world, body.start),
          b = body.type == 1 ? a : TransformPoint(second, body.end);
      if (Length2(b - a) < .01f * .01f)
        b = a;
      Vec radial = Unit(Cross(b - a, kUp), {1, 0, 0});
      Vec mid = (a + b) * .5f;
      float radius = body.radius + grid.settings.radius;
      Vec probe = mid + radial * (radius * .5f), p = probe;
      grid.Collide(p, nullptr, 1002.f);
      float error = Length(p - (mid + radial * radius));
      if (!(error < 1.e-5f))
        throw std::runtime_error(std::string(set) + " contact at " + body.a +
                                 " type " + std::to_string(body.type) +
                                 " error " + std::to_string(error));
      peak = std::max(peak, error);
      auto axial = [&](const Stage* stage) {
        if (body.type != 1 && body.type != 2)
          return;
        Vec near_axis = mid + radial * .0005f, q = near_axis;
        grid.Collide(q, stage, 1002.f);
        if (Length2(q - near_axis) != 0)
          throw std::runtime_error("Spurious axial impulse at " + body.a);
      };
      axial(nullptr);
      // Stage-bound and garment-bound volumes share the point law.
      Stage stage;
      stage.attached.shapes.swap(grid.settings.shapes);
      axial(&stage);
      p = probe;
      grid.Collide(p, &stage, 1002.f);
      if (!(Length(p - (mid + radial * radius)) < 1.e-5f))
        throw std::runtime_error("Incorrect attached shape at " + body.a);
      ++count;
    }
  }
  std::cout << "Cloth body probes " << count << ", peak " << peak << " m\n";
}

// The supplied contact fixtures contain the original single-precision
// correction. Route each probe through Grid::Collide so the test exercises
// the same collider policy and point radius as a free cloth vertex.
bool Contacts(const anydiva::Rom& rom, const fs::path& directory) {
  bool passed = true;
  for (bool stage_probe : {false, true}) {
    const char* name = stage_probe ? "stage_trials.csv" : "points.csv";
    std::ifstream file(directory / name);
    std::string line;
    if (!std::getline(file, line) ||
        line.find("case,type,input,a,b,shape_radius") == line.npos)
      throw std::runtime_error(std::string("Invalid contact fixture ") + name);
    std::map<std::string, Stage> sources;
    std::map<std::string, std::size_t> index;
    int count = 0, failed = 0;
    float peak = 0;
    std::string worst;
    while (std::getline(file, line)) {
      if (line.empty())
        continue;
      std::replace(line.begin(), line.end(), ',', ' ');
      std::istringstream row(line);
      std::string label;
      int type, hit;
      Vec p, a, b, delta;
      float radius, r, effective, friction;
      row >> label >> type >> p.x >> p.y >> p.z >> a.x >> a.y >> a.z >> b.x >>
          b.y >> b.z >> radius >> r >> effective >> friction >> hit >>
          delta.x >> delta.y >> delta.z;
      if (!row)
        throw std::runtime_error("Malformed contact fixture " + label);
      Grid grid{};
      Stage stage;
      grid.settings.radius = r;
      if (stage_probe) {
        // The probes skip attached objects. Stage::read retains the
        // same ordering within its static collision list.
        auto filename = label.substr(0, label.find('#'));
        auto [source, added] = sources.try_emplace(filename);
        if (added &&
            (fs::path(filename).filename() != filename ||
             !source->second.Read(rom.Local("stage_param/" + filename))))
          throw std::runtime_error("Missing collision profile " + filename);
        auto& shape = source->second.solids.at(index[filename]++);
        if (shape.type != type || Length(shape.a - a) > 1.e-5f ||
            std::abs(shape.radius - radius) > 1.e-5f)
          throw std::runtime_error("Unexpected stage shape " + label);
        stage.solids.push_back(shape);
      } else
        grid.settings.shapes.emplace_back(type, a, b, radius, friction, false);
      Vec expected = p + delta, single = p;
      auto& body =
          stage_probe ? stage.solids.front() : grid.settings.shapes.front();
      bool contact = body.PushCloth(single, r);
      grid.Collide(p, &stage, 1002.f);
      float error = Length(p - expected);
      if (!std::isfinite(error))
        throw std::runtime_error("Non-finite correction " + label);
      if (error > peak) {
        peak = error;
        worst = label;
      }
      if (error > 2.e-6f || contact != bool(hit) || Length2(single - p) != 0)
        ++failed;
      ++count;
    }
    std::cout << name << " " << count << " points, " << failed
              << " failures, peak " << peak << " m (" << worst << ")\n";
    passed &= count == (stage_probe ? 198 : 23) && !failed;
  }
  BodyContacts(rom);
  return passed;
}
}  // namespace

int main(int argc, char** argv) try {
  if (argc != 4) {
    std::cerr
        << "Usage: cloth_reference <rom> <physics/cloth/nodes.csv> <output.csv>\n"
           "       cloth_reference --contacts <rom> <physics/collision>\n";
    return argc == 2 && std::string_view(argv[1]) == "--help" ? 0 : 2;
  }
  if (std::string_view(argv[1]) == "--contacts")
    return Contacts(anydiva::Rom::Open(argv[2]), argv[3]) ? 0 : 1;
  CheckColumnFollow();
  auto rom = anydiva::Rom::Open(argv[1]);
  auto fixtures = Read(argv[2]);
  std::ostringstream csv;
  csv << std::setprecision(10)
      << "object,case,free_points,max_prediction_m,max_row_pass_m,max_position_m,rms_position_m,"
         "max_velocity_m_per_tick,max_vertical_edge_m,result\n";
  float peak = 0;
  int tests = 0, points = 0;
  bool ok = true;
  for (std::string set :
       {"lukitm001", "lukitm017", "meiitm017", "mikitm022", "rinitm026"}) {
    const auto grid = Sheet(rom, set);
    float displacement = PitchCut(grid);
    std::cout << set << " pitch cut translation error " << displacement
              << " m\n";
    ok &= displacement < 1.e-5f;
    for (std::string kind :
         {"rest", "wind", "half", "over", "limits", "override", "relax", "seam",
          "contacts", "half_contacts", "narrow"}) {
      if (kind != "rest" && set != "lukitm001")
        continue;
      auto e = Compare(grid, kind, fixtures.at({set, kind}));
      bool passed = e.prediction < 5.e-6f && e.constrained < 5.e-6f &&
                    e.position < 1.e-5f && e.velocity < 1.e-5f &&
                    e.edge < 5.e-6f;
      csv << set << ',' << kind << ',' << e.count << ',' << e.prediction << ','
          << e.constrained << ',' << e.position << ','
          << std::sqrt(e.squares / e.count) << ',' << e.velocity << ','
          << e.edge << ',' << (passed ? "PASS" : "FAIL") << '\n';
      ok &= passed;
      peak = std::max(peak, e.position);
      points += e.count;
      ++tests;
    }
  }
  fs::path dest = argv[3];
  if (fs::exists(dest) && fs::equivalent(dest, argv[2]))
    throw std::runtime_error("Output must differ from input");
  if (dest.has_parent_path())
    fs::create_directories(dest.parent_path());
  std::ofstream out(dest);
  out << csv.str();
  out.close();
  if (!out)
    throw std::runtime_error("Could not write output CSV");
  std::cout << tests << " cloth cases, " << points
            << " free points, peak position error " << peak << " m\n";
  // Also run the companion collision probes when using the full reference tree.
  auto collision = fs::path(argv[2]).parent_path().parent_path() / "collision";
  if (fs::exists(collision / "points.csv"))
    ok &= Contacts(rom, collision);
  return ok ? 0 : 1;
} catch (const std::exception& ex) {
  std::cerr << ex.what() << '\n';
  return 1;
}
