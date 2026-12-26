#include "mod_runtime.h"
#include <recomp_mod/archive.hpp>
#include <recomp_mod/sha256.h>

#include "crc32.h"
#include "nes_zip.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace NESRecomp {
bool mod_runtime_commit_plan(const fs::path& rom_path, std::string* error, bool persist);
namespace {

constexpr uint64_t kMaxArchiveBytes = 256ull * 1024ull * 1024ull;
constexpr uint32_t kMaxArchiveFiles = 4096;

enum class OptionType {
    Boolean,
    Choice,
    Integer,
};

struct Choice {
    std::string value;
    std::string label;
};

struct Option {
    std::string feature_id;
    std::string id;
    std::string label;
    std::string description;
    std::string group;
    OptionType type = OptionType::Boolean;
    std::string default_value = "false";
    int64_t min_value = 0;
    int64_t max_value = 1;
    int64_t step = 1;
    std::vector<Choice> choices;
    /* For an option added to an existing feature: the value a profile saved
     * before it existed takes when another option of the feature was saved as
     * migrate_when_value. Any other profile takes the default. */
    std::string migrate_when_option;
    std::string migrate_when_value;
    std::string migrate_value;
};

/*
 * A trusted plugin selected by a feature, optionally conditioned on one of
 * that feature's option values.  Without a condition the plugin activates
 * whenever the feature is enabled (the historical format 1 behavior).  With
 * one, the feature can offer several implementations and let a choice option
 * pick between them, instead of forcing one pseudo-feature per value.
 */
struct PluginRef {
    std::string id;
    std::string when_option;
    std::string when_value;
};

struct Feature {
    std::string id;
    std::string name;
    std::string description;
    std::string group = "General";
    std::string exclusive_group;
    std::vector<std::string> exclusive_groups;
    std::vector<std::string> requirements;
    std::string migrate_from_option;
    bool default_enabled = false;
    bool experimental = false;
    bool camera_controls = false;
    std::vector<PluginRef> plugins;
};

struct Target {
    std::string game_id;
    std::string rom_crc32;
};

struct ExternalRom {
    std::string feature_id;
    std::string id;
    std::string label;
    std::string description;
    std::string format;
    std::string identity;
    std::vector<std::string> normalized_sha1s;
    uint64_t size = 0;
    /* An optional resource may stay unselected; once a path is selected it
     * is verified exactly like a required one. */
    bool required = true;
    /* shared = true: another feature of the package may declare the same resource id with an identical
     * definition, so one picked file serves both (selection and path are package-scoped). */
    bool shared = false;
};

struct HdPack {
    std::string feature_id;
    std::string directory;
    std::string patch;
    std::string patched_rom_crc32;
    /* A content-free recipe may import the player's original Mesen download.
     * No native code or creator assets are supplied by this descriptor. */
    std::string source;
    std::string resource_id;
    std::string label;
    std::string description;
    std::string artwork_provider;
    /* SHA-1 of the hires.txt this recipe was made for, comma-separated. It
     * settles a download that holds several packs; others still import. */
    std::string rules_sha1;
    bool require_patch = false;

};

struct Package {
    uint32_t format_version = 0;
    std::string id;
    std::string version;
    std::string name;
    std::string author;
    std::string description;
    std::string license;
    fs::path root;
    std::vector<Target> targets;
    std::vector<Feature> features;
    std::vector<Option> options;
    std::vector<ExternalRom> external_roms;
    std::vector<HdPack> hd_packs;
};

struct FeatureSelection {
    bool enabled = false;
    bool has_enabled = false;
    std::map<std::string, std::string> values;
};

struct PackageSelection {
    std::string version;
    std::map<std::string, FeatureSelection> features;
    std::map<std::string, std::string> resources;
    std::map<std::string, std::string> imported_resources;
};

struct Diagnostic {
    std::string package_id;
    std::string feature_id;
    std::string related_package_id;
    std::string related_feature_id;
    std::string resource;
    std::string message;
};

struct ResolvedPlugin {
    std::string id;
    std::string package_id;
    std::string feature_id;
    NESModActivationCallback callback = nullptr;
};

struct Validation {
    bool ok = true;
    std::vector<Diagnostic> diagnostics;
    std::vector<ResolvedPlugin> plugins;
};

struct RegisteredPlugin {
    NESModActivationCallback activation = nullptr;
};

struct ResourceVerdict {
    bool verified = false;
    std::string status = "Not selected";
};

struct ResourceCache {
    std::string path;
    uintmax_t size = 0;
    fs::file_time_type modified{};
    ResourceVerdict verdict;
    bool populated = false;
};

struct ImportedHdPack {
    fs::path directory;
    struct Patch { std::string file, rom_sha1; };
    std::vector<Patch> patches;             /* one for each original revision */
    std::vector<std::string> supported_roms;
    std::string source_digest;
    const NESModHdArtworkProvider* artwork_provider = nullptr;
};

std::map<std::string, RegisteredPlugin>& registered_plugins() {
    static std::map<std::string, RegisteredPlugin> value;
    return value;
}

std::map<std::string, const NESModHdArtworkProvider*>& registered_hd_artwork_providers() {
    static std::map<std::string, const NESModHdArtworkProvider*> value;
    return value;
}

std::vector<NESModActivationCallback>& reset_callbacks() {
    static std::vector<NESModActivationCallback> value;
    return value;
}

/* Trusted plugins that cannot run in an online session (state outside the
 * rollback machine, local timing): plugin id -> why. A feature that selects
 * one is left out of online sessions, never refused (mod_runtime.h). */
std::map<std::string, std::string>& local_only_plugins() {
    static std::map<std::string, std::string> value;
    return value;
}

bool feature_local_only(const Feature& feature, std::string* why) {
    for (const PluginRef& plugin : feature.plugins) {
        const auto it = local_only_plugins().find(plugin.id);
        if (it == local_only_plugins().end()) continue;
        if (why) *why = it->second;
        return true;
    }
    return false;
}

struct Runtime {
    fs::path root;
    std::string game_id;
    std::string rom_crc32;
#if defined(CYC_MULTI_IMAGE)
    std::string compiled_rom_crc32;
#endif
    std::map<std::string, std::map<std::string, Package>> packages;
    std::map<std::string, PackageSelection> selections;
    Validation validation;
    Validation committed;
    /* Immutable owner-ROM paths that passed final PLAY-time validation. Do
     * not consult staged selections from a plugin API: the UI may have changed
     * them after the last successful commit. */
    std::map<std::string, std::string> committed_external_rom_paths;
    std::map<std::string, std::string> netplay_source_paths;
    std::string committed_hd_directory;
    std::vector<uint8_t> committed_hd_payload;
    std::vector<uint8_t> committed_hd_original_payload;
    std::vector<uint8_t> committed_hd_image;
    NESModHdPack committed_hd{};
    std::string committed_hd_key;
    bool hd_locked = false;
    std::set<std::pair<std::string, std::string>> locked_features;
    std::map<std::string, ResourceCache> resource_cache;
    std::map<std::string, ImportedHdPack> imported_hd_packs;
    std::string error;
    bool initialized = false;
    bool commit_succeeded = false;
    /* Netplay: the effective set of the last successful commit (its identity
     * is computed on demand), per-package content digests keyed id@version
     * (cleared by scan), and the player's own selection while a host's set is
     * adopted for one session. */
    std::string committed_set;
    std::string left_out;   /* features the last online commit left out, for the player */
    std::map<std::string, std::string> content_digests;
    bool temporary_selection = false;
    std::map<std::string, PackageSelection> offline_selections;
};

Runtime& state() {
    static Runtime value;
    return value;
}

ResourceVerdict verify_external_rom(Runtime& runtime,
                                    const Package& package,
                                    const ExternalRom& resource,
                                    bool force);

bool external_rom_selected(Runtime& runtime, const Package& package,
                           const ExternalRom& resource);

bool feature_resources_valid(Runtime& runtime, const Package& package,
                             const Feature& feature, bool force,
                             std::vector<Diagnostic>* diagnostics);

std::string external_rom_key(const std::string& package_id,
                             const std::string& feature_id,
                             const std::string& resource_id) {
    /* Manifest ids cannot contain ':'; avoid ambiguous compound keys. */
    return package_id + ":" + feature_id + ":" + resource_id;
}

bool snapshot_committed_external_rom_paths(Runtime& runtime,
                                           const Validation& plan,
                                           std::string* error);
/* IPS addresses the original complete image, in owned memory. A patch may give
 * the cartridge another size: records past the end extend it (the gap is zero)
 * and a size after EOF cuts it. */
constexpr size_t kMaxPatchedImage = 32u * 1024u * 1024u;
bool hd_apply_ips(const std::vector<uint8_t>& patch, std::vector<uint8_t>& image,
                  std::string* error) {
    auto fail = [&]() {
        if (error) *error = "Invalid or incompatible HD pack IPS patch";
        return false;
    };
    if (patch.size() < 8 || std::memcmp(patch.data(), "PATCH", 5)) return fail();
    size_t p = 5;
    while (p + 3 <= patch.size()) {
        if (!std::memcmp(patch.data() + p, "EOF", 3)) {
            p += 3;
            if (p == patch.size()) return true;
            if (patch.size() - p != 3) return fail();
            const size_t size = ((size_t)patch[p] << 16) | ((size_t)patch[p+1] << 8) | patch[p+2];
            if (size > image.size()) return fail();
            image.resize(size);
            return true;
        }
        const size_t at = ((size_t)patch[p] << 16) | ((size_t)patch[p+1] << 8) | patch[p+2];
        p += 3;
        if (patch.size() - p < 2) return fail();
        size_t size = ((size_t)patch[p] << 8) | patch[p+1]; p += 2;
        const bool rle = !size;
        if (rle) {
            if (patch.size() - p < 3) return fail();
            size = ((size_t)patch[p] << 8) | patch[p+1]; p += 2;
        }
        if (!size || at + size > kMaxPatchedImage || patch.size() - p < (rle ? 1 : size)) return fail();
        if (at + size > image.size()) image.resize(at + size, 0);
        if (rle) std::memset(image.data() + at, patch[p++], size);
        else { std::memcpy(image.data() + at, patch.data() + p, size); p += size; }
    }
    return fail();
}

std::vector<std::string> comma_list(const std::string& value);
bool snapshot_hd_pack(Runtime& runtime, const Validation& plan,
                      const fs::path& rom, std::string* error);
ResourceVerdict verify_hd_source(Runtime& runtime, const Package& package,
                                 const HdPack& descriptor, bool force);
bool import_mesen_pack(Runtime& runtime, const HdPack& descriptor, const fs::path& source,
                       ImportedHdPack& out, std::string* error);

bool package_relative_path(const std::string& name) {
    if (name.empty() || name.find(':') != std::string::npos ||
        name.find('\\') != std::string::npos || name.front() == '/') return false;
    for (const auto& part : fs::path(name))
        if (part == ".." || part == ".") return false;
    return true;
}

void set_error(std::string* out, const std::string& value) {
    if (out) *out = value;
}

std::string trim(std::string value) {
    auto not_space = [](unsigned char c) { return !std::isspace(c); };
    value.erase(value.begin(),
                std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(),
                value.end());
    return value;
}

std::string strip_comment(const std::string& line) {
    bool quoted = false;
    bool escape = false;
    for (size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (escape) {
            escape = false;
            continue;
        }
        if (quoted && c == '\\') {
            escape = true;
            continue;
        }
        if (c == '"') quoted = !quoted;
        if (c == '#' && !quoted) return line.substr(0, i);
    }
    return line;
}

bool parse_string(const std::string& text, std::string& out) {
    const std::string value = trim(text);
    if (value.size() < 2 || value.front() != '"' || value.back() != '"')
        return false;
    out.clear();
    for (size_t i = 1; i + 1 < value.size(); ++i) {
        char c = value[i];
        if (c != '\\') {
            out.push_back(c);
            continue;
        }
        if (++i + 1 >= value.size()) return false;
        switch (value[i]) {
            case '\\': out.push_back('\\'); break;
            case '"': out.push_back('"'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            default: return false;
        }
    }
    return true;
}

bool parse_string_array(const std::string& text,
                        std::vector<std::string>& out) {
    const std::string value = trim(text);
    if (value.size() < 2 || value.front() != '[' || value.back() != ']')
        return false;
    out.clear();
    size_t start = 1;
    bool quoted = false;
    bool escape = false;
    for (size_t i = 1; i < value.size() - 1; ++i) {
        const char c = value[i];
        if (escape) {
            escape = false;
            continue;
        }
        if (quoted && c == '\\') {
            escape = true;
            continue;
        }
        if (c == '"') quoted = !quoted;
        if (c != ',' || quoted) continue;
        std::string item;
        if (!parse_string(value.substr(start, i - start), item)) return false;
        out.push_back(std::move(item));
        start = i + 1;
    }
    if (quoted || escape) return false;
    std::string item;
    if (!parse_string(value.substr(start, value.size() - 1 - start), item))
        return false;
    out.push_back(std::move(item));
    return !out.empty();
}

bool parse_bool(const std::string& text, bool& out) {
    const std::string value = trim(text);
    if (value == "true") {
        out = true;
        return true;
    }
    if (value == "false") {
        out = false;
        return true;
    }
    return false;
}

bool parse_int(const std::string& text, int64_t& out) {
    const std::string value = trim(text);
    if (value.empty()) return false;
    char* end = nullptr;
    errno = 0;
    const long long parsed = std::strtoll(value.c_str(), &end, 10);
    if (errno || !end || *end != '\0') return false;
    out = static_cast<int64_t>(parsed);
    return true;
}

bool valid_id(const std::string& value) {
    if (value.empty() || value.size() > 96 ||
        value.front() == '.' || value.back() == '.')
        return false;
    for (unsigned char c : value) {
        if (!(std::islower(c) || std::isdigit(c) ||
              c == '.' || c == '-' || c == '_'))
            return false;
    }
    return true;
}

bool valid_crc32(const std::string& value) {
    return value.size() == 8 &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return std::isdigit(c) || (c >= 'a' && c <= 'f');
        });
}

std::vector<std::string> reference_parts(const std::string& value, size_t count) {
    std::vector<std::string> parts;
    size_t start = 0;
    for (;;) {
        const size_t end = value.find('/', start);
        const std::string part = value.substr(start, end - start);
        if (!valid_id(part)) return {};
        parts.push_back(part);
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return parts.size() == count ? parts : std::vector<std::string>{};
}

bool valid_sha1(const std::string& value) {
    return value.size() == 40 &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
            return std::isdigit(c) || (c >= 'a' && c <= 'f');
        });
}

const Feature* find_feature(const Package& package,
                            const std::string& feature_id) {
    const auto it = std::find_if(
        package.features.begin(), package.features.end(),
        [&](const Feature& feature) { return feature.id == feature_id; });
    return it == package.features.end() ? nullptr : &*it;
}

const Option* find_option(const Package& package,
                          const std::string& feature_id,
                          const std::string& option_id) {
    const auto it = std::find_if(
        package.options.begin(), package.options.end(),
        [&](const Option& option) {
            return option.feature_id == feature_id && option.id == option_id;
        });
    return it == package.options.end() ? nullptr : &*it;
}

bool validate_option_value(const Option& option, const std::string& value,
                           std::string* error) {
    if (option.type == OptionType::Boolean) {
        if (value == "true" || value == "false") return true;
        set_error(error, option.label + " must be true or false");
        return false;
    }
    if (option.type == OptionType::Choice) {
        const bool found = std::any_of(
            option.choices.begin(), option.choices.end(),
            [&](const Choice& choice) { return choice.value == value; });
        if (found) return true;
        set_error(error, option.label + " has an unknown choice");
        return false;
    }
    int64_t parsed = 0;
    if (!parse_int(value, parsed) ||
        parsed < option.min_value || parsed > option.max_value ||
        option.step <= 0 ||
        (parsed - option.min_value) % option.step != 0) {
        set_error(error, option.label + " is outside its allowed range");
        return false;
    }
    return true;
}

