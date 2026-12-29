#ifndef ANYDIVA_SRC_EFFECTS_EFFECTS_H_
#define ANYDIVA_SRC_EFFECTS_EFFECTS_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace anydiva {
struct Rom;
struct Song;
class ChartTimeline;

struct ShowEffects {
  struct Member {
    std::string bank, name;
    std::vector<std::uint8_t> data;
    float gain = 1;
  };

  struct Particle {
    std::string bank;
    int ordinal;
  };

  struct Cue {
    int field;
    bool play;
    int slot;
    std::string name;
  };

  int particle_banks{}, sound_banks{}, members{}, bytes{}, missing{};
  int play{}, unresolved_play{}, stop{}, unresolved_stop{}, sounds{};
  std::string notes;

  // Names are normalized to lowercase for case-insensitive lookup. One
  // particle may occur in multiple banks. Sounds refer into the member list.
  std::vector<Member> index;
  std::vector<Cue> events;
  std::map<std::string, std::vector<Particle>> particles;
  std::map<std::string, std::size_t> sound_index;

  static ShowEffects Load(const Rom& rom, const Song& song);
  // Add routed SE_EFFECT cues to existing interleaved stereo PCM.
  int MixSounds(const Song&, const ChartTimeline&, std::span<std::int16_t> pcm,
                int rate) const;
};
}  // namespace anydiva

#endif  // ANYDIVA_SRC_EFFECTS_EFFECTS_H_
