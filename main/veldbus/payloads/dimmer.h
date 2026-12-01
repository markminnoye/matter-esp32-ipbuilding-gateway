#pragma once

#include "span.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ipbuilding::veldbus::payloads {

using ipbuilding::Span;

struct DimmerCommand {
    int channel = 0;
    int level = 0;
};

struct DimmerStatus {
    int channel = 0;
    int level_percent = 0;
    std::string internal_value_code;
    std::string device_type = "01";
    std::string family_constant = "54";
};

// Hub->dimmer S/C frames end in `1<fade>`: a fixed `1` marker plus a
// three-digit fade 000-255 (~0.1 s per unit; 000 = instant). Above 255 the
// module wraps, so the encoders refuse such a fade and return an empty
// vector — callers must treat empty as "not sent". Mirrors Python
// gateway/payloads/dimmer.py (#50, 2026-10-17); default is instant.
constexpr int kDimmerFadeInstant = 0;
constexpr int kDimmerFadeMax = 255;

bool is_valid_dimmer_fade(int fade);

std::vector<uint8_t> encode_dim_command(const DimmerCommand &cmd, int fade = kDimmerFadeInstant);
std::vector<uint8_t> encode_dim_off(int channel, int fade = kDimmerFadeInstant);
// On-demand per-channel level read: I<ch>000000 -> reply I0154<ch><vv>.
// Channel 0-7, else empty. RE evidence (Python repo):
// resources_and_docs/evidence/2026-08-05_dimmer_I_ch_000000_status_poll.md
std::vector<uint8_t> encode_dimmer_status_poll(int channel);
std::vector<uint8_t> encode_dim_toggle(int channel);
std::vector<uint8_t> encode_dim_start(int channel);
std::vector<uint8_t> encode_dim_stop(int channel);
std::optional<DimmerStatus> decode_dimmer_status(Span<const uint8_t> data);
bool is_dimmer_idle_poll(Span<const uint8_t> data);

}  // namespace ipbuilding::veldbus::payloads