bool read_manifest(const fs::path& path, Package& out, std::string* error) {
    std::ifstream file(path);
    if (!file) {
        set_error(error, "cannot open manifest: " + path.string());
        return false;
    }

    enum class Section {
        Package,
        Target,
        Feature,
        Option,
        Choice,
        Plugin,
        ExternalRom,
        HdPack,
    };
    Section section = Section::Package;
    Target* target = nullptr;
    Feature* feature = nullptr;
    Option* option = nullptr;
    Choice* choice = nullptr;
    ExternalRom* external_rom = nullptr;
    HdPack* hd_pack = nullptr;
    std::string plugin_feature;
    std::string plugin_id;
    std::string plugin_when_option;
    std::string plugin_when_value;

    auto finish_plugin = [&]() -> bool {
        if (plugin_feature.empty() && plugin_id.empty() &&
            plugin_when_option.empty() && plugin_when_value.empty())
            return true;
        Feature* owner = nullptr;
        for (Feature& candidate : out.features) {
            if (candidate.id == plugin_feature) {
                owner = &candidate;
                break;
            }
        }
        if (!owner || !valid_id(plugin_id)) {
            set_error(error, "plugin has an invalid feature or id");
            return false;
        }
        /* A condition needs both halves; one alone is always a mistake. */
        if (plugin_when_option.empty() != plugin_when_value.empty()) {
            set_error(error, "plugin condition requires both when_option "
                             "and when_value");
            return false;
        }
        owner->plugins.push_back(
            PluginRef{plugin_id, plugin_when_option, plugin_when_value});
        plugin_feature.clear();
        plugin_id.clear();
        plugin_when_option.clear();
        plugin_when_value.clear();
        return true;
    };

    std::string raw;
    size_t line_number = 0;
    while (std::getline(file, raw)) {
        ++line_number;
        std::string line = trim(strip_comment(raw));
        if (line.empty()) continue;
        if (line.rfind("[[", 0) == 0 &&
            line.size() >= 4 &&
            line.substr(line.size() - 2) == "]]") {
            if (section == Section::Plugin && !finish_plugin()) return false;
            const std::string name = trim(line.substr(2, line.size() - 4));
            target = nullptr;
            feature = nullptr;
            option = nullptr;
            choice = nullptr;
            external_rom = nullptr;
            hd_pack = nullptr;
            if (name == "target") {
                section = Section::Target;
                out.targets.emplace_back();
                target = &out.targets.back();
            } else if (name == "feature") {
                section = Section::Feature;
                out.features.emplace_back();
                feature = &out.features.back();
            } else if (name == "option") {
                section = Section::Option;
                out.options.emplace_back();
                option = &out.options.back();
            } else if (name == "option.choice") {
                if (out.options.empty()) {
                    set_error(error, "option.choice appears before option");
                    return false;
                }
                section = Section::Choice;
                out.options.back().choices.emplace_back();
                option = &out.options.back();
                choice = &option->choices.back();
            } else if (name == "plugin") {
                section = Section::Plugin;
            } else if (name == "external_rom") {
                section = Section::ExternalRom;
                out.external_roms.emplace_back();
                external_rom = &out.external_roms.back();
            } else if (name == "hd_pack") {
                section = Section::HdPack;
                out.hd_packs.emplace_back();
                hd_pack = &out.hd_packs.back();
            } else {
                set_error(error, "unsupported manifest section [[" + name + "]]");
                return false;
            }
            continue;
        }

        const size_t equals = line.find('=');
        if (equals == std::string::npos) {
            set_error(error, "invalid manifest line " +
                             std::to_string(line_number));
            return false;
        }
        const std::string key = trim(line.substr(0, equals));
        const std::string value = trim(line.substr(equals + 1));
        std::string string_value;
        int64_t int_value = 0;
        bool bool_value = false;

        auto string_field = [&](std::string& field) -> bool {
            if (!parse_string(value, string_value)) return false;
            field = string_value;
            return true;
        };

        bool known = true;
        bool parsed = true;
        switch (section) {
            case Section::Package:
                if (key == "format_version") {
                    parsed = parse_int(value, int_value) &&
                             int_value >= 1 && int_value <= 1;
                    if (parsed) out.format_version = (uint32_t)int_value;
                } else if (key == "id") parsed = string_field(out.id);
                else if (key == "version") parsed = string_field(out.version);
                else if (key == "name") parsed = string_field(out.name);
                else if (key == "author") parsed = string_field(out.author);
                else if (key == "description") parsed = string_field(out.description);
                else if (key == "license") parsed = string_field(out.license);
                else if (key == "resolver") {
                    parsed = parse_string(value, string_value) &&
                             string_value == "declarative";
                } else if (key == "save_compatibility") {
                    parsed = parse_string(value, string_value);
                } else known = false;
                break;
            case Section::Target:
                if (!target) parsed = false;
                else if (key == "game_id") parsed = string_field(target->game_id);
                else if (key == "rom_crc32") parsed = string_field(target->rom_crc32);
                else known = false;
                break;
            case Section::Feature:
                feature = out.features.empty() ? nullptr : &out.features.back();
                if (!feature) parsed = false;
                else if (key == "id") parsed = string_field(feature->id);
                else if (key == "name") parsed = string_field(feature->name);
                else if (key == "description") parsed = string_field(feature->description);
                else if (key == "group") parsed = string_field(feature->group);
                else if (key == "exclusive_group") {
                    parsed = string_field(feature->exclusive_group);
                }
                else if (key == "exclusive_groups") {
                    parsed = parse_string_array(value, feature->exclusive_groups);
                }
                else if (key == "requires") {
                    parsed = parse_string_array(value, feature->requirements);
                }
                else if (key == "migrate_from_option") {
                    parsed = string_field(feature->migrate_from_option);
                }
                else if (key == "default_enabled") {
                    parsed = parse_bool(value, bool_value);
                    if (parsed) feature->default_enabled = bool_value;
                }
                else if (key == "experimental") {
                    parsed = parse_bool(value, bool_value);
                    if (parsed) feature->experimental = bool_value;
                }
                else if (key == "camera_controls") {
                    parsed = parse_bool(value, bool_value);
                    if (parsed) feature->camera_controls = bool_value;
                } else known = false;
                break;
            case Section::Option:
                option = out.options.empty() ? nullptr : &out.options.back();
                if (!option) parsed = false;
                else if (key == "feature") parsed = string_field(option->feature_id);
                else if (key == "id") parsed = string_field(option->id);
                else if (key == "label") parsed = string_field(option->label);
                else if (key == "description") parsed = string_field(option->description);
                else if (key == "group") parsed = string_field(option->group);
                else if (key == "type") {
                    parsed = parse_string(value, string_value);
                    if (parsed && string_value == "boolean")
                        option->type = OptionType::Boolean;
                    else if (parsed && string_value == "choice")
                        option->type = OptionType::Choice;
                    else if (parsed && string_value == "integer")
                        option->type = OptionType::Integer;
                    else parsed = false;
                } else if (key == "default") {
                    if (parse_string(value, string_value))
                        option->default_value = string_value;
                    else if (parse_bool(value, bool_value))
                        option->default_value = bool_value ? "true" : "false";
                    else if (parse_int(value, int_value))
                        option->default_value = std::to_string(int_value);
                    else parsed = false;
                } else if (key == "min") {
                    parsed = parse_int(value, option->min_value);
                } else if (key == "max") {
                    parsed = parse_int(value, option->max_value);
                } else if (key == "step") {
                    parsed = parse_int(value, option->step);
                }
                else if (key == "migrate_when_option") parsed = string_field(option->migrate_when_option);
                else if (key == "migrate_when_value") parsed = string_field(option->migrate_when_value);
                else if (key == "migrate_value") parsed = string_field(option->migrate_value);
                else known = false;
                break;
            case Section::Choice:
                option = out.options.empty() ? nullptr : &out.options.back();
                choice = (!option || option->choices.empty())
                    ? nullptr : &option->choices.back();
                if (!choice) parsed = false;
                else if (key == "value") parsed = string_field(choice->value);
                else if (key == "label") parsed = string_field(choice->label);
                else known = false;
                break;
            case Section::Plugin:
                if (key == "feature") parsed = string_field(plugin_feature);
                else if (key == "id") parsed = string_field(plugin_id);
                else if (key == "when_option")
                    parsed = string_field(plugin_when_option);
                else if (key == "when_value")
                    parsed = string_field(plugin_when_value);
                else known = false;
                break;
            case Section::HdPack:
                if (!hd_pack) parsed = false;
                else if (key == "feature") parsed = string_field(hd_pack->feature_id);
                else if (key == "directory") parsed = string_field(hd_pack->directory);
                else if (key == "patch") parsed = string_field(hd_pack->patch);
                else if (key == "patched_rom_crc32") parsed = string_field(hd_pack->patched_rom_crc32);
                else if (key == "source") parsed = string_field(hd_pack->source);
                else if (key == "resource_id") parsed = string_field(hd_pack->resource_id);
                else if (key == "label") parsed = string_field(hd_pack->label);
                else if (key == "description") parsed = string_field(hd_pack->description);
                else if (key == "artwork_provider") parsed = string_field(hd_pack->artwork_provider);
                else if (key == "rules_sha1") parsed = string_field(hd_pack->rules_sha1);
                else if (key == "require_patch") parsed = parse_bool(value, hd_pack->require_patch);
                else known = false;
                break;
            case Section::ExternalRom:
                external_rom = out.external_roms.empty()
                    ? nullptr : &out.external_roms.back();
                if (!external_rom) parsed = false;
                else if (key == "feature")
                    parsed = string_field(external_rom->feature_id);
                else if (key == "id") parsed = string_field(external_rom->id);
                else if (key == "label")
                    parsed = string_field(external_rom->label);
                else if (key == "description")
                    parsed = string_field(external_rom->description);
                else if (key == "format")
                    parsed = string_field(external_rom->format);
                else if (key == "identity")
                    parsed = string_field(external_rom->identity);
                else if (key == "normalized_sha1") {
                    std::vector<std::string> hashes;
                    if (parse_string(value, string_value)) {
                        hashes.push_back(string_value);
                        parsed = true;
                    } else {
                        parsed = parse_string_array(value, hashes);
                    }
                    if (parsed)
                        external_rom->normalized_sha1s = std::move(hashes);
                }
                else if (key == "size") {
                    parsed = parse_int(value, int_value) && int_value > 0;
                    if (parsed) external_rom->size = (uint64_t)int_value;
                } else if (key == "required") {
                    parsed = parse_bool(value, bool_value);
                    if (parsed) external_rom->required = bool_value;
                } else if (key == "shared") {
                    parsed = parse_bool(value, bool_value);
                    if (parsed) external_rom->shared = bool_value;
                } else known = false;
                break;
        }
        if (!known || !parsed) {
            set_error(error, "invalid or unsupported manifest field '" + key +
                             "' on line " + std::to_string(line_number));
            return false;
        }
    }
    if (section == Section::Plugin && !finish_plugin()) return false;

    if (out.format_version != 1 || !valid_id(out.id) ||
        out.version.empty() || out.name.empty() || out.targets.empty() ||
        out.features.empty()) {
        set_error(error, "manifest is missing required package fields");
        return false;
    }
    std::set<std::string> feature_ids;
    for (const Target& item : out.targets) {
        if (item.game_id.empty() || !valid_crc32(item.rom_crc32)) {
            set_error(error, "manifest has an invalid target");
            return false;
        }
    }
    for (const Feature& item : out.features) {
        if (!valid_id(item.id) || item.name.empty() ||
            (!item.exclusive_group.empty() &&
             !valid_id(item.exclusive_group)) ||
            !std::all_of(item.exclusive_groups.begin(), item.exclusive_groups.end(), valid_id) ||
            !std::all_of(item.requirements.begin(), item.requirements.end(),
                [](const std::string& ref) { return reference_parts(ref, 2).size() == 2; }) ||
            (!item.migrate_from_option.empty() && reference_parts(item.migrate_from_option, 3).size() != 3) ||
            !feature_ids.insert(item.id).second) {
            set_error(error, "manifest has an invalid or duplicate feature");
            return false;
        }
    }
    /* State and provider callbacks address owner resources at package scope,
     * so their ids must be package-wide unique rather than merely unique
     * within one feature. This also makes cache/state keys unambiguous. */
    std::map<std::string, const ExternalRom*> resource_ids;
    for (const ExternalRom& item : out.external_roms) {
        const bool hashes_valid = !item.normalized_sha1s.empty() &&
            std::all_of(item.normalized_sha1s.begin(),
                        item.normalized_sha1s.end(), valid_sha1) &&
            std::set<std::string>(item.normalized_sha1s.begin(),
                                  item.normalized_sha1s.end()).size() ==
                item.normalized_sha1s.size();
        if (!find_feature(out, item.feature_id) || !valid_id(item.id) ||
            item.label.empty() || item.identity.empty() || item.size == 0 ||
            (item.format != "raw" && item.format != "n64" &&
             item.format != "nes") ||
            !hashes_valid) {
            set_error(error, "manifest has an invalid external ROM resource");
            return false;
        }
        const auto seen = resource_ids.emplace(item.id, &item);
        if (!seen.second) {
            /* a repeated id is allowed only between shared resources that are identical */
            const ExternalRom& first = *seen.first->second;
            if (!item.shared || !first.shared || item.label != first.label ||
                item.description != first.description || item.format != first.format ||
                item.identity != first.identity || item.size != first.size ||
                item.normalized_sha1s != first.normalized_sha1s ||
                item.required != first.required) {
                set_error(error, "manifest has an invalid external ROM resource");
                return false;
            }
        }
    }
    std::set<std::pair<std::string, std::string>> option_ids;
    std::set<std::string> hd_features;
    for (const HdPack& item : out.hd_packs) {
        Feature* owner = nullptr;
        for (Feature& feature : out.features)
            if (feature.id == item.feature_id) owner = &feature;
        const bool external = item.source == "mesen";
        /* HD resources share the ID namespace without an ExternalRom descriptor. */
        const bool descriptor_valid = external
            ? item.directory.empty() && item.patch.empty() && valid_id(item.resource_id) &&
              !item.label.empty() && resource_ids.emplace(item.resource_id, nullptr).second &&
              (item.patched_rom_crc32.empty() || valid_crc32(item.patched_rom_crc32))
            : item.source.empty() && item.resource_id.empty() && item.rules_sha1.empty() && !item.require_patch && package_relative_path(item.directory) &&
              (item.patch.empty() || package_relative_path(item.patch)) &&
              (item.patch.empty() == item.patched_rom_crc32.empty()) &&
              (item.patch.empty() || valid_crc32(item.patched_rom_crc32));
        const auto rules = comma_list(item.rules_sha1);
        if (!owner || !descriptor_valid || !std::all_of(rules.begin(), rules.end(), valid_sha1) ||
            (!item.artwork_provider.empty() && (!external || item.require_patch ||
                                               !item.patch.empty() || !item.patched_rom_crc32.empty() ||
                                               !valid_id(item.artwork_provider))) ||
            !hd_features.insert(item.feature_id).second) {
            set_error(error, "manifest has an invalid HD pack descriptor");
            return false;
        }
        /* Packages select the shared, statically linked implementation. */
        owner->plugins.push_back(PluginRef{"nesrecomp.hd-pack", {}, {}});
    }
    for (const Option& item : out.options) {
        if (!find_feature(out, item.feature_id) || !valid_id(item.id) ||
            item.label.empty() ||
            !option_ids.insert({item.feature_id, item.id}).second ||
            !validate_option_value(item, item.default_value, error)) {
            if (error && error->empty())
                *error = "manifest has an invalid option";
            return false;
        }
        if (item.type == OptionType::Choice &&
            (item.choices.empty() ||
             std::any_of(item.choices.begin(), item.choices.end(),
                         [](const Choice& c) {
                             return c.value.empty() || c.label.empty();
                         }))) {
            set_error(error, "choice option has no valid choices");
            return false;
        }
    }
    for (const Option& item : out.options) {
        if (item.migrate_when_option.empty() && item.migrate_when_value.empty() && item.migrate_value.empty())
            continue;
        const Option* source = find_option(out, item.feature_id, item.migrate_when_option);
        if (!source || source == &item ||
            !validate_option_value(*source, item.migrate_when_value, nullptr) ||
            !validate_option_value(item, item.migrate_value, nullptr)) {
            set_error(error, "option '" + item.id + "' has an invalid migration");
            return false;
        }
    }
    /*
     * Plugin conditions are resolved against declared options at load time,
     * not at activation, so a typo in when_option/when_value surfaces as a
     * manifest diagnostic instead of a feature that silently does nothing.
     */
    for (const Feature& item : out.features) {
        for (const PluginRef& plugin : item.plugins) {
            if (plugin.when_option.empty()) continue;
            const Option* conditioned =
                find_option(out, item.id, plugin.when_option);
            if (!conditioned) {
                set_error(error, "plugin condition references unknown option '" +
                                 plugin.when_option + "'");
                return false;
            }
            if (!validate_option_value(*conditioned, plugin.when_value,
                                       error)) {
                if (error && error->empty())
                    *error = "plugin condition has an invalid option value";
                return false;
            }
        }
    }
    return true;
}

const Package* selected_package(const Runtime& runtime,
                                const std::string& id) {
    const auto packages = runtime.packages.find(id);
    if (packages == runtime.packages.end() || packages->second.empty())
        return nullptr;
    const auto selection = runtime.selections.find(id);
    if (selection != runtime.selections.end() &&
        !selection->second.version.empty()) {
        const auto version =
            packages->second.find(selection->second.version);
        if (version != packages->second.end()) return &version->second;
    }
    return &packages->second.rbegin()->second;
}

PackageSelection& package_selection(Runtime& runtime,
                                    const Package& package) {
    PackageSelection& selection = runtime.selections[package.id];
    if (selection.version.empty()) selection.version = package.version;
    return selection;
}

bool feature_enabled(Runtime& runtime, const Package& package,
                     const Feature& feature) {
    PackageSelection& package_state = package_selection(runtime, package);
    FeatureSelection& selection = package_state.features[feature.id];
    if (!selection.has_enabled)
        selection.enabled = feature.default_enabled;
    return selection.enabled;
}

std::string option_value(Runtime& runtime, const Package& package,
                         const Feature& feature, const Option& option) {
    PackageSelection& package_state = package_selection(runtime, package);
    FeatureSelection& selection = package_state.features[feature.id];
    const auto value = selection.values.find(option.id);
    return value == selection.values.end() ? option.default_value :
                                             value->second;
}

bool target_matches(const Package& package, const Runtime& runtime) {
    return std::any_of(
        package.targets.begin(), package.targets.end(),
        [&](const Target& target) {
            return target.game_id == runtime.game_id &&
                   target.rom_crc32 == runtime.rom_crc32;
        });
}

using FeatureKey = std::pair<std::string, std::string>;

bool catalog_has_requirements(const Runtime& runtime) {
    for (const auto& [id, versions] : runtime.packages) {
        (void)versions;
        const Package* package = selected_package(runtime, id);
        if (package) for (const Feature& feature : package->features)
            if (!feature.requirements.empty()) return true;
    }
    return false;
}

bool requirement_order(Runtime& runtime, const FeatureKey& key,
                       const FeatureKey& root, std::set<FeatureKey>& visiting,
                       std::set<FeatureKey>& done, std::vector<FeatureKey>& order,
                       std::vector<Diagnostic>& diagnostics) {
    if (done.count(key)) return true;
    const Package* package = selected_package(runtime, key.first);
    const Feature* feature = package ? find_feature(*package, key.second) : nullptr;
    auto fail = [&](const std::string& message) {
        diagnostics.push_back({root.first, root.second, key.first, key.second,
                               "dependency", message + ": " + key.first + "/" + key.second});
        return false;
    };
    if (!feature || !target_matches(*package, runtime))
        return fail("Required mod is missing or does not support this game");
    if (visiting.count(key)) return fail("Mod dependency cycle");
    if (visiting.size() >= 64) return fail("Mod dependency chain is too deep");
    visiting.insert(key);
    for (const std::string& ref : feature->requirements) {
        const auto parts = reference_parts(ref, 2);
        if (!requirement_order(runtime, {parts[0], parts[1]}, root,
                               visiting, done, order, diagnostics)) {
            visiting.erase(key);
            return false;
        }
    }
    visiting.erase(key);
    done.insert(key);
    order.push_back(key);
    return true;
}

bool resolve_requirements(Runtime& runtime, std::vector<FeatureKey>& order,
                          std::vector<Diagnostic>& diagnostics) {
    if (!catalog_has_requirements(runtime)) return true;
    std::set<FeatureKey> visiting, done;
    bool ok = true, active_requirements = false;
    for (const auto& [id, versions] : runtime.packages) {
        (void)versions;
        const Package* package = selected_package(runtime, id);
        if (!package) continue;
#if defined(CYC_MULTI_IMAGE)
        if (!target_matches(*package, runtime)) continue;
#endif
        for (const Feature& feature : package->features) {
            if (!feature_enabled(runtime, *package, feature)) continue;
            active_requirements |= !feature.requirements.empty();
            const FeatureKey key{package->id, feature.id};
            if (!requirement_order(runtime, key, key, visiting, done, order, diagnostics)) ok = false;
        }
    }
    if (ok) for (const FeatureKey& key : order) {
        const Package* package = selected_package(runtime, key.first);
        auto& selection = package_selection(runtime, *package).features[key.second];
        selection.enabled = selection.has_enabled = true;
    }
    if (!active_requirements) order.clear();
    return ok;
}

/* Move a former boolean option to a first-class feature once. Explicit new
 * selections win; matching declared options carry across without erasing the
 * old profile, resources, or other feature choices. */
void migrate_feature_selections(Runtime& runtime) {
    for (const auto& [id, versions] : runtime.packages) {
        (void)versions;
        const Package* package = selected_package(runtime, id);
        if (!package) continue;
        for (const Feature& feature : package->features) {
            if (feature.migrate_from_option.empty()) continue;
            const auto parts = reference_parts(feature.migrate_from_option, 3);
            auto source_package = runtime.selections.find(parts[0]);
            if (source_package == runtime.selections.end()) continue;
            auto source = source_package->second.features.find(parts[1]);
            if (source == source_package->second.features.end()) continue;
            const auto old = source->second.values.find(parts[2]);
            if (old == source->second.values.end() || (old->second != "true" && old->second != "false")) continue;
            const FeatureSelection previous = source->second;
            auto& next = package_selection(runtime, *package).features[feature.id];
            if (next.has_enabled) continue;
            next.enabled = previous.enabled && old->second == "true";
            next.has_enabled = true;
            for (const Option& option : package->options) {
                if (option.feature_id != feature.id || next.values.count(option.id)) continue;
                const auto value = previous.values.find(option.id);
                if (value != previous.values.end() && validate_option_value(option, value->second, nullptr))
                    next.values[option.id] = value->second;
            }
        }
        /* The settled value is stored either way, so a later change of the
         * other option never looks like an older profile. */
        for (const Option& option : package->options) {
            if (option.migrate_when_option.empty()) continue;
            auto& values = package_selection(runtime, *package).features[option.feature_id].values;
            if (values.count(option.id)) continue;
            const auto saved = values.find(option.migrate_when_option);
            values[option.id] = saved != values.end() && saved->second == option.migrate_when_value
                ? option.migrate_value : option.default_value;
        }
    }
}

