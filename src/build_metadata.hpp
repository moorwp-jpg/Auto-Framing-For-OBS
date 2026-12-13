#pragma once

#include <cstring>
#include <string>

#if __has_include("plugin_build_identity.hpp")
#include "plugin_build_identity.hpp"
#endif

#ifndef PLUGIN_BUILD_PHASE
#define PLUGIN_BUILD_PHASE ""
#endif

#ifndef PLUGIN_BUILD_COMMIT
#define PLUGIN_BUILD_COMMIT "unknown"
#endif

#ifndef PLUGIN_BUILD_DIRTY
#define PLUGIN_BUILD_DIRTY 0
#endif

#ifndef PLUGIN_VERSION
#define PLUGIN_VERSION "0.0.0"
#endif

#ifndef PLUGIN_RELEASE_CHANNEL
#define PLUGIN_RELEASE_CHANNEL ""
#endif

#ifndef PLUGIN_VERSION_SUFFIX
#define PLUGIN_VERSION_SUFFIX ""
#endif

#ifndef PLUGIN_BUILD_LABEL
#define PLUGIN_BUILD_LABEL ""
#endif

#ifndef PLUGIN_BUILD_VISIBILITY
#define PLUGIN_BUILD_VISIBILITY "public"
#endif

namespace autoframing {

inline bool build_metadata_has_value(const char* value) { return value != nullptr && value[0] != '\0'; }

inline bool plugin_is_private_dev_lab_build(const char* release_channel = PLUGIN_RELEASE_CHANNEL,
                                            const char* build_visibility = PLUGIN_BUILD_VISIBILITY) {
    return release_channel != nullptr && build_visibility != nullptr &&
           std::strcmp(release_channel, "Private Dev Lab") == 0 && std::strcmp(build_visibility, "private") == 0;
}

inline std::string plugin_version_display() {
    std::string version = PLUGIN_VERSION;
    const char* version_suffix = PLUGIN_VERSION_SUFFIX;
    if (build_metadata_has_value(version_suffix)) {
        version += "-";
        version += version_suffix;
    }

    const char* release_channel = PLUGIN_RELEASE_CHANNEL;
    if (build_metadata_has_value(release_channel)) {
        version += " ";
        version += release_channel;
    }

    return version;
}

inline std::string format_plugin_build_label(const char* label, const char* phase, const char* commit, bool dirty) {
    std::string result;
    const auto append = [&result](const char* part) {
        if (build_metadata_has_value(part)) {
            if (!result.empty()) {
                result += ", ";
            }
            result += part;
        }
    };
    append(label);
    append(phase);
    std::string commit_label = "commit ";
    if (build_metadata_has_value(commit) && std::strcmp(commit, "unknown") != 0) {
        commit_label += commit;
        if (dirty) {
            commit_label += "-dirty";
        }
    } else {
        commit_label += "unknown";
    }
    append(commit_label.c_str());
    return result;
}

inline std::string plugin_build_label() {
    std::string build_label = PLUGIN_BUILD_LABEL;
    if (build_label.empty() && build_metadata_has_value(PLUGIN_BUILD_VISIBILITY)) {
        build_label = std::string(PLUGIN_BUILD_VISIBILITY) + " build";
    }
    return format_plugin_build_label(build_label.c_str(), PLUGIN_BUILD_PHASE, PLUGIN_BUILD_COMMIT, PLUGIN_BUILD_DIRTY);
}

inline std::string plugin_runtime_version_display() {
    std::string version = plugin_version_display();
    const std::string build_label = plugin_build_label();
    if (!build_label.empty()) {
        version += " (";
        version += build_label;
        version += ")";
    }

    return version;
}

inline std::string plugin_log_version_display() {
    std::string version = plugin_version_display();
    const std::string build_label = plugin_build_label();
    if (!build_label.empty()) {
        version += "; ";
        version += build_label;
    }

    return version;
}

} // namespace autoframing
