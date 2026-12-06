#pragma once

#include <cstddef>
#include <cstdint>

namespace p5psp::core {

struct SfoMetadata {
    bool valid = false;
    char title[128]{};
    char disc_id[32]{};
    char category[16]{};
    char app_ver[16]{};
    char disc_version[16]{};
    char psp_system_ver[16]{};
    uint32_t parental_level = 0u;
    char savedata_title[128]{};
    char savedata_detail[256]{};
};

struct PbpSectionSlice {
    uint32_t offset = 0u;
    uint32_t size = 0u;
};

struct PbpInfo {
    bool valid = false;
    uint32_t version = 0u;
    PbpSectionSlice param_sfo{};
    PbpSectionSlice icon0_png{};
    PbpSectionSlice icon1_pmf{};
    PbpSectionSlice pic0_png{};
    PbpSectionSlice pic1_png{};
    PbpSectionSlice snd0_at3{};
    PbpSectionSlice data_psp{};
    PbpSectionSlice data_psar{};
    SfoMetadata sfo{};
};

/// Parse a clean-room PARAM.SFO blob (metadata key/value store used by PSP PBP & ISO).
[[nodiscard]] bool parse_param_sfo(const uint8_t* data, size_t size, SfoMetadata& out) noexcept;

/// Parse an EBOOT.PBP container header, section bounds, and embedded PARAM.SFO.
[[nodiscard]] bool parse_pbp(const uint8_t* data, size_t size, PbpInfo& out) noexcept;

}  // namespace p5psp::core