Validation validate(Runtime& runtime) {
    Validation result;
    std::vector<FeatureKey> order;
    result.ok = resolve_requirements(runtime, order, result.diagnostics);
    std::map<std::string, ResolvedPlugin> claimed;
    std::map<std::string, std::pair<std::string, std::string>>
        claimed_exclusive_groups;
    for (const auto& [id, versions] : runtime.packages) {
        (void)versions;
        const Package* package = selected_package(runtime, id);
        if (!package) continue;
#if defined(CYC_MULTI_IMAGE)
        if (!target_matches(*package, runtime)) continue;
#endif
        for (const Feature& feature : package->features) {
            if (!feature_enabled(runtime, *package, feature)) continue;
            if (!feature_resources_valid(runtime, *package, feature, false,
                                         &result.diagnostics)) {
                result.ok = false;
                continue;
            }
            if (!target_matches(*package, runtime)) {
                result.ok = false;
                result.diagnostics.push_back({
                    package->id, feature.id, {}, {},
                    "target:" + runtime.game_id,
                    "This feature does not support the selected stock ROM."
                });
                continue;
            }
            std::set<std::string> groups(feature.exclusive_groups.begin(), feature.exclusive_groups.end());
            if (!feature.exclusive_group.empty()) groups.insert(feature.exclusive_group);
            for (const std::string& group : groups) {
                const auto prior = claimed_exclusive_groups.find(
                    group);
                if (prior != claimed_exclusive_groups.end()) {
                    result.ok = false;
                    result.diagnostics.push_back({
                        package->id, feature.id,
                        prior->second.first, prior->second.second,
                        "exclusive-group:" + group,
                        "Only one feature in this exclusive group may be enabled."
                    });
                    result.diagnostics.push_back({
                        prior->second.first, prior->second.second,
                        package->id, feature.id,
                        "exclusive-group:" + group,
                        "Only one feature in this exclusive group may be enabled."
                    });
                } else {
                    claimed_exclusive_groups.emplace(
                        group,
                        std::make_pair(package->id, feature.id));
                }
            }
            for (const PluginRef& plugin : feature.plugins) {
                /*
                 * Skip variants the player did not select.  This runs before
                 * the duplicate-claim check below so sibling variants of one
                 * choice option never collide with each other.
                 */
                if (!plugin.when_option.empty()) {
                    const Option* conditioned =
                        find_option(*package, feature.id, plugin.when_option);
                    if (!conditioned) continue;
                    if (option_value(runtime, *package, feature,
                                     *conditioned) != plugin.when_value)
                        continue;
                }
                const std::string& plugin_id = plugin.id;
                const auto registered = registered_plugins().find(plugin_id);
                if (registered == registered_plugins().end() ||
                    !registered->second.activation) {
                    result.ok = false;
                    result.diagnostics.push_back({
                        package->id, feature.id, {}, {},
                        "plugin:" + plugin_id,
                        "The executable does not provide this trusted plugin."
                    });
                    continue;
                }
                ResolvedPlugin candidate{
                    plugin_id, package->id, feature.id,
                    registered->second.activation
                };
                const auto prior = claimed.find(plugin_id);
                if (prior != claimed.end()) {
                    result.ok = false;
                    result.diagnostics.push_back({
                        package->id, feature.id,
                        prior->second.package_id, prior->second.feature_id,
                        "plugin:" + plugin_id,
                        "Two enabled features claim the same trusted plugin."
                    });
                    result.diagnostics.push_back({
                        prior->second.package_id, prior->second.feature_id,
                        package->id, feature.id,
                        "plugin:" + plugin_id,
                        "Two enabled features claim the same trusted plugin."
                    });
                    continue;
                }
                claimed.emplace(plugin_id, candidate);
            }
        }
    }
    for (const auto& [id, plugin] : claimed) {
        (void)id;
        result.plugins.push_back(plugin);
    }
    if (result.ok && !order.empty()) {
        /* Retain historical plugin-ID priority for unrelated features; only
         * move prerequisites ahead of the plugins that require them. */
        std::set<FeatureKey> visiting, done;
        order.clear();
        for (const ResolvedPlugin& plugin : result.plugins) {
            const FeatureKey key{plugin.package_id, plugin.feature_id};
            requirement_order(runtime, key, key, visiting, done, order, result.diagnostics);
        }
        std::map<FeatureKey, size_t> rank;
        for (size_t i = 0; i < order.size(); ++i) rank[order[i]] = i;
        std::stable_sort(result.plugins.begin(), result.plugins.end(),
            [&](const ResolvedPlugin& a, const ResolvedPlugin& b) {
                return rank.at({a.package_id, a.feature_id}) < rank.at({b.package_id, b.feature_id});
            });
    }
    return result;
}

/* The UI's resource cache is deliberately not an authority at PLAY. Snapshot
 * only resources owned by features that resolved to a trusted activation
 * callback, and force the final hash now. This gives plugins a stable,
 * committed path without exposing staged or unrelated owner-ROM selections. */
bool snapshot_committed_external_rom_paths(Runtime& runtime,
                                           const Validation& plan,
                                           std::string* error) {
    std::map<std::string, std::string> snapshot;
    std::set<std::pair<std::string, std::string>> seen_features;
    for (const ResolvedPlugin& plugin : plan.plugins) {
        const auto feature_key =
            std::make_pair(plugin.package_id, plugin.feature_id);
        if (!seen_features.insert(feature_key).second) continue;
        const Package* package = selected_package(runtime, plugin.package_id);
        if (!package) {
            set_error(error, "Committed plugin package is unavailable.");
            return false;
        }
        const Feature* feature = find_feature(*package, plugin.feature_id);
        if (!feature || !feature_enabled(runtime, *package, *feature)) {
            set_error(error, "Committed plugin feature is unavailable.");
            return false;
        }
        const PackageSelection& selection = package_selection(runtime, *package);
        for (const ExternalRom& resource : package->external_roms) {
            if (resource.feature_id != feature->id) continue;
            /* An unselected optional resource simply has no committed path;
             * the plugin sees NULL and runs without it. */
            if (!resource.required &&
                !external_rom_selected(runtime, *package, resource))
                continue;
            const ResourceVerdict verdict =
                verify_external_rom(runtime, *package, resource, true);
            if (!verdict.verified) {
                set_error(error, resource.label + ": " + verdict.status);
                return false;
            }
            const auto path = selection.resources.find(resource.id);
            if (path == selection.resources.end() || path->second.empty()) {
                set_error(error, resource.label + ": Not selected");
                return false;
            }
            snapshot.emplace(external_rom_key(package->id, feature->id,
                                               resource.id), path->second);
        }
    }
    runtime.committed_external_rom_paths = std::move(snapshot);
    return true;
}

bool scan(Runtime& runtime, std::string* error) {
    runtime.packages.clear();
    runtime.content_digests.clear();
    const fs::path packages_root = runtime.root / "packages";
    std::error_code ec;
    fs::create_directories(packages_root, ec);
    if (ec) {
        set_error(error, "cannot create mods directory: " + ec.message());
        return false;
    }
    for (const fs::directory_entry& package_dir :
         fs::directory_iterator(packages_root, ec)) {
        if (ec) break;
        if (!package_dir.is_directory()) continue;
        for (const fs::directory_entry& version_dir :
             fs::directory_iterator(package_dir.path(), ec)) {
            if (ec) break;
            if (!version_dir.is_directory()) continue;
            const fs::path manifest = version_dir.path() / "manifest.toml";
            if (!fs::is_regular_file(manifest)) continue;
            Package package;
            if (!read_manifest(manifest, package, error)) return false;
            if (package.id != package_dir.path().filename().string() ||
                package.version != version_dir.path().filename().string()) {
                set_error(error, "package directory does not match manifest: " +
                                 manifest.string());
                return false;
            }
            package.root = version_dir.path();
            runtime.packages[package.id][package.version] = std::move(package);
        }
        if (ec) break;
    }
    if (ec) {
        set_error(error, "cannot scan mods directory: " + ec.message());
        return false;
    }
    return true;
}

bool load_state(Runtime& runtime, std::string* error) {
    runtime.selections.clear();
    const fs::path path = runtime.root / "state.toml";
    if (!fs::exists(path)) return true;
    std::ifstream file(path);
    if (!file) {
        set_error(error, "cannot read mod state");
        return false;
    }
    enum class Section { Root, Package, Feature, Values, Resource };
    Section section = Section::Root;
    std::string current_package;
    std::string current_feature;
    std::string current_resource;
    std::string raw;
    while (std::getline(file, raw)) {
        const std::string line = trim(strip_comment(raw));
        if (line.empty()) continue;
        if (line == "[[package]]") {
            section = Section::Package;
            current_package.clear();
            current_feature.clear();
            current_resource.clear();
            continue;
        }
        if (line == "[[feature]]") {
            section = Section::Feature;
            current_package.clear();
            current_feature.clear();
            current_resource.clear();
            continue;
        }
        if (line == "[[resource]]") {
            section = Section::Resource;
            current_package.clear();
            current_feature.clear();
            current_resource.clear();
            continue;
        }
        if (line == "[feature.values]") {
            section = Section::Values;
            continue;
        }
        const size_t equals = line.find('=');
        if (equals == std::string::npos) continue;
        const std::string key = trim(line.substr(0, equals));
        const std::string value = trim(line.substr(equals + 1));
        std::string parsed;
        bool enabled = false;
        if (section == Section::Root) continue;
        if (section == Section::Package) {
            if (key == "id" && parse_string(value, current_package)) {
                runtime.selections[current_package];
            } else if (key == "version" && !current_package.empty() &&
                       parse_string(value, parsed)) {
                runtime.selections[current_package].version = parsed;
            }
            continue;
        }
        if (section == Section::Feature) {
            if (key == "package_id" && parse_string(value, current_package)) {
                runtime.selections[current_package];
            } else if (key == "id" && parse_string(value, current_feature)) {
                if (!current_package.empty())
                    runtime.selections[current_package].features[current_feature];
            } else if (key == "enabled" && !current_package.empty() &&
                       !current_feature.empty() &&
                       parse_bool(value, enabled)) {
                FeatureSelection& selection =
                    runtime.selections[current_package].features[current_feature];
                selection.enabled = enabled;
                selection.has_enabled = true;
            }
            continue;
        }
        if (section == Section::Resource) {
            if (key == "package_id" && parse_string(value, current_package)) {
                runtime.selections[current_package];
            } else if (key == "id" && !current_package.empty() &&
                       parse_string(value, current_resource)) {
                runtime.selections[current_package].resources[current_resource];
            } else if (key == "path" && !current_package.empty() &&
                       !current_resource.empty() && parse_string(value, parsed)) {
                runtime.selections[current_package]
                    .resources[current_resource] = parsed;
            } else if (key == "imported" && !current_package.empty() &&
                       !current_resource.empty() && parse_string(value, parsed) && valid_sha1(parsed)) {
                runtime.selections[current_package].imported_resources[current_resource] = parsed;
            }
            continue;
        }
        if (section == Section::Values && !current_package.empty() &&
            !current_feature.empty() && parse_string(value, parsed)) {
            runtime.selections[current_package]
                .features[current_feature].values[key] = parsed;
        }
    }
    return true;
}

std::string quote_toml(const std::string& value) {
    std::string out = "\"";
    for (char c : value) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

bool save_state(Runtime& runtime, std::string* error) {
    std::error_code ec;
    fs::create_directories(runtime.root, ec);
    const fs::path temp = runtime.root / "state.toml.tmp";
    const fs::path output = runtime.root / "state.toml";
    std::ofstream file(temp, std::ios::trunc);
    if (!file) {
        set_error(error, "cannot write mod state");
        return false;
    }
    file << "format_version = 1\n";
    for (const auto& [package_id, selection] : runtime.selections) {
        file << "\n[[package]]\nid = " << quote_toml(package_id)
             << "\nversion = " << quote_toml(selection.version) << "\n";
    }
    for (const auto& [package_id, selection] : runtime.selections) {
        for (const auto& [feature_id, feature] : selection.features) {
            file << "\n[[feature]]\npackage_id = " << quote_toml(package_id)
                 << "\nid = " << quote_toml(feature_id)
                 << "\nenabled = " << (feature.enabled ? "true" : "false")
                 << "\n";
            if (!feature.values.empty()) {
                file << "\n[feature.values]\n";
                for (const auto& [key, value] : feature.values)
                    file << key << " = " << quote_toml(value) << "\n";
            }
        }
        for (const auto& [resource_id, path] : selection.resources) {
            if (path.empty()) continue;
            file << "\n[[resource]]\npackage_id = " << quote_toml(package_id)
                 << "\nid = " << quote_toml(resource_id)
                 << "\npath = " << quote_toml(path) << "\n";
            const auto imported = selection.imported_resources.find(resource_id);
            if (imported != selection.imported_resources.end())
                file << "imported = " << quote_toml(imported->second) << "\n";
        }
    }
    file.close();
    if (!file) {
        set_error(error, "cannot finish writing mod state");
        return false;
    }
    fs::rename(temp, output, ec);
    if (ec) {
        fs::remove(output, ec);
        ec.clear();
        fs::rename(temp, output, ec);
    }
    if (ec) {
        set_error(error, "cannot publish mod state: " + ec.message());
        return false;
    }
    return true;
}

bool read_file(const fs::path& path, std::vector<uint8_t>& out,
               std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        set_error(error, "cannot open " + path.string());
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size < 0 || (uint64_t)size > kMaxArchiveBytes) {
        set_error(error, "archive is too large");
        return false;
    }
    in.seekg(0);
    out.resize((size_t)size);
    if (!out.empty() && !in.read((char*)out.data(), size)) {
        set_error(error, "cannot read " + path.string());
        return false;
    }
    return true;
}

uint32_t rol32(uint32_t value, unsigned bits) {
    return (value << bits) | (value >> (32 - bits));
}

class Sha1 {
public:
    void update(const uint8_t* data, size_t size) {
        bytes_ += size;
        while (size) {
            if (!held_ && size >= 64) { block(data); data += 64; size -= 64; continue; }
            const size_t n = std::min(size, sizeof(hold_) - held_);
            std::memcpy(hold_ + held_, data, n);
            held_ += n; data += n; size -= n;
            if (held_ == 64) { block(hold_); held_ = 0; }
        }
    }
    std::string hex() {
        const uint64_t bits = bytes_ * 8u;
        const uint8_t one = 0x80, zero = 0;
        update(&one, 1);
        while (held_ != 56) update(&zero, 1);
        uint8_t length[8];
        for (int i = 0; i < 8; ++i) length[i] = (uint8_t)(bits >> (56 - 8 * i));
        update(length, sizeof(length));
        char out[41];
        std::snprintf(out, sizeof(out), "%08x%08x%08x%08x%08x", h_[0], h_[1], h_[2], h_[3], h_[4]);
        return out;
    }
private:
    void block(const uint8_t* data) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = ((uint32_t)data[i * 4] << 24) | ((uint32_t)data[i * 4 + 1] << 16) |
                   ((uint32_t)data[i * 4 + 2] << 8) | data[i * 4 + 3];
        for (int i = 16; i < 80; ++i)
            w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3], e = h_[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const uint32_t temp = rol32(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol32(b, 30); b = a; a = temp;
        }
        h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d; h_[4] += e;
    }
    uint32_t h_[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint8_t hold_[64];
    size_t held_ = 0;
    uint64_t bytes_ = 0;
};

std::string sha1_hex(const std::vector<uint8_t>& input) {
    Sha1 sha;
    sha.update(input.data(), input.size());
    return sha.hex();
}

bool sha1_file(const fs::path& path, std::string& out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> chunk(256 * 1024);
    Sha1 sha;
    while (in) {
        in.read((char*)chunk.data(), (std::streamsize)chunk.size());
        sha.update(chunk.data(), (size_t)in.gcount());
    }
    if (!in.eof()) { set_error(error, "cannot read " + path.string()); return false; }
    out = sha.hex();
    return true;
}

/* Validate every path component, including directory links, before opening
 * package assets. The package root may be relocated without changing identity. */
bool hd_path_is_link(const fs::path& path, std::error_code& ec) {
    if (fs::is_symlink(fs::symlink_status(path, ec)) || ec) return true;
#if defined(_WIN32)
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        ec = std::error_code((int)GetLastError(), std::system_category()); return true;
    }
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) return true;
#endif
    return false;
}

bool package_file_path(const Package& package, const std::string& relative,
                       fs::path& out, std::string* error, const std::string& what) {
    if (!package_relative_path(relative)) {
        set_error(error, what + " path must be relative to its package");
        return false;
    }
    std::error_code ec;
    out = package.root;
    if (hd_path_is_link(out, ec)) {
        set_error(error, what + " root is missing or is a link"); return false;
    }
    for (const auto& component : fs::path(relative)) {
        out /= component;
        const auto status = fs::symlink_status(out, ec);
        if (ec || !fs::exists(status) || hd_path_is_link(out, ec)) {
            set_error(error, what + " is missing or is a link: " + relative);
            return false;
        }
    }
    return true;
}

bool hd_asset_path(const Package& package, const std::string& relative,
                   fs::path& out, std::string* error) {
    return package_file_path(package, relative, out, error, "HD pack asset");
}

bool snapshot_hd_pack(Runtime& runtime, const Validation& plan,
                      const fs::path& rom, std::string* error) {
    for (const ResolvedPlugin& plugin : plan.plugins) {
        if (plugin.id != "nesrecomp.hd-pack") continue;
        const Package* package = selected_package(runtime, plugin.package_id);
        if (!package) return false;
        const HdPack* descriptor = nullptr;
        for (const HdPack& item : package->hd_packs)
            if (item.feature_id == plugin.feature_id) descriptor = &item;
        if (!descriptor) { set_error(error, "HD pack feature has no asset descriptor"); return false; }
        fs::path directory;
        ImportedHdPack imported;
        std::string patch_relative = descriptor->patch;
        if (descriptor->source == "mesen") {
            const ResourceVerdict verdict = verify_hd_source(runtime, *package, *descriptor, true);
            const std::string key = external_rom_key(package->id, descriptor->feature_id, descriptor->resource_id);
            const auto ready = runtime.imported_hd_packs.find(key);
            if (!verdict.verified || ready == runtime.imported_hd_packs.end()) {
                set_error(error, descriptor->label + ": " + verdict.status); return false;
            }
            imported = ready->second;
            directory = imported.directory;
            /* A qualified artwork-only feature intentionally consumes just the
             * art. Other recipes apply the download's IPS for this ROM below. */
        } else if (!hd_asset_path(*package, descriptor->directory, directory, error)) return false;
        std::error_code ec;
        if (!fs::is_directory(directory, ec) || !fs::is_regular_file(directory / "hires.txt", ec)) {
            set_error(error, "HD pack directory must contain hires.txt"); return false;
        }
        std::vector<fs::path> files;
        uint64_t bytes = 0;
        size_t entries = 0;
        for (fs::recursive_directory_iterator it(directory, ec), end; it != end && !ec; it.increment(ec)) {
            const auto status = it->symlink_status(ec);
            if (ec || hd_path_is_link(it->path(), ec) || it.depth() > 8 || ++entries > kMaxArchiveFiles ||
                (!fs::is_regular_file(status) && !fs::is_directory(status))) {
                set_error(error, "HD pack assets must be ordinary files and directories"); return false;
            }
            if (!fs::is_regular_file(status)) continue;
            bytes += it->file_size(ec);
            files.push_back(it->path());
            if (ec || bytes > kMaxArchiveBytes || files.size() > kMaxArchiveFiles) {
                set_error(error, "HD pack exceeds package asset limits"); return false;
            }
        }
        if (ec) { set_error(error, "Cannot inspect HD pack assets: " + ec.message()); return false; }
        std::sort(files.begin(), files.end());
        std::vector<uint8_t> identity;
        auto add = [&](const std::string& value) { identity.insert(identity.end(), value.begin(), value.end()); identity.push_back(0); };
        add(package->id); add(package->version); add(plugin.feature_id);
        add(runtime.game_id); add(runtime.rom_crc32);
        add(descriptor->directory); add(descriptor->patched_rom_crc32);
        if (imported.artwork_provider) add(imported.artwork_provider->id);
        std::vector<uint8_t> content;
        for (const auto& file : files) {
            std::string hash;
            if (!sha1_file(file, hash, error)) return false;
            add(file.lexically_relative(directory).generic_string()); add(hash);
        }
        std::vector<uint8_t> payload, original_payload, patched_image;
        if (patch_relative.empty() && descriptor->artwork_provider.empty() && !imported.patches.empty()) {
            if (rom.empty() || !read_file(rom, content, error)) {
                set_error(error, "HD overlay requires the verified original iNES image"); return false;
            }
            const std::string hash = sha1_hex(content);
            for (const auto& patch : imported.patches)
                if (patch.rom_sha1 == hash && patch_relative.empty()) patch_relative = patch.file;
            if (patch_relative.empty()) {
                set_error(error, "The selected Mesen pack requires a different original ROM revision"); return false;
            }
        }
        if (!patch_relative.empty()) {
            fs::path patch_path;
            Package asset_owner = *package;
            if (descriptor->source == "mesen") asset_owner.root = directory;
            if (!hd_asset_path(asset_owner, patch_relative, patch_path, error) ||
                !read_file(patch_path, content, error)) return false;
            add(patch_relative); add(sha1_hex(content));
            std::vector<uint8_t> image;
            if (rom.empty() || !read_file(rom, image, error) || image.size() < 16 ||
                std::memcmp(image.data(), "NES\x1a", 4)) {
                set_error(error, "HD overlay requires the verified original iNES image"); return false;
            }
            const size_t start = 16 + ((image[6] & 4) ? 512 : 0);
            if (start > image.size()) {
                set_error(error, "The original image has a truncated trainer"); return false;
            }
            const std::vector<uint8_t> original = image;
            if (!hd_apply_ips(content, image, error)) return false;
            /* The same cartridge gets its new bytes under a guard. One of another
             * size or board is a cartridge of its own, inserted in its place. */
            const bool same_board = image.size() == original.size() &&
                std::equal(image.begin(), image.begin() + start, original.begin());
            if (image.size() <= 16 || std::memcmp(image.data(), "NES\x1a", 4)) {
                set_error(error, "The HD pack's patch does not give a valid cartridge image"); return false;
            }
            char crc[9]; std::snprintf(crc, sizeof(crc), "%08x", crc32_compute(image.data()+16, image.size()-16));
            if (!descriptor->patched_rom_crc32.empty() && descriptor->patched_rom_crc32 != crc) {
                set_error(error, "HD overlay does not match its declared CRC32"); return false;
            }
            if (same_board) {
                original_payload.assign(original.begin() + start, original.end());
                payload.assign(image.begin() + start, image.end());
            } else patched_image = std::move(image);
        } else if (descriptor->require_patch || !descriptor->patched_rom_crc32.empty()) {
            set_error(error, "The selected Mesen pack is missing its required IPS patch"); return false;
        } else if (!imported.supported_roms.empty()) {
            std::vector<uint8_t> image;
            if (rom.empty() || !read_file(rom, image, error) ||
                std::find(imported.supported_roms.begin(), imported.supported_roms.end(), sha1_hex(image)) == imported.supported_roms.end()) {
                set_error(error, "The selected Mesen pack does not support this original ROM revision"); return false;
            }
        }
        const std::string hash = sha1_hex(identity);
        runtime.committed_hd_directory = directory.string();
        if (runtime.committed_hd_directory.size() >= 512) {
            set_error(error, "HD pack directory path is too long for the renderer"); return false;
        }
        runtime.committed_hd_key = package->id + ":" + package->version + ":" + plugin.feature_id;
        runtime.committed_hd.directory = runtime.committed_hd_directory.c_str();
        runtime.committed_hd.artwork_provider = imported.artwork_provider;
        runtime.committed_hd_payload = std::move(payload);
        runtime.committed_hd_original_payload = std::move(original_payload);
        runtime.committed_hd.patched_payload = runtime.committed_hd_payload.empty() ? nullptr : runtime.committed_hd_payload.data();
        runtime.committed_hd.original_payload = runtime.committed_hd_original_payload.empty() ? nullptr : runtime.committed_hd_original_payload.data();
        runtime.committed_hd.payload_size = (uint32_t)runtime.committed_hd_payload.size();
        runtime.committed_hd_image = std::move(patched_image);
        runtime.committed_hd.patched_image = runtime.committed_hd_image.empty() ? nullptr : runtime.committed_hd_image.data();
        runtime.committed_hd.image_size = (uint32_t)runtime.committed_hd_image.size();
        for (unsigned i = 0; i < 20; ++i)
            runtime.committed_hd.fingerprint[i] = (uint8_t)std::strtoul(hash.substr(i*2, 2).c_str(), nullptr, 16);
        return true;
    }
    return true;
}

