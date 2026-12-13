#include "directml_device_selection.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>

using namespace autoframing;

namespace {

void require(bool condition, const char* context) {
    if (!condition) {
        std::cerr << context << '\n';
        std::exit(EXIT_FAILURE);
    }
}

void expect_choice(const DirectMlDeviceChoice& choice, int device_id, DirectMlDeviceReason reason,
                   std::string_view description, std::string_view note, const char* context) {
    const std::string_view name = choice.device ? std::string_view(choice.device->description) : "";
    require(choice.device_id == device_id && choice.reason == reason && name == description && choice.note == note,
            context);
}

} // namespace

int main() {
    using Reason = DirectMlDeviceReason;
    const DirectMlDeviceInfo intel{"Intel Iris Xe", 76229, 0, 1, false, 0};
    const DirectMlDeviceInfo nvidia{"RTX 4070", 77281, 1, 0, true, 1};
    const std::vector<DirectMlDeviceInfo> devices{nvidia, intel};

    expect_choice(choose_directml_device(devices, {0, {}}), 1, Reason::HighPerformanceGpu, "RTX 4070",
                  "OBS renders on Intel Iris Xe (integrated)", "OBS on integrated GPU with discrete GPU available");
    expect_choice(choose_directml_device(devices, {1, {}}), 1, Reason::ObsRenderAdapter, "RTX 4070", "", "OBS index 1");
    expect_choice(choose_directml_device(devices, {5, {}}), 0, Reason::DefaultDevice0, "Intel Iris Xe",
                  "OBS render adapter index 5 not found", "Missing OBS index");
    expect_choice(choose_directml_device(devices, {}), 0, Reason::DefaultDevice0, "Intel Iris Xe",
                  "OBS render adapter index unavailable", "No OBS index");
    expect_choice(choose_directml_device(devices, {0, nvidia.luid}), 1, Reason::LabOverride, "RTX 4070", "",
                  "Override wins over OBS index");
    expect_choice(choose_directml_device(devices, {0, intel.luid}), 0, Reason::LabOverride, "Intel Iris Xe", "",
                  "Override wins over high-performance GPU preference");
    expect_choice(choose_directml_device(devices, {1, 123}), 1, Reason::ObsRenderAdapter, "RTX 4070",
                  "lab override LUID 123 not found", "Missing override with OBS index");
    const auto preferred_choice = choose_directml_device(devices, {0, 123});
    expect_choice(preferred_choice, 1, Reason::HighPerformanceGpu, "RTX 4070",
                  "lab override LUID 123 not found; OBS renders on Intel Iris Xe (integrated)",
                  "Missing override with high-performance GPU");
    expect_choice(choose_directml_device(devices, {{}, 123}), 0, Reason::DefaultDevice0, "Intel Iris Xe",
                  "lab override LUID 123 not found; OBS render adapter index unavailable",
                  "Missing override without OBS index");
    const auto empty_choice = choose_directml_device({}, {0, {}});
    expect_choice(empty_choice, 0, Reason::DefaultDevice0, "", "OBS render adapter index 0 not found", "Empty list");

    const DirectMlDeviceInfo no_id{"No device ID", intel.luid, 0, 1, false, -1};
    expect_choice(choose_directml_device({no_id, intel}, {0, intel.luid}), 0, Reason::LabOverride, "Intel Iris Xe", "",
                  "Ignore entries without device IDs for override");
    expect_choice(choose_directml_device({no_id, intel}, {0, {}}), 0, Reason::ObsRenderAdapter, "Intel Iris Xe", "",
                  "Ignore entries without device IDs for OBS index");
    expect_choice(choose_directml_device({no_id}, {}), 0, Reason::DefaultDevice0, "",
                  "OBS render adapter index unavailable", "No valid default entry");

    const DirectMlDeviceInfo unknown{"Unknown GPU", 3, 2, 0, std::nullopt, 2};
    const DirectMlDeviceInfo unavailable{"Unavailable discrete GPU", 4, 3, 0, true, -1};
    expect_choice(choose_directml_device({intel}, {0, {}}), 0, Reason::ObsRenderAdapter, "Intel Iris Xe", "",
                  "OBS on integrated GPU without discrete candidates");
    expect_choice(choose_directml_device({intel, unavailable}, {0, {}}), 0, Reason::ObsRenderAdapter, "Intel Iris Xe",
                  "", "Discrete candidate needs a valid device ID");
    expect_choice(choose_directml_device({intel, unknown}, {0, {}}), 0, Reason::ObsRenderAdapter, "Intel Iris Xe", "",
                  "Candidate with unknown discreteness is not preferred");
    expect_choice(choose_directml_device({unknown, nvidia}, {2, {}}), 2, Reason::ObsRenderAdapter, "Unknown GPU", "",
                  "OBS GPU with unknown discreteness is retained");

    const DirectMlDeviceInfo slower{"Other discrete GPU", 5, 4, 2, true, 3};
    const DirectMlDeviceInfo unranked{"Unranked discrete GPU", 6, 5, -1, true, 4};
    const DirectMlDeviceInfo other_unranked{"Second unranked discrete GPU", 7, 6, -1, true, 5};
    const DirectMlDeviceInfo duplicate{"Second RTX entry", nvidia.luid, 1, 0, true, 2};
    const auto integrated_obs = DirectMlDeviceRequest{0, {}};
    const auto integrated_note = "OBS renders on Intel Iris Xe (integrated)";
    expect_choice(choose_directml_device({slower, nvidia, intel}, integrated_obs), 1, Reason::HighPerformanceGpu,
                  "RTX 4070", integrated_note, "Lower high-performance index wins");
    expect_choice(choose_directml_device({unranked, nvidia, intel}, integrated_obs), 1, Reason::HighPerformanceGpu,
                  "RTX 4070", integrated_note, "Ranked device wins over unranked device");
    expect_choice(choose_directml_device({unranked, other_unranked, intel}, integrated_obs), 4,
                  Reason::HighPerformanceGpu, "Unranked discrete GPU", integrated_note, "First unranked device wins");
    expect_choice(choose_directml_device({duplicate, nvidia, intel}, integrated_obs), 2, Reason::HighPerformanceGpu,
                  "Second RTX entry", integrated_note, "Equal high-performance indices preserve list order");
    const std::vector<DirectMlDeviceInfo> duplicates{nvidia, duplicate};
    expect_choice(choose_directml_device(duplicates, {1, {}}), 1, Reason::ObsRenderAdapter, "RTX 4070", "",
                  "First OBS index match");
    expect_choice(choose_directml_device(duplicates, {1, nvidia.luid}), 1, Reason::LabOverride, "RTX 4070", "",
                  "First override match");

    require(parse_directml_luid("76229") == 76229 && parse_directml_luid("0") == 0 &&
                parse_directml_luid("18446744073709551615") == std::numeric_limits<std::uint64_t>::max(),
            "Valid decimal LUIDs");
    for (const auto* invalid :
         {"", "7a229", " 76229", "+76229", "-76229", "000000000000000000001", "18446744073709551616"})
        require(!parse_directml_luid(invalid), "Invalid decimal LUID");

    const auto obs_choice = choose_directml_device(devices, {1, {}});
    require(directml_device_status_text(obs_choice) == "GPU: RTX 4070 (OBS render GPU)", "Exact OBS status");
    require(directml_device_status_text(preferred_choice) == "GPU: RTX 4070 (high-performance GPU)",
            "Exact high-performance status");
    require(directml_device_status_text(choose_directml_device(devices, {0, nvidia.luid})) ==
                "GPU: RTX 4070 (lab override)",
            "Exact lab status");
    require(directml_device_status_text(choose_directml_device(devices, {})) == "GPU: Intel Iris Xe (default device 0)",
            "Exact default status");
    require(directml_device_status_text(empty_choice) == "GPU: unknown (default device 0)", "Exact unknown status");
    require(directml_device_log_message(preferred_choice, {nvidia, intel, unknown}) ==
                "DirectML GPU selection: device_id=1; GPU: RTX 4070 (high-performance GPU); "
                "note: lab override LUID 123 not found; OBS renders on Intel Iris Xe (integrated); "
                "candidates=[RTX 4070 (LUID=77281, DxgiAdapterNumber=1, DxgiHighPerformanceIndex=0, Discrete=1, "
                "device_id=1), Intel Iris Xe (LUID=76229, DxgiAdapterNumber=0, DxgiHighPerformanceIndex=1, "
                "Discrete=0, device_id=0), Unknown GPU (LUID=3, DxgiAdapterNumber=2, DxgiHighPerformanceIndex=0, "
                "Discrete=unknown, device_id=2)]",
            "Exact selection log");
    require(directml_device_log_message(empty_choice, {}) ==
                "DirectML GPU selection: device_id=0; GPU: unknown (default device 0); "
                "note: OBS render adapter index 0 not found; candidates=[]",
            "Exact empty list log");
}