bool external_rom_selected(Runtime& runtime, const Package& package,
                           const ExternalRom& resource) {
    const PackageSelection& selection = package_selection(runtime, package);
    const auto selected = selection.resources.find(resource.id);
    return selected != selection.resources.end() && !selected->second.empty();
}

ResourceVerdict verify_external_rom(Runtime& runtime,
                                    const Package& package,
                                    const ExternalRom& resource,
                                    bool force) {
    PackageSelection& selection = package_selection(runtime, package);
    const auto selected = selection.resources.find(resource.id);
    const std::string path = selected == selection.resources.end()
        ? std::string() : selected->second;
    ResourceVerdict result;
    if (path.empty()) {
        result.status = resource.required
            ? "Not selected — required before enabling"
            : "Not selected — optional";
        return result;
    }
    std::error_code ec;
    const fs::path file_path(path);
    const uintmax_t size = fs::file_size(file_path, ec);
    if (ec) {
        result.status = "Cannot read selected file";
        return result;
    }
    const fs::file_time_type modified = fs::last_write_time(file_path, ec);
    if (ec) {
        result.status = "Cannot inspect selected file";
        return result;
    }
    /* A resource id can be reused by a later package version with a different
     * supported ROM revision. Bind the cache to the manifest identity as well
     * as the selected path metadata, so version selection cannot reuse a
     * verdict computed under an older whitelist. */
    std::string cache_key = package.id + ":" + package.version + ":" +
        resource.id;
    for (const std::string& hash : resource.normalized_sha1s)
        cache_key += ":" + hash;
    ResourceCache& cache = runtime.resource_cache[cache_key];
    if (!force && cache.populated && cache.path == path &&
        cache.size == size && cache.modified == modified)
        return cache.verdict;

    if (resource.format != "nes" && size != resource.size) {
        result.status = "Wrong size — expected " +
            std::to_string(resource.size) + " bytes";
    } else {
        std::vector<uint8_t> bytes;
        std::string error;
        if (!read_file(file_path, bytes, &error) ||
            (resource.format == "n64" && bytes.size() < 4)) {
            result.status = "Cannot read selected file";
        } else {
            /* ResourceVerdict's UI default is "Not selected". From this
             * point the file is readable, so an empty status means no format
             * validation error and lets each normalizer compose checks. */
            result.status.clear();
            if (resource.format == "n64") {
                const uint32_t magic = ((uint32_t)bytes[0] << 24) |
                                       ((uint32_t)bytes[1] << 16) |
                                       ((uint32_t)bytes[2] << 8) | bytes[3];
                if (magic == 0x37804012u) {
                    for (size_t i = 0; i + 1 < bytes.size(); i += 2)
                        std::swap(bytes[i], bytes[i + 1]);
                } else if (magic == 0x40123780u) {
                    for (size_t i = 0; i + 3 < bytes.size(); i += 4) {
                        std::swap(bytes[i], bytes[i + 3]);
                        std::swap(bytes[i + 1], bytes[i + 2]);
                    }
                } else if (magic != 0x80371240u) {
                    result.status = "Unrecognized N64 ROM byte order";
                }
            } else if (resource.format == "nes") {
                /* Hash NES cartridge payloads independently of the container
                 * header. This accepts canonical iNES 1.0/2.0 dumps and a
                 * headerless payload while rejecting trainers, truncated
                 * images, trailing copier data, and NES 2.0 exponent sizes.
                 * The manifest's size is the normalized PRG+CHR byte count. */
                if (bytes.size() >= 16 && bytes[0] == 'N' && bytes[1] == 'E' &&
                    bytes[2] == 'S' && bytes[3] == 0x1A) {
                    if (bytes[6] & 0x04) {
                        result.status = "Trainer-bearing NES ROMs are unsupported";
                    } else {
                        uint32_t prg_units = bytes[4];
                        uint32_t chr_units = bytes[5];
                        const bool nes2 = (bytes[7] & 0x0C) == 0x08;
                        if (nes2) {
                            const uint8_t prg_hi = bytes[9] & 0x0F;
                            const uint8_t chr_hi = bytes[9] >> 4;
                            if (prg_hi == 0x0F || chr_hi == 0x0F) {
                                result.status =
                                    "NES 2.0 exponent-sized ROMs are unsupported";
                            } else {
                                prg_units |= (uint32_t)prg_hi << 8;
                                chr_units |= (uint32_t)chr_hi << 8;
                            }
                        }
                        if (result.status.empty()) {
                            const uint64_t payload_size =
                                (uint64_t)prg_units * 16384u +
                                (uint64_t)chr_units * 8192u;
                            if (payload_size != resource.size) {
                                result.status = "Wrong normalized NES size — expected " +
                                    std::to_string(resource.size) + " bytes";
                            } else if (bytes.size() != 16u + payload_size) {
                                result.status = "Malformed or truncated NES ROM image";
                            } else {
                                bytes.erase(bytes.begin(), bytes.begin() + 16);
                            }
                        }
                    }
                } else if (bytes.size() != resource.size) {
                    result.status = "Wrong normalized NES size — expected " +
                        std::to_string(resource.size) + " bytes";
                }
            }
            if (result.status.empty()) {
                const std::string digest = sha1_hex(bytes);
                if (std::find(resource.normalized_sha1s.begin(),
                              resource.normalized_sha1s.end(), digest) !=
                    resource.normalized_sha1s.end()) {
                    result.verified = true;
                    result.status = "Verified — " + resource.identity;
                } else {
                    result.status = "Checksum mismatch — unsupported ROM revision";
                }
            }
        }
    }
    cache.path = path;
    cache.size = size;
    cache.modified = modified;
    cache.verdict = result;
    cache.populated = true;
    return result;
}

bool feature_resources_valid(Runtime& runtime, const Package& package,
                             const Feature& feature, bool force,
                             std::vector<Diagnostic>* diagnostics) {
    bool valid = true;
    for (const HdPack& pack : package.hd_packs) {
        if (pack.feature_id != feature.id) continue;
        if (pack.source == "mesen") {
            const ResourceVerdict verdict = verify_hd_source(runtime, package, pack, force);
            if (!verdict.verified) {
                valid = false;
                if (diagnostics) diagnostics->push_back({package.id,feature.id,{},{},"hd-pack:source",
                    pack.label + ": " + verdict.status});
            }
            continue;
        }
        fs::path path;
        std::string error;
        bool assets = hd_asset_path(package, pack.directory + "/hires.txt", path, &error);
        std::error_code ec;
        assets = assets && fs::is_regular_file(path, ec);
        if (!assets) {
            valid = false;
            if (diagnostics) diagnostics->push_back({package.id,feature.id,{},{},"hd-pack:assets",
                error.empty() ? "HD pack assets are unavailable." : error});
        }
    }
    for (const ExternalRom& resource : package.external_roms) {
        if (resource.feature_id != feature.id) continue;
        if (!resource.required && !external_rom_selected(runtime, package,
                                                         resource))
            continue;
        const ResourceVerdict verdict =
            verify_external_rom(runtime, package, resource, force);
        if (verdict.verified) continue;
        valid = false;
        if (diagnostics) {
            diagnostics->push_back({
                package.id, feature.id, {}, {},
                "external-rom:" + resource.id,
                resource.label + ": " + verdict.status
            });
        }
    }
    return valid;
}

void disable_invalid_persisted_features(Runtime& runtime) {
    for (const auto& [id, versions] : runtime.packages) {
        (void)versions;
        const Package* package = selected_package(runtime, id);
        if (!package) continue;
        for (const Feature& feature : package->features) {
            if (!feature_enabled(runtime, *package, feature)) continue;
            if (feature_resources_valid(runtime, *package, feature, true,
                                        nullptr))
                continue;
            FeatureSelection& selection =
                package_selection(runtime, *package).features[feature.id];
            selection.enabled = false;
            selection.has_enabled = true;
        }
    }
}

uint16_t le16(const uint8_t* p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

using ZipEntry = recomp::mods::ZipEntry;
using recomp::mods::parse_zip;
using recomp::mods::extract_zip;

bool safe_archive_name(const std::string& name) {
    if (name.empty() || name.size() > 512 ||
        name[0] == '/' || name[0] == '\\')
        return false;
    if (name.size() >= 2 &&
        std::isalpha((unsigned char)name[0]) && name[1] == ':')
        return false;
    const fs::path path = fs::path(name);
    for (const auto& part : path) {
        const std::string text = part.string();
        if (text == ".." || text == "." || text == ".git" || text.empty() ||
            text.back() == '.' || text.back() == ' ') return false;
        if (std::any_of(text.begin(), text.end(), [](unsigned char c) {
            return c < 32 || std::strchr("<>:\"|?*", c);
        })) return false;
        std::string base = text.substr(0, text.find('.'));
        std::transform(base.begin(), base.end(), base.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (base == "con" || base == "prn" || base == "aux" || base == "nul" ||
            (base.size() == 4 && (base.substr(0, 3) == "com" || base.substr(0, 3) == "lpt") &&
             base[3] >= '1' && base[3] <= '9')) return false;
    }
    return true;
}

/* User downloads are imported privately; distributable .nesmod recipes contain
 * only the integration contract. Discovery is by hires.txt, never a game or
 * archive filename. A cache contains just the chosen pack and creator notices.
 *
 * A download is a folder or a ZIP, read in place; ZIPs inside it are looked
 * into as well. Only what the game loads is copied: packs also carry editor
 * files, which may be larger than everything else together. */
struct MesenFile {
    std::string name;               /* relative to the tree, '/' separators */
    uint64_t size = 0;
    fs::path path;                  /* in a folder */
    ZipMember member;               /* in a ZIP */
};
struct MesenTree {
    std::vector<MesenFile> files;
    std::unique_ptr<ZipFile> zip;
};
struct MesenPack { std::shared_ptr<MesenTree> tree; std::string folder, rules_sha1; };
struct MesenDownload {
    fs::path scratch;
    std::vector<std::shared_ptr<MesenTree>> trees;
    std::vector<MesenPack> packs;
    size_t entries = 0;
    uint64_t unpacked = 0;
};

std::string lower_extension(const std::string& name) {
    std::string extension = fs::path(name).extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return extension;
}
std::string file_name(const std::string& name) { return name.substr(name.find_last_of('/') + 1); }
bool mesen_notice(const std::string& name) {
    const std::string file = file_name(name), extension = lower_extension(name);
    return file != "hires.txt" && (extension == ".txt" || extension == ".md" || file == "LICENSE" || file == "COPYING");
}
bool mesen_asset(const std::string& name) {
    const std::string extension = lower_extension(name);
    return file_name(name) == "hires.txt" || extension == ".png" || extension == ".ogg" || extension == ".ips";
}

bool mesen_read(MesenTree& tree, const MesenFile& file, const ZipFile::Sink& sink, std::string* error) {
    if (tree.zip) return tree.zip->read(file.member, sink, error);
    std::ifstream in(file.path, std::ios::binary);
    std::vector<uint8_t> chunk(256 * 1024);
    while (in) {
        in.read((char*)chunk.data(), (std::streamsize)chunk.size());
        if (in.gcount() && !sink(chunk.data(), (size_t)in.gcount())) return false;
    }
    if (in.eof()) return true;
    set_error(error, "cannot read " + file.path.string()); return false;
}
bool mesen_copy(MesenTree& tree, const MesenFile& file, const fs::path& to, std::string* error) {
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!ec && out && mesen_read(tree, file, [&](const uint8_t* data, size_t size) {
            return (bool)out.write((const char*)data, (std::streamsize)size);
        }, error)) {
        out.close();
        if (out) return true;
    }
    if (!error || error->empty()) set_error(error, "Cannot copy imported Mesen assets");
    return false;
}

bool mesen_folder(const fs::path& root, MesenTree& tree, std::string* error) {
    std::error_code ec;
    if (hd_path_is_link(root, ec)) { set_error(error, "Mesen input directory must not be a link"); return false; }
    size_t count = 0;
    for (fs::recursive_directory_iterator it(root, ec), end; it != end && !ec; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec || hd_path_is_link(it->path(), ec) ||
            (!fs::is_regular_file(status) && !fs::is_directory(status)) || it.depth() > 8 ||
            ++count > kMaxArchiveFiles) {
            set_error(error, "Mesen pack has links, unsupported files or too many directory entries"); return false;
        }
        MesenFile file;
        file.name = it->path().lexically_relative(root).generic_string();
        if (!safe_archive_name(file.name)) {
            set_error(error, "Mesen pack contains an unsafe asset path"); return false;
        }
        if (!fs::is_regular_file(status)) continue;
        file.path = it->path(); file.size = it->file_size(ec);
        tree.files.push_back(std::move(file));
    }
    if (ec) { set_error(error, "Cannot inspect Mesen pack: " + ec.message()); return false; }
    std::sort(tree.files.begin(), tree.files.end(), [](const MesenFile& a, const MesenFile& b) { return a.name < b.name; });
    return true;
}

bool mesen_zip(MesenDownload& download, MesenTree& tree, std::string* error) {
    download.entries += tree.zip->members().size();
    if (tree.zip->members().size() > kMaxArchiveFiles || download.entries > 16 * kMaxArchiveFiles) {
        set_error(error, "Nested Mesen download exceeds the total size/file limit"); return false;
    }
    std::set<std::string> names;
    for (const ZipMember& member : tree.zip->members()) {
        std::string name = member.directory ? member.name.substr(0, member.name.size() - 1) : member.name;
        if (!safe_archive_name(name) ||
            ((member.attributes >> 16) & 0170000u) == 0120000u || (member.attributes & 0x400u)) {
            set_error(error, "unsafe ZIP path: " + member.name); return false;
        }
        std::string folded = name;
        std::transform(folded.begin(), folded.end(), folded.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (!names.insert(folded).second) { set_error(error, "duplicate ZIP path: " + name); return false; }
        if (member.directory) continue;
        MesenFile file; file.name = std::move(name); file.size = member.size; file.member = member;
        tree.files.push_back(std::move(file));
    }
    return true;
}

/* A pack needs its pictures: a rules file alone replaces the one of a pack that
 * is somewhere else. */
bool mesen_pack_usable(MesenPack& pack, const MesenFile& rules, std::string* error, bool& usable) {
    std::set<std::string> names;
    for (const MesenFile& file : pack.tree->files) names.insert(file.name);
    std::string line;
    bool wanted = false, present = false;
    auto finish_line = [&]() {
        size_t at = 0;
        if (!line.empty() && line[0] == '[') at = line.find(']') == std::string::npos ? 0 : line.find(']') + 1;
        const bool image = line.compare(at, 5, "<img>") == 0;
        if (image || line.compare(at, 12, "<background>") == 0) {
            std::string name = line.substr(at + (image ? 5 : 12));
            if (!image) name = name.substr(0, name.find(','));
            name = trim(name);
            std::replace(name.begin(), name.end(), '\\', '/');
            wanted = true; present = names.count(pack.folder + name) != 0;
        }
        line.clear();
    };
    Sha1 sha;
    if (!mesen_read(*pack.tree, rules, [&](const uint8_t* data, size_t size) {
            sha.update(data, size);
            for (size_t i = 0; i < size && !present; ++i) {
                if (data[i] == '\n') finish_line();
                else if (line.size() < 4096) line.push_back((char)data[i]);
            }
            return true;
        }, error)) return false;
    if (!present) finish_line();
    pack.rules_sha1 = sha.hex();
    usable = present || !wanted;
    return true;
}

bool discover_mesen(MesenDownload& download, std::shared_ptr<MesenTree> tree, unsigned depth, std::string* error) {
    download.trees.push_back(tree);
    const size_t before = download.packs.size();
    for (const MesenFile& file : tree->files) {
        if (file_name(file.name) != "hires.txt") continue;
        MesenPack pack; pack.tree = tree;
        pack.folder = file.name.substr(0, file.name.size() - 9);
        bool usable = false;
        if (!mesen_pack_usable(pack, file, error, usable)) return false;
        if (!usable) continue;
        if (pack.folder.empty()) { download.packs.resize(before); download.packs.push_back(pack); return true; }
        download.packs.push_back(pack);
    }
    if (download.packs.size() != before) return true;
    for (const MesenFile& file : tree->files) {
        if (lower_extension(file.name) != ".zip") continue;
        if (depth >= 3) { set_error(error, "Mesen download has too many nested ZIP levels"); return false; }
        auto inner = std::make_shared<MesenTree>();
        inner->zip = std::make_unique<ZipFile>();
        if (!tree->zip) {
            if (!inner->zip->open(file.path, error)) return false;
        } else if (!file.member.method) {
            if (!tree->zip->open_stored(file.member, *inner->zip, error)) return false;
        } else {
            download.unpacked += file.size;
            if (download.unpacked > 8 * kMaxArchiveBytes) {
                set_error(error, "Nested Mesen download exceeds the total size/file limit"); return false;
            }
            const fs::path unpacked = download.scratch / ("nested-" + std::to_string(download.trees.size()) + ".zip");
            if (!mesen_copy(*tree, file, unpacked, error) || !inner->zip->open(unpacked, error)) return false;
        }
        if (!mesen_zip(download, *inner, error) || !discover_mesen(download, inner, depth + 1, error)) return false;
    }
    return true;
}

std::vector<std::string> comma_list(const std::string& value) {
    std::vector<std::string> out;
    std::istringstream in(value);
    for (std::string item; std::getline(in, item, ',');) out.push_back(trim(item));
    return out;
}

bool mesen_metadata(const fs::path& directory, ImportedHdPack& out, std::string* error) {
    std::ifstream input(directory / "hires.txt");
    if (!input) { set_error(error, "The Mesen pack has no hires.txt"); return false; }
    out.directory = directory; out.patches.clear(); out.supported_roms.clear();
    bool version = false; std::string line;
    while (std::getline(input, line)) {
        line = trim(line);
        if (line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
        if (line.rfind("<ver>", 0) == 0) version = true;
        if (line.rfind("<supportedRom>", 0) == 0) {
            std::string hash = trim(line.substr(14));
            std::transform(hash.begin(), hash.end(), hash.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            if (valid_sha1(hash)) out.supported_roms.push_back(hash);
        }
        if (line.rfind("<patch>", 0) != 0) continue;
        const std::string value = line.substr(7);
        const size_t comma = value.find(',');
        ImportedHdPack::Patch entry;
        if (comma != std::string::npos) { entry.file = trim(value.substr(0, comma)); entry.rom_sha1 = trim(value.substr(comma + 1)); }
        std::transform(entry.rom_sha1.begin(), entry.rom_sha1.end(), entry.rom_sha1.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        Package assets; assets.root = directory; fs::path patch;
        if (!package_relative_path(entry.file) || !valid_sha1(entry.rom_sha1) ||
            !hd_asset_path(assets, entry.file, patch, error) || !fs::is_regular_file(patch) ||
            std::any_of(out.patches.begin(), out.patches.end(), [&](const auto& other) { return other.rom_sha1 == entry.rom_sha1; })) {
            set_error(error, "The Mesen pack has an invalid or missing IPS patch"); return false;
        }
        out.patches.push_back(std::move(entry));
    }
    if (!version) { set_error(error, "Selected download is not a Mesen HD pack"); return false; }
    return true;
}

bool cached_mesen(Runtime& runtime, const std::string& digest, ImportedHdPack& out, std::string* error) {
    if (!valid_sha1(digest)) return false;
    Package cache; cache.root = runtime.root;
    fs::path pack;
    if (!hd_asset_path(cache, "imports/" + digest + "/pack/hires.txt", pack, error)) return false;
    if (!mesen_metadata(pack.parent_path(), out, error)) return false;
    out.source_digest = digest;
    return true;
}

bool verify_mesen_artwork(const Runtime& runtime, const HdPack& descriptor,
                          ImportedHdPack& pack, std::string* error) {
    if (descriptor.artwork_provider.empty()) {
        return true;
    }
    const auto& providers = registered_hd_artwork_providers();
    const auto found = providers.find(descriptor.artwork_provider);
    if (found == providers.end() || runtime.game_id != found->second->game_id ||
        runtime.rom_crc32 != found->second->rom_crc32) {
        set_error(error, "No native artwork provider is available for this ROM revision");
        return false;
    }
    std::vector<uint8_t> rules;
    Package assets;
    assets.root = pack.directory;
    fs::path path;
    if (!hd_asset_path(assets, "hires.txt", path, error) || !read_file(path, rules, error)) return false;
    if (sha1_hex(rules) != found->second->rules_sha1) {
        set_error(error, "The artwork rules do not match the supported pack revision");
        return false;
    }
    pack.artwork_provider = found->second;
    return true;
}

bool import_mesen_pack(Runtime& runtime, const HdPack& descriptor, const fs::path& selected,
                       ImportedHdPack& out, std::string* error) {
    std::error_code ec;
    fs::path source = selected;
    if (source.filename() == "hires.txt") source = source.parent_path();
    source = fs::absolute(source, ec);
    if (ec || source == source.root_path()) { set_error(error, "Select one Mesen pack download"); return false; }
    const fs::path imports = runtime.root / "imports";
    fs::create_directories(imports, ec);
    if (ec || hd_path_is_link(imports, ec)) {
        set_error(error, "Cannot create private Mesen imports directory"); return false;
    }
    const fs::path scratch = imports / (".importing-" + std::to_string(
        std::chrono::high_resolution_clock::now().time_since_epoch().count()));
    if (!fs::create_directory(scratch, ec) || ec) { set_error(error, "Cannot create Mesen import staging"); return false; }
    struct Cleanup { fs::path path; ~Cleanup() { std::error_code ignored; fs::remove_all(path, ignored); } } cleanup{scratch};
    MesenDownload download; download.scratch = scratch;
    auto tree = std::make_shared<MesenTree>();
    std::string digest;
    if (fs::is_directory(source, ec)) {
        if (!mesen_folder(source, *tree, error)) return false;
        Sha1 identity;
        for (const auto& file : tree->files) {
            if (!mesen_asset(file.name) && !mesen_notice(file.name)) continue;
            std::string value;
            if (!sha1_file(file.path, value, error)) return false;
            value = file.name + ":" + value;
            identity.update((const uint8_t*)value.c_str(), value.size() + 1);
        }
        digest = identity.hex();
        if (cached_mesen(runtime, digest, out, nullptr)) return true;
    } else {
        tree->zip = std::make_unique<ZipFile>();
        if (!tree->zip->open(source, error)) return false;
        const uintmax_t size = fs::file_size(source, ec);
        /* The import's folder name, not a trust decision. The directory already
         * holds the CRC32 of everything in a download too large to hash whole. */
        if (size > kMaxArchiveBytes) digest = sha1_hex(tree->zip->directory());
        else if (!sha1_file(source, digest, error)) return false;
        if (cached_mesen(runtime, digest, out, nullptr)) return true;
        if (!mesen_zip(download, *tree, error)) return false;
    }
    if (!discover_mesen(download, tree, tree->zip ? 1 : 0, error)) return false;
    const MesenPack* chosen = download.packs.size() == 1 ? &download.packs[0] : nullptr;
    if (!chosen) {
        for (const std::string& rules : comma_list(descriptor.rules_sha1))
            for (const MesenPack& pack : download.packs)
                if (!chosen && pack.rules_sha1 == rules) chosen = &pack;
    }
    if (!chosen) {
        set_error(error, download.packs.empty() ? "No Mesen HD pack found in this download" :
            "Download contains multiple HD packs; select the desired inner pack ZIP"); return false;
    }
    const fs::path ready = scratch / "ready";
    uint64_t bytes = 0;
    for (const auto& file : chosen->tree->files) {
        if (file.name.compare(0, chosen->folder.size(), chosen->folder) != 0 || !mesen_asset(file.name)) continue;
        bytes += file.size;
        if (bytes > kMaxArchiveBytes) { set_error(error, "Mesen pack exceeds the size limit"); return false; }
        if (!mesen_copy(*chosen->tree, file, ready / "pack" / fs::path(file.name.substr(chosen->folder.size())), error)) return false;
    }
    ImportedHdPack metadata;
    if (!mesen_metadata(ready / "pack", metadata, error) ||
        !verify_mesen_artwork(runtime, descriptor, metadata, error)) return false;
    fs::create_directory(ready / "notices", ec);
    if (ec) { set_error(error, "Cannot preserve Mesen creator notices: " + ec.message()); return false; }
    size_t notice_index = 0;
    for (const auto& from : download.trees) for (const auto& file : from->files) {
        if (!mesen_notice(file.name) || file.size > 1024 * 1024) continue;
        if (!mesen_copy(*from, file, ready / "notices" / (std::to_string(notice_index++) + "-" + file_name(file.name)), error)) return false;
    }
    const fs::path destination = imports / digest;
    fs::rename(ready, destination, ec);
    if (ec) { set_error(error, "Cannot publish private Mesen import: " + ec.message()); return false; }
    return cached_mesen(runtime, digest, out, error);
}

ResourceVerdict verify_hd_source(Runtime& runtime, const Package& package,
                                 const HdPack& descriptor, bool force) {
    ResourceVerdict verdict;
    auto& selection = package_selection(runtime, package);
    const std::string key = external_rom_key(package.id, descriptor.feature_id, descriptor.resource_id);
    const auto selected = selection.resources.find(descriptor.resource_id);
    if (selected == selection.resources.end() || selected->second.empty()) {
        verdict.status = "Choose your original Mesen pack download"; return verdict;
    }
    ResourceCache& ui_cache = runtime.resource_cache["hd-source:" + package.version + ":" + key];
    if (!force && ui_cache.populated && ui_cache.path == selected->second) return ui_cache.verdict;
    ImportedHdPack imported; std::string error;
    const auto cached = selection.imported_resources.find(descriptor.resource_id);
    bool ready = false;
    try {
        ready = cached != selection.imported_resources.end() && cached_mesen(runtime, cached->second, imported, &error);
        if (!ready) ready = import_mesen_pack(runtime, descriptor, fs::u8path(selected->second), imported, &error);
        if (ready) ready = verify_mesen_artwork(runtime, descriptor, imported, &error);
        if (ready && descriptor.require_patch && imported.patches.empty()) {
            error = "The selected Mesen pack is missing its required IPS patch";
            ready = false;
        }
    } catch (const fs::filesystem_error& failure) {
        error = "Cannot import selected Mesen download: " + std::string(failure.what());
    }
    if (!ready) {
        verdict.status = error;
        runtime.imported_hd_packs.erase(key);
        ui_cache.path = selected->second; ui_cache.verdict = verdict; ui_cache.populated = true;
        return verdict;
    }
    selection.imported_resources[descriptor.resource_id] = imported.source_digest;
    runtime.imported_hd_packs[key] = std::move(imported);
    verdict.verified = true;
    verdict.status = runtime.imported_hd_packs.at(key).artwork_provider ?
        "Imported artwork for the original game" : "Imported and ready";
    ui_cache.path = selected->second; ui_cache.verdict = verdict; ui_cache.populated = true;
    return verdict;
}

bool install_archive(Runtime& runtime, const fs::path& archive,
                     std::string* installed_id,
                     std::string* installed_version,
                     std::string* error, bool replace = false) {
    if (archive.extension() != ".nesmod") {
        set_error(error, "NES mod archives must use the .nesmod extension");
        return false;
    }
    std::vector<uint8_t> bytes;
    std::vector<ZipEntry> entries;
    if (!read_file(archive, bytes, error) ||
        !parse_zip(bytes, entries, error))
        return false;
    const bool has_manifest = std::any_of(
        entries.begin(), entries.end(),
        [](const ZipEntry& entry) {
            return entry.name == "manifest.toml" && !entry.directory;
        });
    if (!has_manifest) {
        set_error(error, "archive has no root manifest.toml");
        return false;
    }
    const uint64_t nonce = (uint64_t)
        std::chrono::high_resolution_clock::now().time_since_epoch().count();
    const fs::path staging =
        runtime.root / (".staging-" + std::to_string(nonce));
    std::error_code ec;
    auto cleanup = [&]() {
        std::error_code ignored;
        fs::remove_all(staging, ignored);
    };
    if (!extract_zip(bytes, entries, staging, error)) {
        cleanup();
        return false;
    }
    Package package;
    if (!read_manifest(staging / "manifest.toml", package, error)) {
        cleanup();
        return false;
    }
    const fs::path destination =
        runtime.root / "packages" / package.id / package.version;
    /* A netplay transfer whose digest the host vouched for replaces a stale
     * copy of the same version; a file the player drops in never does. */
    fs::path displaced;
    if (fs::exists(destination)) {
        if (!replace) {
            cleanup();
            set_error(error, package.id + " " + package.version +
                             " is already installed");
            return false;
        }
        displaced = runtime.root / (".replaced-" + std::to_string(nonce));
        fs::rename(destination, displaced, ec);
        if (ec) {
            cleanup();
            set_error(error, "cannot replace the installed package: " + ec.message());
            return false;
        }
    }
    fs::create_directories(destination.parent_path(), ec);
    if (!ec) fs::rename(staging, destination, ec);
    if (ec) {
        cleanup();
        if (!displaced.empty()) {
            std::error_code ignored;
            fs::rename(displaced, destination, ignored);
        }
        set_error(error, "cannot publish installed package: " + ec.message());
        return false;
    }
    if (!displaced.empty()) {
        std::error_code ignored;
        fs::remove_all(displaced, ignored);
    }
    if (installed_id) *installed_id = package.id;
    if (installed_version) *installed_version = package.version;
    return true;
}

/* The image identity a package targets: the CRC32 of a cartridge's payload
 * after its 16-byte iNES header, or of a Famicom Disk System image's side
 * data (after a 16-byte fwNES "FDS\x1A" header, or the whole of a headerless
 * image, whose first side begins with the disk info block), so equivalent
 * header variants identify the same dump. A game may replace this identity
 * with nes_mod_set_rom_identity (below). */
static NESModRomIdentityFn s_rom_identity_fn = nullptr;

bool crc32_file(const fs::path& path, std::string& out,
                std::string* error) {
    if (s_rom_identity_fn) {
        char digest[9] = {0};
        if (!s_rom_identity_fn(path.string().c_str(), digest)) {
            set_error(error, "selected image is not a recognized ROM");
            return false;
        }
        out = digest;
        return true;
    }
    std::vector<uint8_t> bytes;
    if (!read_file(path, bytes, error)) return false;
    size_t skip = 0;
    if (bytes.size() > 16 && bytes[0] == 'N' && bytes[1] == 'E' &&
        bytes[2] == 'S' && bytes[3] == 0x1a) {
        skip = 16;
    } else if (bytes.size() > 16 && bytes[0] == 'F' && bytes[1] == 'D' &&
               bytes[2] == 'S' && bytes[3] == 0x1a) {
        skip = 16;
    } else if (bytes.size() >= 15 && bytes[0] == 0x01 &&
               std::memcmp(bytes.data() + 1, "*NINTENDO-HVC*", 14) == 0) {
        skip = 0;
    } else {
        set_error(error, "selected image is not a valid iNES ROM or FDS disk image");
        return false;
    }
    char digest[9];
    std::snprintf(digest, sizeof(digest), "%08x",
                  crc32_compute(bytes.data() + skip, bytes.size() - skip));
    out = digest;
    return true;
}

/* ---- mods in netplay (mod_runtime.h "mods in netplay") ---------------- */

/* The packages a selection can run, in id order (a std::map). */
std::vector<const Package*> catalog_packages(Runtime& runtime) {
    std::vector<const Package*> result;
    for (const auto& entry : runtime.packages) {
        const Package* package = selected_package(runtime, entry.first);
        if (!package) continue;
#if defined(CYC_MULTI_IMAGE)
        if (!target_matches(*package, runtime)) continue;
#endif
        result.push_back(package);
    }
    return result;
}

/* The set an online session runs: one line per enabled feature, options
 * sorted by id, "(none)\n" if empty. Every enabled feature counts (peers run
 * the same build, so the engine's and the title's own packages are the same
 * bytes on both) except a local-only one, which online sessions leave out. */
std::string effective_set_text(Runtime& runtime) {
    std::string text;
    for (const Package* package : catalog_packages(runtime)) {
        for (const Feature& feature : package->features) {
            if (!feature_enabled(runtime, *package, feature)) continue;
            if (feature_local_only(feature, nullptr)) continue;
            text += package->id + "@" + package->version + "/" + feature.id;
            std::map<std::string, std::string> options;
            for (const Option& option : package->options)
                if (option.feature_id == feature.id)
                    options[option.id] = option_value(runtime, *package, feature, option);
            for (const auto& [id, value] : options) text += " " + id + "=" + value;
            text += "\n";
        }
    }
    return text.empty() ? std::string("(none)\n") : text;
}

std::string hex32(const uint8_t digest[32]) {
    static const char* kHex = "0123456789abcdef";
    std::string s;
    for (int i = 0; i < 32; ++i) {
        s.push_back(kHex[digest[i] >> 4]);
        s.push_back(kHex[digest[i] & 0xF]);
    }
    return s;
}

/* SHA-256 over a package's files in sorted path order (path, size, bytes):
 * what two peers holding "the same" id@version must actually share. */
bool content_digest(Runtime& runtime, const Package& package, std::string& out) {
    const std::string key = package.id + "@" + package.version;
    const auto hit = runtime.content_digests.find(key);
    if (hit != runtime.content_digests.end()) { out = hit->second; return !out.empty(); }
    runtime.content_digests[key] = std::string();
    std::error_code ec;
    std::vector<fs::path> files;
    for (fs::recursive_directory_iterator it(package.root, ec), end; it != end; it.increment(ec)) {
        if (ec) return false;
        if (it->is_regular_file(ec)) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    rmod_sha256_state sha;
    rmod_sha256_init(&sha);
    std::vector<char> buf(1 << 16);
    for (const fs::path& file : files) {
        const std::string name = fs::relative(file, package.root, ec).generic_string();
        if (ec) return false;
        const uint64_t size = (uint64_t)fs::file_size(file, ec);
        if (ec) return false;
        const std::string head = name + "\n" + std::to_string(size) + "\n";
        rmod_sha256_update(&sha, (const uint8_t*)head.data(), head.size());
        std::ifstream in(file, std::ios::binary);
        if (!in) return false;
        while (in) {
            in.read(buf.data(), (std::streamsize)buf.size());
            const std::streamsize got = in.gcount();
            if (got > 0) rmod_sha256_update(&sha, (const uint8_t*)buf.data(), (size_t)got);
        }
    }
    uint8_t digest[32];
    rmod_sha256_final(&sha, digest);
    out = hex32(digest);
    runtime.content_digests[key] = out;
    return true;
}

/* The identity two peers compare: the set and every named package's content.
 * A package that cannot be read is named with an empty digest, so it can
 * only ever match a peer in exactly the same state. */
std::string set_identity(Runtime& runtime, const std::string& set) {
    std::string image = "nes-modset/1\n" + set;
    std::set<std::string> named;
    std::istringstream in(set);
    std::string line;
    while (std::getline(in, line)) {
        const std::size_t at = line.find('@');
        const std::size_t slash = line.find('/', at == std::string::npos ? 0 : at);
        if (at == std::string::npos || slash == std::string::npos) continue;
        named.insert(line.substr(0, slash));
    }
    for (const std::string& id_version : named) {
        const std::size_t at = id_version.find('@');
        std::string digest;
        const auto by_id = runtime.packages.find(id_version.substr(0, at));
        if (by_id != runtime.packages.end()) {
            const auto by_ver = by_id->second.find(id_version.substr(at + 1));
            if (by_ver != by_id->second.end()) content_digest(runtime, by_ver->second, digest);
        }
        image += id_version + "#" + digest + "\n";
    }
    uint8_t digest[32];
    rmod_sha256_compute((const uint8_t*)image.data(), image.size(), digest);
    return hex32(digest);
}

void end_temporary(Runtime& runtime) {
    if (!runtime.temporary_selection) return;
    /* Files the player picked meanwhile stay picked. */
    for (const auto& [id, selection] : runtime.selections)
        runtime.offline_selections[id].resources = selection.resources;
    runtime.selections = std::move(runtime.offline_selections);
    runtime.offline_selections.clear();
    runtime.temporary_selection = false;
    runtime.validation = validate(runtime);
}

void put16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back((uint8_t)(x & 0xFF));
    v.push_back((uint8_t)(x >> 8));
}

void put32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back((uint8_t)((x >> (8 * i)) & 0xFF));
}

/* A package tree as a stored (uncompressed) zip, files in sorted order, so
 * the same package always packs to the same bytes and digest. */
bool zip_store_tree(const fs::path& root, std::vector<uint8_t>& out, std::string* error) {
    struct OutEntry { std::string name; uint32_t crc, size, offset; };
    std::vector<OutEntry> entries;
    std::vector<fs::path> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
        if (ec) { set_error(error, "cannot walk the package: " + ec.message()); return false; }
        if (it->is_regular_file(ec)) files.push_back(it->path());
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) { set_error(error, "package directory is empty"); return false; }
    if (files.size() > kMaxArchiveFiles) { set_error(error, "package has too many files"); return false; }
    for (const fs::path& file : files) {
        const std::string name = fs::relative(file, root, ec).generic_string();
        if (ec || !safe_archive_name(name)) { set_error(error, "unsafe path in package: " + name); return false; }
        std::vector<uint8_t> data;
        if (!read_file(file, data, error)) return false;
        if (out.size() + data.size() > kMaxArchiveBytes) {
            set_error(error, "package exceeds the archive size limit");
            return false;
        }
        const OutEntry e{name, crc32_compute(data.data(), data.size()), (uint32_t)data.size(),
                         (uint32_t)out.size()};
        put32(out, 0x04034b50u); put16(out, 20); put16(out, 0); put16(out, 0);  /* STORE */
        put16(out, 0); put16(out, 0); put32(out, e.crc); put32(out, e.size); put32(out, e.size);
        put16(out, (uint16_t)name.size()); put16(out, 0);
        out.insert(out.end(), name.begin(), name.end());
        out.insert(out.end(), data.begin(), data.end());
        entries.push_back(e);
    }
    const uint32_t directory = (uint32_t)out.size();
    for (const OutEntry& e : entries) {
        put32(out, 0x02014b50u); put16(out, 20); put16(out, 20); put16(out, 0); put16(out, 0);
        put16(out, 0); put16(out, 0); put32(out, e.crc); put32(out, e.size); put32(out, e.size);
        put16(out, (uint16_t)e.name.size()); put16(out, 0); put16(out, 0); put16(out, 0);
        put16(out, 0); put32(out, 0); put32(out, e.offset);
        out.insert(out.end(), e.name.begin(), e.name.end());
    }
    const uint32_t directory_size = (uint32_t)out.size() - directory;
    put32(out, 0x06054b50u); put16(out, 0); put16(out, 0);
    put16(out, (uint16_t)entries.size()); put16(out, (uint16_t)entries.size());
    put32(out, directory_size); put32(out, directory); put16(out, 0);
    return true;
}

#if defined(RECOMP_LAUNCHER)
template <size_t N>
void copy_text(char (&out)[N], const std::string& value) {
    std::snprintf(out, N, "%s", value.c_str());
}

std::vector<const Package*> selected_packages(Runtime& runtime) {
    std::vector<const Package*> result;
    for (const auto& [id, versions] : runtime.packages) {
        (void)versions;
        const Package* package = selected_package(runtime, id);
        if (!package) continue;
#if defined(CYC_MULTI_IMAGE)
        if (!target_matches(*package, runtime)) continue;
#endif
        result.push_back(package);
    }
    return result;
}

struct FeatureRef {
    const Package* package = nullptr;
    const Feature* feature = nullptr;
};

std::vector<FeatureRef> selected_features(Runtime& runtime) {
    std::vector<FeatureRef> result;
    for (const Package* package : selected_packages(runtime))
        for (const Feature& feature : package->features)
            result.push_back({package, &feature});
    return result;
}

void refresh_validation() {
    state().validation = validate(state());
}

int provider_package_count(void*) {
    return (int)selected_packages(state()).size();
}

int provider_package_get(void*, int index,
                         RecompLauncherCModPackage* out) {
    if (!out || index < 0) return 0;
    const auto packages = selected_packages(state());
    if ((size_t)index >= packages.size()) return 0;
    const Package& package = *packages[(size_t)index];
    std::memset(out, 0, sizeof(*out));
    copy_text(out->id, package.id);
    copy_text(out->version, package.version);
    copy_text(out->name, package.name);
    copy_text(out->author, package.author);
    copy_text(out->description, package.description);
    copy_text(out->license, package.license);
    out->removable = 1;
    out->option_count = 0;
    for (const Feature& feature : package.features) {
        if (feature_enabled(state(), package, feature) &&
            feature_resources_valid(state(), package, feature, false, nullptr))
            out->enabled = 1;
        out->option_count += (int)std::count_if(
            package.options.begin(), package.options.end(),
            [&](const Option& option) {
                return option.feature_id == feature.id;
            });
    }
    out->has_error = std::any_of(
        state().validation.diagnostics.begin(),
        state().validation.diagnostics.end(),
        [&](const Diagnostic& diagnostic) {
            return diagnostic.package_id == package.id;
        });
    copy_text(out->status, out->has_error ? "Needs attention" :
                   (out->enabled ? "Enabled" : "Installed"));
    return 1;
}

int provider_option_get(void*, const char*, int,
                        RecompLauncherCModOption*) {
    return 0;
}

int provider_choice_get(void*, const char*, const char*, int,
                        RecompLauncherCModChoice*) {
    return 0;
}

int provider_version_count(void*, const char* package_id) {
    if (!package_id) return 0;
    const auto package = state().packages.find(package_id);
    return package == state().packages.end() ? 0 :
                                              (int)package->second.size();
}

int provider_version_get(void*, const char* package_id, int index,
                         RecompLauncherCModVersion* out) {
    if (!package_id || !out || index < 0) return 0;
    const auto package = state().packages.find(package_id);
    if (package == state().packages.end() ||
        (size_t)index >= package->second.size())
        return 0;
    auto version = package->second.begin();
    std::advance(version, index);
    std::memset(out, 0, sizeof(*out));
    copy_text(out->version, version->first);
    const Package* selected = selected_package(state(), package_id);
    out->selected = selected && selected->version == version->first;
    out->removable = !out->selected;
    if (out->selected) {
        out->removable = std::none_of(
            selected->features.begin(), selected->features.end(),
            [&](const Feature& feature) {
                return feature_enabled(state(), *selected, feature);
            });
    }
    return 1;
}

int provider_install(void*, const char* archive_path) {
    if (!archive_path) return 0;
    std::string id;
    std::string version;
    std::string error;
    if (!install_archive(state(), archive_path, &id, &version, &error) ||
        !scan(state(), &error)) {
        state().error = error;
        return 0;
    }
    state().selections[id].version = version;
    refresh_validation();
    state().error.clear();
    return 1;
}

int provider_remove(void*, const char* package_id,
                    const char* version) {
    if (!package_id || !version) return 0;
    const Package* selected = selected_package(state(), package_id);
    if (selected && selected->version == version &&
        std::any_of(selected->features.begin(), selected->features.end(),
                    [&](const Feature& feature) {
                        return feature_enabled(state(), *selected, feature);
                    })) {
        state().error = "Disable this package's features before removing it.";
        return 0;
    }
    std::error_code ec;
    const fs::path path =
        state().root / "packages" / package_id / version;
    if (!fs::exists(path) || !fs::remove_all(path, ec) || ec) {
        state().error = "Cannot remove package version.";
        return 0;
    }
    std::string error;
    if (!scan(state(), &error)) {
        state().error = error;
        return 0;
    }
    refresh_validation();
    state().error.clear();
    return 1;
}

int provider_feature_enable(void*, const char*, const char*, int);

int provider_enable(void* ctx, const char* package_id, int enabled) {
    if (!package_id) return 0;
    const Package* package = selected_package(state(), package_id);
    if (!package) return 0;
    if (catalog_has_requirements(state())) {
        const auto before = state().selections;
        for (const Feature& feature : package->features) {
            if (!provider_feature_enable(ctx, package_id, feature.id.c_str(), enabled)) {
                const std::string error = state().error;
                state().selections = before;
                refresh_validation();
                state().error = error;
                return 0;
            }
        }
        return 1;
    }
    if (enabled) {
        for (const Feature& feature : package->features) {
            std::vector<Diagnostic> diagnostics;
            if (!feature_resources_valid(state(), *package, feature, true,
                                         &diagnostics)) {
                state().error = diagnostics.empty()
                    ? "Select and verify this feature's required owner ROM."
                    : diagnostics.front().message;
                return 0;
            }
        }
    }
    for (const Feature& feature : package->features) {
        FeatureSelection& selection =
            package_selection(state(), *package).features[feature.id];
        selection.enabled = enabled != 0;
        selection.has_enabled = true;
    }
    refresh_validation();
    state().error.clear();
    return 1;
}

int provider_select(void*, const char* package_id,
                    const char* version) {
    if (!package_id || !version) return 0;
    const auto package = state().packages.find(package_id);
    if (package == state().packages.end() ||
        package->second.find(version) == package->second.end()) {
        state().error = "Unknown package version.";
        return 0;
    }
    state().selections[package_id].version = version;
    refresh_validation();
    state().error.clear();
    return 1;
}

int provider_set_option(void*, const char*, const char*,
                        const char*) {
    state().error = "Package-level options are not used; edit the feature.";
    return 0;
}

int provider_commit(void*, const char* image_path) {
    std::string error;
    if (!mod_runtime_commit(
            image_path ? fs::path(image_path) : fs::path(), &error)) {
        state().error = error;
        return 0;
    }
    state().error.clear();
    return 1;
}

/* Netplay runs the selection like PLAY (the host's set when it was adopted
 * for this session), without writing it to the offline selection. Peers
 * compare the committed set's identity in the session configuration seal. */
int provider_commit_netplay(void*, const char* image_path) {
    std::string error;
    if (!mod_runtime_commit_plan(image_path ? fs::path(image_path) : fs::path(), &error, false)) {
        state().error = error;
        return 0;
    }
    state().error.clear();
    return 1;
}

const char* provider_error(void*) {
    return state().error.c_str();
}

int provider_feature_count(void*) {
    return (int)selected_features(state()).size();
}

int provider_feature_get(void*, int index,
                         RecompLauncherCModFeature* out) {
    if (!out || index < 0) return 0;
    const auto features = selected_features(state());
    if ((size_t)index >= features.size()) return 0;
    const Package& package = *features[(size_t)index].package;
    const Feature& feature = *features[(size_t)index].feature;
    std::memset(out, 0, sizeof(*out));
    copy_text(out->id, feature.id);
    copy_text(out->package_id, package.id);
    copy_text(out->package_version, package.version);
    copy_text(out->package_name, package.name);
    copy_text(out->name, feature.name);
    copy_text(out->author, package.author);
    copy_text(out->description, feature.description);
    copy_text(out->group, feature.group);
    out->enabled = feature_enabled(state(), package, feature) &&
        feature_resources_valid(state(), package, feature, false, nullptr);
    out->camera_controls = feature.camera_controls ? 1 : 0;
    out->channel = feature.experimental ? RECOMP_MOD_CHANNEL_EXPERIMENTAL : RECOMP_MOD_CHANNEL_STABLE;
    out->option_count = (int)std::count_if(
        package.options.begin(), package.options.end(),
        [&](const Option& option) {
            return option.feature_id == feature.id;
        });
    out->has_error = std::any_of(
        state().validation.diagnostics.begin(),
        state().validation.diagnostics.end(),
        [&](const Diagnostic& diagnostic) {
            return diagnostic.package_id == package.id &&
                   diagnostic.feature_id == feature.id;
        });
    copy_text(out->status, out->has_error ? "Needs attention" :
                   (out->enabled ? "Enabled" : "Disabled"));
    if (out->enabled && !out->has_error) for (const auto& other : selected_features(state())) {
        if (!feature_enabled(state(), *other.package, *other.feature)) continue;
        const std::string ref = package.id + "/" + feature.id;
        if (std::find(other.feature->requirements.begin(), other.feature->requirements.end(), ref) != other.feature->requirements.end()) {
            copy_text(out->status, "Required by " + other.feature->name);
            break;
        }
    }
    return 1;
}

int provider_feature_option_get(
    void*, const char* package_id, const char* feature_id, int index,
    RecompLauncherCModOption* out) {
    if (!package_id || !feature_id || !out || index < 0) return 0;
    const Package* package = selected_package(state(), package_id);
    if (!package || !find_feature(*package, feature_id)) return 0;
    std::vector<const Option*> options;
    for (const Option& option : package->options)
        if (option.feature_id == feature_id) options.push_back(&option);
    if ((size_t)index >= options.size()) return 0;
    const Option& option = *options[(size_t)index];
    const Feature& feature = *find_feature(*package, feature_id);
    std::memset(out, 0, sizeof(*out));
    copy_text(out->id, option.id);
    copy_text(out->label, option.label);
    copy_text(out->description, option.description);
    copy_text(out->group, option.group);
    copy_text(out->value, option_value(state(), *package, feature, option));
    copy_text(out->default_value, option.default_value);
    out->type = option.type == OptionType::Boolean
        ? RECOMP_MOD_OPTION_BOOLEAN
        : option.type == OptionType::Choice
            ? RECOMP_MOD_OPTION_CHOICE : RECOMP_MOD_OPTION_INTEGER;
    out->min_value = option.min_value;
    out->max_value = option.max_value;
    out->step = option.step;
    out->choice_count = (int)option.choices.size();
    return 1;
}

int provider_feature_choice_get(
    void*, const char* package_id, const char* feature_id,
    const char* option_id, int index, RecompLauncherCModChoice* out) {
    if (!package_id || !feature_id || !option_id ||
        !out || index < 0)
        return 0;
    const Package* package = selected_package(state(), package_id);
    if (!package) return 0;
    const Option* option =
        find_option(*package, feature_id, option_id);
    if (!option || (size_t)index >= option->choices.size()) return 0;
    std::memset(out, 0, sizeof(*out));
    copy_text(out->value, option->choices[(size_t)index].value);
    copy_text(out->label, option->choices[(size_t)index].label);
    return 1;
}

int provider_feature_enable_one(void*, const char* package_id,
                            const char* feature_id, int enabled) {
    if (!package_id || !feature_id) return 0;
    if (nes_mod_feature_requires_restart(package_id, feature_id)) {
        state().error = "Change this mod in the launcher, then restart the game.";
        return 0;
    }
    const Package* package = selected_package(state(), package_id);
    const Feature* feature =
        package ? find_feature(*package, feature_id) : nullptr;
    if (!package || !feature) return 0;
    if (enabled) {
        std::vector<Diagnostic> diagnostics;
        if (!feature_resources_valid(state(), *package, *feature, true,
                                     &diagnostics)) {
            state().error = diagnostics.empty()
                ? "Select and verify this feature's required owner ROM."
                : diagnostics.front().message;
            return 0;
        }
    }
    if (enabled) {
        std::set<std::string> groups(feature->exclusive_groups.begin(),feature->exclusive_groups.end());
        if(!feature->exclusive_group.empty()) groups.insert(feature->exclusive_group);
        /* Preflight before changing ANY selection: an unlocked feature must
         * not indirectly disable a locked boot-time feature via exclusions. */
        for (const FeatureRef& other : selected_features(state())) {
            if (other.package->id == package->id && other.feature->id == feature->id) continue;
            bool overlap = groups.count(other.feature->exclusive_group) != 0;
            for (const auto& group : other.feature->exclusive_groups) overlap |= groups.count(group) != 0;
            if (overlap && nes_mod_feature_requires_restart(other.package->id.c_str(), other.feature->id.c_str())) {
                state().error = "Change this mod in the launcher, then restart the game.";
                return 0;
            }
        }
        for (const FeatureRef& other : selected_features(state())) {
            if (other.package->id == package->id &&
                other.feature->id == feature->id)
                continue;
            bool overlap = groups.count(other.feature->exclusive_group) != 0;
            for(const auto& group : other.feature->exclusive_groups) overlap |= groups.count(group) != 0;
            if (!overlap) continue;
            FeatureSelection& other_selection =
                package_selection(state(), *other.package)
                    .features[other.feature->id];
            other_selection.enabled = false;
            other_selection.has_enabled = true;
        }
    }
    FeatureSelection& selection =
        package_selection(state(), *package).features[feature_id];
    selection.enabled = enabled != 0;
    selection.has_enabled = true;
    refresh_validation();
    state().error.clear();
    return 1;
}

int provider_feature_enable(void* ctx, const char* package_id,
                            const char* feature_id, int enabled) {
    Runtime& runtime = state();
    if (!catalog_has_requirements(runtime))
        return provider_feature_enable_one(ctx, package_id, feature_id, enabled);
    if (!package_id || !feature_id) return 0;
    const auto before = runtime.selections;
    auto rollback = [&](std::string message) {
        runtime.selections = before;
        refresh_validation();
        runtime.error = message;
        return 0;
    };
    if (enabled) {
        std::set<FeatureKey> visiting, done;
        std::vector<FeatureKey> order;
        std::vector<Diagnostic> diagnostics;
        const FeatureKey root{package_id, feature_id};
        if (!requirement_order(runtime, root, root, visiting, done, order, diagnostics))
            return rollback(diagnostics.front().message);
        for (const FeatureKey& key : order) {
            const Package* package = selected_package(runtime, key.first);
            const Feature* feature = find_feature(*package, key.second);
            if (key != root && feature_enabled(runtime, *package, *feature)) continue;
            if (!provider_feature_enable_one(ctx, key.first.c_str(), key.second.c_str(), 1))
                return rollback(runtime.error);
        }
        if (!runtime.validation.ok) return rollback(runtime.validation.diagnostics.front().message);
    } else {
        const Package* package = selected_package(runtime, package_id);
        const Feature* feature = package ? find_feature(*package, feature_id) : nullptr;
        if (!feature) return 0;
        std::set<FeatureKey> disabled{{package_id, feature_id}};
        bool changed;
        do {
            changed = false;
            for (const auto& other : selected_features(runtime)) {
                if (!feature_enabled(runtime, *other.package, *other.feature)) continue;
                for (const std::string& ref : other.feature->requirements) {
                    const auto parts = reference_parts(ref, 2);
                    if (disabled.count({parts[0], parts[1]}))
                        changed |= disabled.insert({other.package->id, other.feature->id}).second;
                }
            }
        } while (changed);
        for (const FeatureKey& key : disabled)
            if (nes_mod_feature_requires_restart(key.first.c_str(), key.second.c_str()))
                return rollback("Change this mod in the launcher, then restart the game.");
        for (const FeatureKey& key : disabled) {
            const Package* owner = selected_package(runtime, key.first);
            auto& selection = package_selection(runtime, *owner).features[key.second];
            selection.enabled = false;
            selection.has_enabled = true;
        }
        refresh_validation();
    }
    runtime.error.clear();
    return 1;
}

/* Unpacking a large HD pack download takes seconds: the launcher's own worker
 * does it and shows that it is busy. The hook has no macro of its own; every
 * launcher with this one has it, and an older one imports where it selects. */
#if defined(RECOMP_LAUNCHER_HAS_VERIFIED_ROM_CHANGED)
#define NES_MOD_BACKGROUND_IMPORT 1
#endif

int provider_feature_resource_count(void*, const char* package_id,
                                    const char* feature_id) {
    if (!package_id || !feature_id) return 0;
    const Package* package = selected_package(state(), package_id);
    if (!package || !find_feature(*package, feature_id)) return 0;
    return (int)std::count_if(
        package->external_roms.begin(), package->external_roms.end(),
        [&](const ExternalRom& resource) {
            return resource.feature_id == feature_id;
        }) + (int)std::count_if(package->hd_packs.begin(), package->hd_packs.end(),
            [&](const HdPack& pack) { return pack.source == "mesen" && pack.feature_id == feature_id; });
}

int provider_feature_resource_get(
    void*, const char* package_id, const char* feature_id, int index,
    RecompLauncherCModResource* out) {
    if (!package_id || !feature_id || !out || index < 0) return 0;
    const Package* package = selected_package(state(), package_id);
    if (!package || !find_feature(*package, feature_id)) return 0;
    for (const ExternalRom& resource : package->external_roms) {
        if (resource.feature_id != feature_id) continue;
        if (index-- != 0) continue;
        std::memset(out, 0, sizeof(*out));
        copy_text(out->id, resource.id);
        copy_text(out->label, resource.label);
        copy_text(out->description, resource.description);
        const PackageSelection& selection =
            state().selections[package->id];
        const auto path = selection.resources.find(resource.id);
        if (path != selection.resources.end()) copy_text(out->path, path->second);
        const ResourceVerdict verdict =
            verify_external_rom(state(), *package, resource, false);
        copy_text(out->status, verdict.status);
        if (resource.format == "n64") {
            copy_text(out->file_patterns, "*.z64,*.v64,*.n64");
            copy_text(out->file_description, "Nintendo 64 ROM images");
        } else if (resource.format == "nes") {
            copy_text(out->file_patterns, "*.nes");
            copy_text(out->file_description, "Nintendo Entertainment System ROM images");
        } else {
            copy_text(out->file_patterns, "*.*");
            copy_text(out->file_description, "ROM images");
        }
        out->required = resource.required ? 1 : 0;
        out->verified = verdict.verified ? 1 : 0;
        return 1;
    }
    for (const HdPack& pack : package->hd_packs) {
        if (pack.source != "mesen" || pack.feature_id != feature_id) continue;
        if (index-- != 0) continue;
        std::memset(out, 0, sizeof(*out));
        copy_text(out->id, pack.resource_id); copy_text(out->label, pack.label);
        copy_text(out->description, pack.description);
        const auto& resources = package_selection(state(), *package).resources;
        const auto selected = resources.find(pack.resource_id);
        if (selected != resources.end()) copy_text(out->path, selected->second);
        const ResourceVerdict verdict = verify_hd_source(state(), *package, pack, false);
        copy_text(out->status, verdict.status);
        copy_text(out->file_patterns, "*.zip,hires.txt");
        copy_text(out->file_description, "Mesen HD pack downloads");
        out->required = 1; out->verified = verdict.verified ? 1 : 0;
#if defined(NES_MOD_BACKGROUND_IMPORT)
        out->import_on_select = 1;
#endif
        return 1;
    }
    return 0;
}

int provider_feature_resource_set_path(
    void*, const char* package_id, const char* feature_id,
    const char* resource_id, const char* path) {
    if (!package_id || !feature_id || !resource_id || !path) return 0;
    const Package* package = selected_package(state(), package_id);
    if (!package || !find_feature(*package, feature_id)) return 0;
    for (const HdPack& pack : package->hd_packs) {
        if (pack.source != "mesen" || pack.feature_id != feature_id || pack.resource_id != resource_id) continue;
        if (nes_mod_feature_requires_restart(package_id, feature_id)) {
            state().error = "Choose the HD pack in the launcher, then restart the game."; return 0;
        }
        auto& selection = package_selection(state(), *package);
        selection.resources[resource_id] = path;
        selection.imported_resources.erase(resource_id);
        state().resource_cache.clear();
        state().imported_hd_packs.erase(external_rom_key(package_id, feature_id, resource_id));
        const ResourceVerdict verdict = verify_hd_source(state(), *package, pack, true);
        refresh_validation();
        state().error = verdict.verified ? std::string() : pack.label + ": " + verdict.status;
        return verdict.verified ? 1 : 0;
    }
    const auto resource = std::find_if(
        package->external_roms.begin(), package->external_roms.end(),
        [&](const ExternalRom& candidate) {
            return candidate.feature_id == feature_id &&
                   candidate.id == resource_id;
        });
    if (resource == package->external_roms.end()) return 0;
    package_selection(state(), *package).resources[resource->id] = path;
    /* The full cache key also includes version/hash. Clearing all entries is
     * cheap (owner ROMs are only verified on interaction/commit) and removes
     * stale verdicts for previous selections of this resource. */
    state().resource_cache.clear();
    if (!*path && !resource->required) {
        /* Clearing an optional selection is always a valid state. */
        refresh_validation();
        state().error.clear();
        return 1;
    }
    const ResourceVerdict verdict =
        verify_external_rom(state(), *package, *resource, true);
    refresh_validation();
    if (!verdict.verified) {
        state().error = resource->label + ": " + verdict.status;
        return 0;
    }
    state().error.clear();
    return 1;
}

int provider_feature_set_option(
    void*, const char* package_id, const char* feature_id,
    const char* option_id, const char* value) {
    if (!package_id || !feature_id || !option_id || !value) return 0;
    if (nes_mod_feature_requires_restart(package_id, feature_id)) {
        state().error = "Change this mod in the launcher, then restart the game.";
        return 0;
    }
    const Package* package = selected_package(state(), package_id);
    if (!package) return 0;
    const Feature* feature = find_feature(*package, feature_id);
    const Option* option =
        find_option(*package, feature_id, option_id);
    if (!feature || !option) return 0;
    std::string error;
    if (!validate_option_value(*option, value, &error)) {
        state().error = error;
        return 0;
    }
    package_selection(state(), *package)
        .features[feature->id].values[option->id] = value;
    refresh_validation();
    state().error.clear();
    return 1;
}

int provider_diagnostic_count(void*, const char* package_id,
                              const char* feature_id) {
    if (!package_id || !feature_id) return 0;
    return (int)std::count_if(
        state().validation.diagnostics.begin(),
        state().validation.diagnostics.end(),
        [&](const Diagnostic& diagnostic) {
            return diagnostic.package_id == package_id &&
                   diagnostic.feature_id == feature_id;
        });
}

int provider_diagnostic_get(
    void*, const char* package_id, const char* feature_id,
    int index, RecompLauncherCModDiagnostic* out) {
    if (!package_id || !feature_id || !out || index < 0) return 0;
    for (const Diagnostic& diagnostic : state().validation.diagnostics) {
        if (diagnostic.package_id != package_id ||
            diagnostic.feature_id != feature_id)
            continue;
        if (index-- != 0) continue;
        std::memset(out, 0, sizeof(*out));
        out->severity = RECOMP_MOD_DIAGNOSTIC_ERROR;
        copy_text(out->resource, diagnostic.resource);
        copy_text(out->message, diagnostic.message);
        copy_text(out->related_package_id,
                  diagnostic.related_package_id);
        copy_text(out->related_feature_id,
                  diagnostic.related_feature_id);
        return 1;
    }
    return 0;
}

#if defined(NES_MOD_BACKGROUND_IMPORT)
int provider_feature_resource_import(
    void*, const char* package_id, const char* feature_id, const char* resource_id,
    const char* path, const char*, void (*progress)(void*, float, const char*),
    void* progress_user, char* error, size_t error_size) {
    const Package* package = package_id && resource_id && path ? selected_package(state(), package_id) : nullptr;
    if (!package) return 0;
    if (progress) progress(progress_user, -1.0f, "Unpacking the HD pack...");
    /* A download that is refused leaves the one already chosen. */
    PackageSelection& selection = package_selection(state(), *package);
    const auto resources = selection.resources;
    const auto imported = selection.imported_resources;
    if (provider_feature_resource_set_path(nullptr, package_id, feature_id, resource_id, path)) return 1;
    const std::string why = state().error;
    if (error && error_size) std::snprintf(error, error_size, "%s", why.c_str());
    selection.resources = resources;
    selection.imported_resources = imported;
    state().resource_cache.clear();
    for (const HdPack& pack : package->hd_packs)
        if (pack.source == "mesen" && pack.resource_id == resource_id && resources.count(pack.resource_id))
            verify_hd_source(state(), *package, pack, true);
    refresh_validation();
    state().error = why;
    return 0;
}
#endif

RecompLauncherCModProvider provider = {
    nullptr,
    provider_package_count,
    provider_package_get,
    provider_option_get,
    provider_choice_get,
    provider_version_count,
    provider_version_get,
    provider_install,
    provider_remove,
    provider_enable,
    provider_select,
    provider_set_option,
    provider_commit,
    provider_error,
    provider_feature_count,
    provider_feature_get,
    provider_feature_option_get,
    provider_feature_choice_get,
    provider_feature_enable,
    provider_feature_set_option,
    provider_diagnostic_count,
    provider_diagnostic_get,
    ".nesmod",
    "NESRecomp mod package (.nesmod)",
    provider_commit_netplay,
    provider_feature_resource_count,
    provider_feature_resource_get,
    provider_feature_resource_set_path,
};
#endif

}  // namespace

bool mod_runtime_initialize(const fs::path& root,
                            const std::string& game_id,
                            const std::string& rom_crc32,
                            std::string* error) {
    Runtime& runtime = state();
    runtime = {};
    runtime.root = root;
    runtime.game_id = game_id;
    runtime.rom_crc32 = rom_crc32;
#if defined(CYC_MULTI_IMAGE)
    runtime.compiled_rom_crc32 = rom_crc32;
#endif
    if (game_id.empty() || !valid_crc32(rom_crc32)) {
        set_error(error, "invalid NES mod target identity");
        return false;
    }
    if (!scan(runtime, &runtime.error) ||
        !load_state(runtime, &runtime.error)) {
        set_error(error, runtime.error);
        return false;
    }
    /* A legacy/manual state file cannot keep a feature effectively enabled
     * without its newly declared owner ROM. Preserve the path, but fail closed
     * to a disabled selection until the user verifies and enables it again. */
    migrate_feature_selections(runtime);
    disable_invalid_persisted_features(runtime);
    runtime.validation = validate(runtime);
    runtime.initialized = true;
    runtime.error.clear();
    return true;
}

bool mod_runtime_commit_plan(const fs::path& rom_path, std::string* error, bool persist) {
    Runtime& runtime = state();
    if (!runtime.initialized) return true;
    /* An offline PLAY runs the player's own selection, never a host's set
     * adopted for a session that did not start. */
    if (persist) end_temporary(runtime);
    if (runtime.hd_locked) {
        const Validation pending = validate(runtime);
        std::string key;
        for (const ResolvedPlugin& plugin : pending.plugins) {
            if (plugin.id != "nesrecomp.hd-pack") continue;
            const Package* package = selected_package(runtime, plugin.package_id);
            if (package) key = package->id + ":" + package->version + ":" + plugin.feature_id;
        }
        if (key != runtime.committed_hd_key) {
            runtime.error = "Change the HD pack in the launcher, then restart the game.";
            set_error(error, runtime.error); return false;
        }
    }
    runtime.committed = {};
    runtime.committed_set.clear();
    runtime.committed_external_rom_paths.clear();
    if (!runtime.hd_locked) {
        runtime.committed_hd = {};
        runtime.committed_hd_key.clear();
        runtime.committed_hd_directory.clear();
        runtime.committed_hd_payload.clear();
        runtime.committed_hd_original_payload.clear();
        runtime.committed_hd_image.clear();
    }
    runtime.commit_succeeded = false;
    runtime.left_out.clear();
    /* Online: features whose plugins are local-only, and features that then
     * no longer validate (they require one), are left out of this session
     * only. The player's selection is kept and comes back after the session
     * (end_temporary); every peer leaves out the same, so the committed set,
     * and the session key "mods" built from it, still agree. */
    if (!persist) {
        auto leave_out = [&](const Package& package, const Feature& feature, const std::string& why) {
            if (!runtime.temporary_selection) {
                runtime.offline_selections = runtime.selections;
                runtime.temporary_selection = true;
            }
            FeatureSelection& selection = package_selection(runtime, package).features[feature.id];
            selection.enabled = false;
            selection.has_enabled = true;
            if (!runtime.left_out.empty()) runtime.left_out += ", ";
            runtime.left_out += (feature.name.empty() ? feature.id : feature.name) + " (" + why + ")";
        };
        for (const Package* package : catalog_packages(runtime))
            for (const Feature& feature : package->features) {
                std::string why;
                if (feature_enabled(runtime, *package, feature) && feature_local_only(feature, &why))
                    leave_out(*package, feature, why);
            }
        for (int pass = 0; !runtime.left_out.empty() && pass < 8; ++pass) {
            const Validation pending = validate(runtime);
            if (pending.ok) break;
            bool changed = false;
            for (const Diagnostic& diagnostic : pending.diagnostics) {
                const Package* package = selected_package(runtime, diagnostic.package_id);
                const Feature* feature = package ? find_feature(*package, diagnostic.feature_id) : nullptr;
                if (!feature || !feature_enabled(runtime, *package, *feature)) continue;
                leave_out(*package, *feature, "needs a feature left out");
                changed = true;
            }
            if (!changed) break;
        }
        if (!runtime.left_out.empty())
            std::fprintf(stderr, "[Mods] left out of this online session (local only): %s\n",
                         runtime.left_out.c_str());
    }
    if (!rom_path.empty()) {
        std::string digest;
        if (!crc32_file(rom_path, digest, &runtime.error)) {
            set_error(error, runtime.error);
            return false;
        }
        if (digest != runtime.rom_crc32) {
            runtime.error =
                "The selected ROM does not match this mod catalog target.";
            set_error(error, runtime.error);
            return false;
        }
    }
    /* Re-open and re-hash owner resources at PLAY. Cached UI validation is not
     * an activation authority: files can be deleted or replaced meanwhile. */
    runtime.resource_cache.clear();
    runtime.validation = validate(runtime);
    if (!runtime.validation.ok) {
        for (const Diagnostic& diagnostic : runtime.validation.diagnostics) {
            std::fprintf(stderr, "[Mods] %s/%s: %s (%s)\n",
                         diagnostic.package_id.c_str(),
                         diagnostic.feature_id.c_str(),
                         diagnostic.message.c_str(),
                         diagnostic.resource.c_str());
        }
        runtime.error = "Resolve the highlighted mod conflicts before Play.";
        set_error(error, runtime.error);
        return false;
    }
    if (!snapshot_committed_external_rom_paths(runtime, runtime.validation,
                                               &runtime.error)) {
        set_error(error, runtime.error);
        return false;
    }
    if (!runtime.hd_locked && !snapshot_hd_pack(runtime, runtime.validation, rom_path, &runtime.error)) {
        runtime.committed_external_rom_paths.clear();
        set_error(error, runtime.error);
        return false;
    }
    /* A netplay commit leaves the persisted offline selection as it was. */
    if (persist && !save_state(runtime, &runtime.error)) {
        runtime.committed_external_rom_paths.clear();
        runtime.committed_hd = {};
        set_error(error, runtime.error);
        return false;
    }
    runtime.committed = runtime.validation;
    runtime.committed_set = effective_set_text(runtime);
    runtime.commit_succeeded = true;
    runtime.error.clear();
    return true;
}

bool mod_runtime_commit(const fs::path& rom_path, std::string* error) {
    return mod_runtime_commit_plan(rom_path, error, true);
}

static std::set<std::string> local_only_features;

void mod_runtime_activate_plugins() {
    Runtime& runtime = state();
    if (!runtime.initialized) return;
    local_only_features.clear();
    for (NESModActivationCallback callback : reset_callbacks())
        if (callback) callback();
    for (const ResolvedPlugin& plugin : runtime.committed.plugins)
        if (plugin.callback) plugin.callback();
}

#if defined(RECOMP_LAUNCHER)
const RecompLauncherCModProvider* mod_runtime_launcher_provider() {
    /* PLAY re-reads and hashes every selected resource, a whole HD pack
     * included. The launcher runs that on its worker and keeps other provider
     * access out until it is done, so the window goes on handling input. */
#if defined(RECOMP_LAUNCHER_HAS_WORKER_MOD_COMMIT)
    provider.commit_worker_safe = 1;
#endif
#if defined(NES_MOD_BACKGROUND_IMPORT)
    provider.feature_resource_import = provider_feature_resource_import;
#endif
    return &provider;
}
#endif

/* Multi-image builds: point the catalog's target identity at the image that is
 * actually loaded. The packages' own [[target]] lists then decide which images
 * they serve (see cyc_game_image_accepted / ZELDA_EXTRA_ROMS) instead of every
 * launch being refused unless it matches the compile-time image. */
bool mod_runtime_retarget_image(const fs::path& image, std::string* error) {
#if defined(CYC_MULTI_IMAGE)
    Runtime& runtime = state();
    if (!runtime.initialized) return true;
    std::string digest = runtime.compiled_rom_crc32;
    if (!image.empty() && (!crc32_file(image, digest, error) || !valid_crc32(digest))) {
        if (error && error->empty()) *error = "cannot hash the selected ROM";
        runtime.error = error ? *error : "cannot hash the selected ROM";
        return false;
    }
    if (digest != runtime.rom_crc32) {
        runtime.rom_crc32 = std::move(digest);
        runtime.resource_cache.clear();
        runtime.validation = validate(runtime);
    }
    runtime.error.clear();
#else
    (void)image;
    (void)error;
#endif
    return true;
}

}  // namespace NESRecomp

extern "C" void nes_mod_set_rom_identity(NESModRomIdentityFn fn) {
    NESRecomp::s_rom_identity_fn = fn;
}

extern "C" int nes_mod_register_local_only_plugin(const char* plugin_id, const char* why) {
    if (!plugin_id || !NESRecomp::valid_id(plugin_id)) return 0;
    NESRecomp::local_only_plugins()[plugin_id] = why && *why ? why : "local play only";
    return 1;
}

extern "C" const char* nes_mod_runtime_left_out_c(void) {
    return NESRecomp::state().left_out.c_str();
}

extern "C" void nes_mod_set_local_only(const char* name, int required) {
    if (!name || !*name) return;
    if (required) NESRecomp::local_only_features.insert(name);
    else NESRecomp::local_only_features.erase(name);
}

extern "C" const NESModHdPack* nes_mod_hd_pack(void) {
    const NESRecomp::Runtime& runtime = NESRecomp::state();
    return runtime.commit_succeeded && runtime.committed_hd.directory
        ? &runtime.committed_hd : nullptr;
}

extern "C" void nes_mod_lock_hd_pack(void) { NESRecomp::state().hd_locked = true; }

extern "C" void nes_mod_lock_feature(const char* package_id, const char* feature_id) {
    if (package_id && feature_id)
        NESRecomp::state().locked_features.emplace(package_id, feature_id);
}

extern "C" int nes_mod_feature_requires_restart(const char* package_id, const char* feature_id) {
    using namespace NESRecomp;
    Runtime& runtime = state();
    if (!package_id || !feature_id) return 0;
    if (runtime.locked_features.count({package_id, feature_id})) return 1;
    if (!runtime.hd_locked) return 0;
    const Package* package = selected_package(runtime, package_id);
    const Feature* feature = package ? find_feature(*package, feature_id) : nullptr;
    if (!feature) return 0;
    for (const HdPack& item : package->hd_packs)
        if (item.feature_id == feature_id) return 1;
    for (const ResolvedPlugin& plugin : runtime.committed.plugins) {
        if (plugin.id != "nesrecomp.hd-pack") continue;
        const Package* active = selected_package(runtime, plugin.package_id);
        const Feature* hd = active ? find_feature(*active, plugin.feature_id) : nullptr;
        if (!hd) continue;
        std::set<std::string> groups(hd->exclusive_groups.begin(), hd->exclusive_groups.end());
        if (!hd->exclusive_group.empty()) groups.insert(hd->exclusive_group);
        if (groups.count(feature->exclusive_group)) return 1;
        for (const auto& group : feature->exclusive_groups) if (groups.count(group)) return 1;
    }
    return 0;
}

extern "C" const char* nes_mod_local_only_reason(void) {
    return NESRecomp::local_only_features.empty() ? nullptr :
        NESRecomp::local_only_features.begin()->c_str();
}

extern "C" int nes_mod_register_activation_plugin(
    const char* id, NESModActivationCallback callback) {
    if (!id || !callback || !NESRecomp::valid_id(id)) return 0;
    auto& plugins = NESRecomp::registered_plugins();
    const auto prior = plugins.find(id);
    if (prior != plugins.end() && prior->second.activation != callback)
        return 0;
    plugins[id].activation = callback;
    return 1;
}

extern "C" int nes_mod_register_hd_artwork_provider(const NESModHdArtworkProvider* provider) {
    if (!provider || !provider->id || !provider->game_id || !provider->rom_crc32 ||
        !provider->rules_sha1 || !NESRecomp::valid_id(provider->id) ||
        !NESRecomp::valid_id(provider->game_id) || !NESRecomp::valid_crc32(provider->rom_crc32) ||
        !NESRecomp::valid_sha1(provider->rules_sha1)) return 0;
    const auto result = NESRecomp::registered_hd_artwork_providers().emplace(provider->id, provider);
    return result.second || result.first->second == provider;
}

extern "C" int nes_mod_register_reset_callback(
    NESModActivationCallback callback) {
    if (!callback) return 0;
    auto& callbacks = NESRecomp::reset_callbacks();
    if (std::find(callbacks.begin(), callbacks.end(), callback) ==
        callbacks.end())
        callbacks.push_back(callback);
    return 1;
}

extern "C" int nes_mod_get_option_int(
    const char* package_id, const char* feature_id,
    const char* option_id, int fallback) {
    if (!package_id || !feature_id || !option_id) return fallback;
    NESRecomp::Runtime& runtime = NESRecomp::state();
    const NESRecomp::Package* package =
        NESRecomp::selected_package(runtime, package_id);
    if (!package) return fallback;
    const NESRecomp::Feature* feature =
        NESRecomp::find_feature(*package, feature_id);
    const NESRecomp::Option* option =
        NESRecomp::find_option(*package, feature_id, option_id);
    int64_t parsed = 0;
    if (!feature || !option ||
        !NESRecomp::parse_int(
            NESRecomp::option_value(runtime, *package, *feature, *option),
            parsed) ||
        parsed < INT32_MIN || parsed > INT32_MAX)
        return fallback;
    return (int)parsed;
}

extern "C" int nes_mod_option_value(
    const char* package_id, const char* feature_id,
    const char* option_id, char* out, uint32_t out_size) {
    if (!out || out_size == 0) return 0;
    out[0] = '\0';
    if (!package_id || !feature_id || !option_id) return 0;
    NESRecomp::Runtime& runtime = NESRecomp::state();
    const NESRecomp::Package* package =
        NESRecomp::selected_package(runtime, package_id);
    if (!package) return 0;
    const NESRecomp::Feature* feature =
        NESRecomp::find_feature(*package, feature_id);
    const NESRecomp::Option* option =
        NESRecomp::find_option(*package, feature_id, option_id);
    if (!feature || !option) return 0;
    const std::string value =
        NESRecomp::option_value(runtime, *package, *feature, *option);
    /* Truncation is a failure, not a shortened selection: the caller must be
     * able to fall back to its own default rather than act on a partial id. */
    if (value.size() + 1 > (size_t)out_size) return 0;
    std::memcpy(out, value.c_str(), value.size() + 1);
    return 1;
}

/* Is a feature ENABLED in the player's offline selection (not the committed
 * plan)? A netplay host reads its session offer from here: the match itself
 * runs vanilla plus the sealed session configuration, so the committed plan
 * is empty while the host still has to say what it would play. */
extern "C" int nes_mod_feature_selected(const char* package_id,
                                        const char* feature_id) {
    if (!package_id || !feature_id) return 0;
    NESRecomp::Runtime& runtime = NESRecomp::state();
    if (!runtime.initialized) return 0;
    const NESRecomp::Package* package =
        NESRecomp::selected_package(runtime, package_id);
    if (!package) return 0;
    const NESRecomp::Feature* feature =
        NESRecomp::find_feature(*package, feature_id);
    return feature && NESRecomp::feature_enabled(runtime, *package, *feature) ? 1 : 0;
}

extern "C" int nes_mod_feature_present(const char* package_id,
                                       const char* feature_id) {
    if (!package_id || !feature_id) return 0;
    NESRecomp::Runtime& runtime = NESRecomp::state();
    if (!runtime.initialized) return 0;
    const NESRecomp::Package* package =
        NESRecomp::selected_package(runtime, package_id);
    return package && NESRecomp::find_feature(*package, feature_id) ? 1 : 0;
}

extern "C" const char* nes_mod_netplay_external_rom_path(
    const char* package_id, const char* feature_id, const char* resource_id) {
    if (!package_id || !feature_id || !resource_id) return nullptr;
    NESRecomp::Runtime& runtime = NESRecomp::state();
    if (!runtime.initialized) return nullptr;
    const NESRecomp::Package* package =
        NESRecomp::selected_package(runtime, package_id);
    if (!package || !NESRecomp::target_matches(*package, runtime) || !NESRecomp::find_feature(*package, feature_id)) return nullptr;
    const auto resource = std::find_if(package->external_roms.begin(),
        package->external_roms.end(), [&](const NESRecomp::ExternalRom& candidate) {
            return candidate.feature_id == feature_id && candidate.id == resource_id;
        });
    if (resource == package->external_roms.end()) return nullptr;
    const auto verdict = NESRecomp::verify_external_rom(runtime, *package, *resource, true);
    if (!verdict.verified) {runtime.error=resource->label+": "+verdict.status;return nullptr;}
    const auto& selected = NESRecomp::package_selection(runtime, *package).resources;
    const auto path=selected.find(resource_id);if(path==selected.end())return nullptr;
    std::string& stable=runtime.netplay_source_paths[NESRecomp::external_rom_key(package_id,feature_id,resource_id)];
    stable=path->second;return stable.c_str();
}

extern "C" const char* nes_mod_external_rom_path(
    const char* package_id, const char* feature_id, const char* resource_id) {
    if (!package_id || !feature_id || !resource_id) return nullptr;
    NESRecomp::Runtime& runtime = NESRecomp::state();
    if (!runtime.initialized || !runtime.commit_succeeded) return nullptr;
    const auto path = runtime.committed_external_rom_paths.find(
        NESRecomp::external_rom_key(package_id, feature_id, resource_id));
    return path == runtime.committed_external_rom_paths.end()
        ? nullptr : path->second.c_str();
}

extern "C" int nes_mod_read_package_file(const char* package_id, const char* relative,
                                         uint8_t** out, uint32_t* out_len) {
    using namespace NESRecomp;
    if (out) *out = nullptr;
    if (out_len) *out_len = 0;
    if (!package_id || !relative || !out || !out_len) return 0;
    Runtime& runtime = state();
    if (!runtime.initialized || !runtime.commit_succeeded) return 0;
    const bool active = std::any_of(runtime.committed.plugins.begin(), runtime.committed.plugins.end(),
        [&](const ResolvedPlugin& plugin) { return plugin.package_id == package_id; });
    const Package* package = active ? selected_package(runtime, package_id) : nullptr;
    if (!package || !target_matches(*package, runtime)) return 0;
    fs::path path;
    std::string error;
    if (!package_file_path(*package, relative, path, &error, "Package file")) {
        runtime.error = std::string(package_id) + ": " + error;
        return 0;
    }
    std::error_code ec;
    const bool regular = fs::is_regular_file(path, ec);
    const uintmax_t size = regular && !ec ? fs::file_size(path, ec) : 0;
    if (!regular || ec || size > (64u << 20)) {
        runtime.error = std::string(package_id) + ": cannot read " + relative;
        return 0;
    }
    uint8_t* data = static_cast<uint8_t*>(std::malloc(size ? (size_t)size : 1));
    std::ifstream file(path, std::ios::binary);
    if (!data || !file.read(reinterpret_cast<char*>(data), (std::streamsize)size)) {
        std::free(data);
        runtime.error = std::string(package_id) + ": cannot read " + relative;
        return 0;
    }
    *out = data;
    *out_len = (uint32_t)size;
    return 1;
}

extern "C" int nes_mod_runtime_initialize_c(
    const char* root, const char* game_id, const char* rom_crc32) {
    std::string error;
    return NESRecomp::mod_runtime_initialize(
        root ? fs::path(root) : fs::path("mods"),
        game_id ? game_id : "",
        rom_crc32 ? rom_crc32 : "", &error) ? 1 : 0;
}

extern "C" int nes_mod_runtime_commit_c(const char* rom_path) {
    std::string error;
    return NESRecomp::mod_runtime_commit(
        rom_path ? fs::path(rom_path) : fs::path(), &error) ? 1 : 0;
}

/* Multi-image builds: the catalog's target identity is the image that is
 * actually loaded, not the one the program was compiled from. The packages'
 * own [[target]] lists then decide which images they serve
 * (cyc_game_image_accepted / ZELDA_EXTRA_ROMS), instead of every launch being
 * refused unless it matches the compile-time image. */
extern "C" int nes_mod_runtime_retarget_c(const char* rom_path) {
    std::string error;
    return NESRecomp::mod_runtime_retarget_image(
        rom_path ? fs::path(rom_path) : fs::path(), &error) ? 1 : 0;
}

/* Netplay launch: the same commit as PLAY (the launcher provider's
 * commit_netplay), reachable from a headless / env-driven launch too, without
 * writing the persisted offline selection. */
extern "C" int nes_mod_runtime_commit_netplay_c(const char* rom_path) {
    std::string error;
    return NESRecomp::mod_runtime_commit_plan(
        rom_path ? fs::path(rom_path) : fs::path(), &error, false) ? 1 : 0;
}

namespace {

int copy_out(const std::string& text, char* out, uint32_t cap) {
    if (out && cap) std::snprintf(out, cap, "%s", text.c_str());
    return (int)text.size();
}

struct SetLine {
    std::string package_id, version, feature_id;
    std::vector<std::pair<std::string, std::string>> options;
};

/* "<package>@<version>/<feature> <option>=<value> ..." lines; "(none)" and
 * blank lines carry nothing. false on a line that is not of that form. */
bool parse_set(const char* want, std::vector<SetLine>& lines) {
    std::istringstream in{std::string(want)};
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line == "(none)") continue;
        const std::size_t at = line.find('@');
        const std::size_t slash = line.find('/', at == std::string::npos ? 0 : at);
        if (at == std::string::npos || slash == std::string::npos || at == 0) return false;
        SetLine item;
        item.package_id = line.substr(0, at);
        item.version = line.substr(at + 1, slash - at - 1);
        std::istringstream rest(line.substr(slash + 1));
        rest >> item.feature_id;
        std::string token;
        while (rest >> token) {
            const std::size_t eq = token.find('=');
            if (eq == std::string::npos || eq == 0) return false;
            item.options.emplace_back(token.substr(0, eq), token.substr(eq + 1));
        }
        if (item.feature_id.empty()) return false;
        lines.push_back(std::move(item));
    }
    return true;
}

/* NES_MODSET_OK when every line names something this build has and accepts;
 * otherwise the first thing it cannot honour, said so a player can act. */
int honourable(NESRecomp::Runtime& runtime, const std::vector<SetLine>& lines, std::string& why) {
    using namespace NESRecomp;
    for (const SetLine& item : lines) {
        const auto by_id = runtime.packages.find(item.package_id);
        if (by_id == runtime.packages.end() || by_id->second.empty()) {
            why = "missing mod: " + item.package_id;
            return NES_MODSET_MISSING;
        }
        const auto by_ver = by_id->second.find(item.version);
        if (by_ver == by_id->second.end()) {
            why = item.package_id + " needs version " + item.version;
            return NES_MODSET_VERSION;
        }
        if (!find_feature(by_ver->second, item.feature_id)) {
            why = item.package_id + " has no feature " + item.feature_id;
            return NES_MODSET_OPTION;
        }
        for (const auto& [id, value] : item.options) {
            const Option* option = find_option(by_ver->second, item.feature_id, id);
            if (!option) { why = item.package_id + " has no option " + id; return NES_MODSET_OPTION; }
            if (!validate_option_value(*option, value, nullptr)) {
                why = id + "=" + value + " is not available here";
                return NES_MODSET_OPTION;
            }
        }
    }
    return NES_MODSET_OK;
}

}  // namespace

extern "C" int nes_mod_runtime_effective_set_c(char* out, uint32_t cap) {
    NESRecomp::Runtime& runtime = NESRecomp::state();
    return copy_out(runtime.initialized ? NESRecomp::effective_set_text(runtime) : "(none)\n", out, cap);
}

extern "C" int nes_mod_runtime_committed_identity_c(char* out, uint32_t cap) {
    NESRecomp::Runtime& runtime = NESRecomp::state();
    if (!runtime.initialized || !runtime.commit_succeeded) return copy_out("", out, cap);
    return copy_out(NESRecomp::set_identity(runtime, runtime.committed_set), out, cap);
}

extern "C" int nes_mod_runtime_offer_identity_c(char* out, uint32_t cap) {
    NESRecomp::Runtime& runtime = NESRecomp::state();
    if (!runtime.initialized) return copy_out("", out, cap);
    return copy_out(NESRecomp::set_identity(runtime, NESRecomp::effective_set_text(runtime)), out, cap);
}

extern "C" int nes_mod_runtime_check_set_c(const char* want, char* reason, uint32_t cap) {
    NESRecomp::Runtime& runtime = NESRecomp::state();
    std::string why;
    int verdict = NES_MODSET_OK;
    std::vector<SetLine> lines;
    if (!want || !parse_set(want, lines)) {
        why = "the host's mod set is not readable";
        verdict = NES_MODSET_OPTION;
    } else if (NESRecomp::effective_set_text(runtime) != (lines.empty() ? std::string("(none)\n") : std::string(want))) {
        verdict = honourable(runtime, lines, why);
        if (verdict == NES_MODSET_OK) {
            why = "your mod selection differs from the host's";
            verdict = NES_MODSET_OPTION;
        }
    }
    copy_out(why, reason, cap);
    return verdict;
}

extern "C" int nes_mod_runtime_adopt_set_c(const char* want, char* reason, uint32_t cap) {
    using namespace NESRecomp;
    Runtime& runtime = state();
    std::string why;
    std::vector<SetLine> lines;
    if (!runtime.initialized) { copy_out("the mod catalog is not loaded", reason, cap); return NES_MODSET_MISSING; }
    if (!want || !parse_set(want, lines)) { copy_out("the host's mod set is not readable", reason, cap); return NES_MODSET_OPTION; }
    const int verdict = honourable(runtime, lines, why);
    if (verdict != NES_MODSET_OK) { copy_out(why, reason, cap); return verdict; }
    /* The whole selection is the host's: every feature off, then the host's
     * features on with its option values. Nothing is persisted; the player's
     * own selection comes back when the session ends or at an offline PLAY. */
    const auto before = runtime.selections;
    for (const Package* package : catalog_packages(runtime))
        for (const Feature& feature : package->features) {
            FeatureSelection& selection = package_selection(runtime, *package).features[feature.id];
            selection.enabled = false;
            selection.has_enabled = true;
        }
    for (const SetLine& item : lines) {
        PackageSelection& package_state = runtime.selections[item.package_id];
        package_state.version = item.version;
        FeatureSelection& selection = package_state.features[item.feature_id];
        selection.enabled = true;
        selection.has_enabled = true;
        for (const auto& [id, value] : item.options) selection.values[id] = value;
    }
    const Validation adopted = validate(runtime);
    std::string failure;
    if (!adopted.ok) {
        /* The one error of an adoption: a mod in the host's set needs something
         * this player must import (an owner ROM, a patch) that a transfer
         * cannot bring. Name the mod and what it needs. */
        if (adopted.diagnostics.empty()) {
            failure = "the host's mod set does not validate here";
        } else {
            const Diagnostic& d = adopted.diagnostics.front();
            const Package* package = selected_package(runtime, d.package_id);
            const Feature* feature = package ? find_feature(*package, d.feature_id) : nullptr;
            std::string mod = package && !package->name.empty() ? package->name : d.package_id;
            if (feature) mod += " / " + (feature->name.empty() ? feature->id : feature->name);
            failure = mod + " needs " + (d.resource.empty() ? d.message : d.resource + ": " + d.message);
        }
    }
    else if (effective_set_text(runtime) != (lines.empty() ? std::string("(none)\n") : std::string(want)))
        failure = "the host's mod set could not be reproduced here";
    for (const auto& [package_id, feature_id] : runtime.locked_features) {
        if (!failure.empty()) break;
        const auto was = before.find(package_id);
        const auto now = runtime.selections.find(package_id);
        const bool on_before = was != before.end() && was->second.features.count(feature_id) &&
                               was->second.features.at(feature_id).enabled;
        const bool on_now = now != runtime.selections.end() && now->second.features.count(feature_id) &&
                            now->second.features.at(feature_id).enabled;
        if (on_before != on_now) failure = "match the host's mods in the launcher, then restart the game";
    }
    if (!failure.empty()) {
        runtime.selections = before;
        runtime.validation = validate(runtime);
        copy_out(failure, reason, cap);
        return NES_MODSET_OPTION;
    }
    if (!runtime.temporary_selection) {
        runtime.offline_selections = before;
        runtime.temporary_selection = true;
    }
    runtime.validation = adopted;
    copy_out("", reason, cap);
    return NES_MODSET_OK;
}

extern "C" void nes_mod_runtime_end_temporary_c(void) {
    NESRecomp::end_temporary(NESRecomp::state());
}

namespace {
bool row_field(char* dst, size_t cap, const std::string& value) {
    if (value.size() + 1 > cap) return false;
    std::memcpy(dst, value.c_str(), value.size() + 1);
    return true;
}
}  // namespace

extern "C" int nes_mod_runtime_plan_rows_c(NesModPkgRow* out, int max) {
    using namespace NESRecomp;
    Runtime& runtime = state();
    if (!out || max <= 0 || !runtime.initialized) return 0;
    int n = 0;
    for (const Package* package : catalog_packages(runtime)) {
        if (n >= max) break;
        std::string features;
        for (const Feature& feature : package->features) {
            if (!feature_enabled(runtime, *package, feature)) continue;
            if (feature_local_only(feature, nullptr)) continue;
            if (!features.empty()) features += ',';
            features += feature.id;
        }
        if (features.empty()) continue;
        NesModPkgRow row;
        std::memset(&row, 0, sizeof(row));
        if (!row_field(row.id, sizeof(row.id), package->id) ||
            !row_field(row.version, sizeof(row.version), package->version))
            continue;
        std::snprintf(row.name, sizeof(row.name), "%s", package->name.empty() ? package->id.c_str() : package->name.c_str());
        std::snprintf(row.features, sizeof(row.features), "%s", features.c_str());
        out[n++] = row;
    }
    return n;
}

extern "C" int nes_mod_runtime_installed_rows_c(NesModPkgRow* out, int max) {
    NESRecomp::Runtime& runtime = NESRecomp::state();
    if (!out || max <= 0 || !runtime.initialized) return 0;
    int n = 0;
    for (const auto& [id, versions] : runtime.packages)
        for (const auto& [version, package] : versions) {
            if (n >= max) return n;
            NesModPkgRow row;
            std::memset(&row, 0, sizeof(row));
            if (!row_field(row.id, sizeof(row.id), id) || !row_field(row.version, sizeof(row.version), version))
                continue;
            std::snprintf(row.name, sizeof(row.name), "%s", package.name.empty() ? id.c_str() : package.name.c_str());
            out[n++] = row;
        }
    return n;
}

extern "C" int nes_mod_runtime_have_package_c(const char* package_id, const char* version,
                                              char* name, uint32_t name_cap) {
    NESRecomp::Runtime& runtime = NESRecomp::state();
    if (name && name_cap) name[0] = '\0';
    if (!package_id) return -1;
    const auto it = runtime.packages.find(package_id);
    if (it == runtime.packages.end() || it->second.empty()) return -1;
    const NESRecomp::Package& any = it->second.begin()->second;
    copy_out(any.name.empty() ? std::string(package_id) : any.name, name, name_cap);
    if (!version || !version[0]) return 1;
    return it->second.count(version) ? 1 : 0;
}

extern "C" int nes_mod_runtime_missing_files_c(const char* package_id, char* out, uint32_t cap) {
    using namespace NESRecomp;
    Runtime& runtime = state();
    if (out && cap) out[0] = '\0';
    if (!package_id || !runtime.initialized) return 0;
    const Package* package = selected_package(runtime, package_id);
    if (!package) return 0;
    int count = 0;
    std::string list;
    for (const Feature& feature : package->features) {
        bool missing = false;
        for (const ExternalRom& resource : package->external_roms) {
            if (resource.feature_id != feature.id || !resource.required) continue;
            if (!verify_external_rom(runtime, *package, resource, false).verified) { missing = true; break; }
        }
        if (!missing) continue;
        ++count;
        if (!list.empty()) list += ',';
        list += feature.id;
    }
    if (out && cap && list.size() < cap) std::memcpy(out, list.c_str(), list.size() + 1);
    return count;
}

extern "C" int nes_mod_runtime_export_package_c(const char* package_id, const char* version,
                                                uint8_t** out, uint32_t* out_len,
                                                char* sha256_hex, uint32_t sha_cap,
                                                char* err, uint32_t err_cap) {
    NESRecomp::Runtime& runtime = NESRecomp::state();
    auto fail = [&](const std::string& why) { copy_out(why, err, err_cap); return 0; };
    if (out) *out = nullptr;
    if (out_len) *out_len = 0;
    if (sha256_hex && sha_cap) sha256_hex[0] = '\0';
    if (err && err_cap) err[0] = '\0';
    if (!package_id || !version || !out || !out_len) return fail("bad arguments");
    if (!runtime.initialized) return fail("the mod catalog is not loaded");
    const auto by_id = runtime.packages.find(package_id);
    if (by_id == runtime.packages.end()) return fail(std::string("not installed: ") + package_id);
    const auto by_ver = by_id->second.find(version);
    if (by_ver == by_id->second.end())
        return fail(std::string(package_id) + " is not installed at version " + version);
    std::vector<uint8_t> bytes;
    std::string error;
    if (!NESRecomp::zip_store_tree(by_ver->second.root, bytes, &error))
        return fail(error.empty() ? "could not pack the package" : error);
    uint8_t digest[32];
    rmod_sha256_compute(bytes.data(), bytes.size(), digest);
    const std::string hex = NESRecomp::hex32(digest);
    if (sha256_hex && sha_cap < hex.size() + 1) return fail("digest buffer too small");
    copy_out(hex, sha256_hex, sha_cap);
    uint8_t* blob = (uint8_t*)std::malloc(bytes.size() ? bytes.size() : 1);
    if (!blob) return fail("out of memory packing the package");
    if (!bytes.empty()) std::memcpy(blob, bytes.data(), bytes.size());
    *out = blob;
    *out_len = (uint32_t)bytes.size();
    return 1;
}

extern "C" void nes_mod_runtime_free_blob_c(uint8_t* blob) { std::free(blob); }

extern "C" int nes_mod_runtime_install_blob_c(const uint8_t* data, uint32_t len,
                                              const char* expect_sha256,
                                              char* installed_id, uint32_t id_cap,
                                              char* installed_ver, uint32_t ver_cap,
                                              char* err, uint32_t err_cap) {
    using namespace NESRecomp;
    Runtime& runtime = state();
    auto fail = [&](const std::string& why) { copy_out(why, err, err_cap); return 0; };
    if (installed_id && id_cap) installed_id[0] = '\0';
    if (installed_ver && ver_cap) installed_ver[0] = '\0';
    if (err && err_cap) err[0] = '\0';
    if (!data || !len) return fail("nothing was received");
    if (!expect_sha256 || !*expect_sha256) return fail("refusing to install without a digest to check against");
    if (!runtime.initialized) return fail("the mod catalog is not loaded");
    /* Checked before the archive is parsed or written anywhere. */
    uint8_t digest[32];
    rmod_sha256_compute(data, len, digest);
    std::string want(expect_sha256);
    std::transform(want.begin(), want.end(), want.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    if (hex32(digest) != want)
        return fail("the package that arrived is not the one the host sent (digest mismatch); nothing was installed");
    const uint64_t nonce = (uint64_t)std::chrono::high_resolution_clock::now().time_since_epoch().count();
    std::error_code ec;
    fs::create_directories(runtime.root, ec);
    const fs::path staged = runtime.root / (".incoming-" + std::to_string(nonce) + ".nesmod");
    {
        std::ofstream file(staged, std::ios::binary | std::ios::trunc);
        if (file) file.write((const char*)data, (std::streamsize)len);
        if (!file) {
            std::error_code ignored;
            fs::remove(staged, ignored);
            return fail("cannot write the incoming package");
        }
    }
    std::string id, version, error;
    const bool ok = install_archive(runtime, staged, &id, &version, &error, /*replace=*/true);
    std::error_code ignored;
    fs::remove(staged, ignored);
    if (!ok) return fail(error.empty() ? "the package could not be installed" : error);
    if (!scan(runtime, &error)) return fail(error.empty() ? "installed, but the catalog could not be re-read" : error);
    runtime.selections[id].version = version;
    runtime.validation = validate(runtime);
    copy_out(id, installed_id, id_cap);
    copy_out(version, installed_ver, ver_cap);
    return 1;
}

extern "C" void nes_mod_runtime_activate_plugins_c(void) {
    NESRecomp::mod_runtime_activate_plugins();
}

extern "C" const char* nes_mod_runtime_last_error_c(void) {
    return NESRecomp::state().error.c_str();
}

extern "C" const RecompLauncherCModProvider*
nes_mod_runtime_launcher_provider_c(void) {
#if defined(RECOMP_LAUNCHER)
    return NESRecomp::state().initialized
        ? NESRecomp::mod_runtime_launcher_provider() : nullptr;
#else
    return nullptr;
#endif
}
