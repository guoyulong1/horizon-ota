#include "manifest.h"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace ota {
namespace {
using json = nlohmann::json;

constexpr std::size_t kMaxManifestBytes = 64 * 1024;

bool IsAscii(const std::string& text) {
  for (const unsigned char ch : text) {
    if (ch >= 0x80) {
      return false;
    }
  }
  return true;
}

class StrictBuilder : public nlohmann::json_sax<json> {
 public:
  bool null() override { return Fail("json null is not allowed"); }

  bool boolean(bool value) override { return Add(json(value)); }

  bool number_integer(json::number_integer_t value) override {
    return Add(json(value));
  }

  bool number_unsigned(json::number_unsigned_t value) override {
    return Add(json(value));
  }

  bool number_float(json::number_float_t, const std::string&) override {
    return Fail("floating-point numbers are not allowed");
  }

  bool string(std::string& value) override { return Add(json(std::move(value))); }

  bool binary(json::binary_t&) override {
    return Fail("binary values are not allowed");
  }

  bool start_object(std::size_t) override {
    stack_.push_back(Frame{json::object(), "", false});
    return true;
  }

  bool key(std::string& value) override {
    if (stack_.empty() || stack_.back().is_array) {
      return Fail("object key outside object");
    }
    if (!IsAscii(value)) {
      return Fail("object key must be ASCII");
    }
    stack_.back().key = std::move(value);
    return true;
  }

  bool end_object() override {
    if (stack_.empty() || stack_.back().is_array) {
      return Fail("unexpected end of object");
    }
    json finished = std::move(stack_.back().value);
    stack_.pop_back();
    return Add(std::move(finished));
  }

  bool start_array(std::size_t) override {
    stack_.push_back(Frame{json::array(), "", true});
    return true;
  }

  bool end_array() override {
    if (stack_.empty() || !stack_.back().is_array) {
      return Fail("unexpected end of array");
    }
    json finished = std::move(stack_.back().value);
    stack_.pop_back();
    return Add(std::move(finished));
  }

  bool parse_error(std::size_t, const std::string&,
                   const nlohmann::detail::exception& exception) override {
    return Fail(exception.what());
  }

  json root;
  std::string error;

 private:
  struct Frame {
    json value;
    std::string key;
    bool is_array = false;
  };

  bool Fail(const std::string& message) {
    if (error.empty()) {
      error = message;
    }
    return false;
  }

  bool Add(json value) {
    if (stack_.empty()) {
      if (has_root_) {
        return Fail("trailing json value");
      }
      root = std::move(value);
      has_root_ = true;
      return true;
    }
    Frame& frame = stack_.back();
    if (frame.is_array) {
      frame.value.push_back(std::move(value));
      return true;
    }
    if (frame.value.contains(frame.key)) {
      return Fail("duplicate key: " + frame.key);
    }
    frame.value.emplace(frame.key, std::move(value));
    return true;
  }

  std::vector<Frame> stack_;
  bool has_root_ = false;
};

bool LoadJson(const std::string& text, json* out, std::string* error) {
  if (text.size() > kMaxManifestBytes) {
    *error = "manifest exceeds 64 KiB";
    return false;
  }
  StrictBuilder builder;
  const bool parsed = json::sax_parse(text, &builder);
  if (!parsed || !builder.error.empty()) {
    *error = builder.error.empty() ? "invalid json" : builder.error;
    return false;
  }
  if (!builder.root.is_object()) {
    *error = "manifest must be a json object";
    return false;
  }
  *out = std::move(builder.root);
  return true;
}

bool IsToken(const std::string& value, std::size_t max_len, bool allow_comma) {
  if (value.empty() || value.size() > max_len) {
    return false;
  }
  for (const unsigned char ch : value) {
    const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' ||
                    ch == '+' || ch == '-' || (allow_comma && ch == ',');
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool IsLowerHex(const std::string& value, std::size_t length) {
  if (value.size() != length) {
    return false;
  }
  for (const unsigned char ch : value) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return false;
    }
  }
  return true;
}

bool IsVersion(const std::string& value) {
  std::size_t index = 0;
  const auto part = [&]() {
    if (index >= value.size() || value[index] < '0' || value[index] > '9') {
      return false;
    }
    if (value[index] == '0') {
      ++index;
      return true;
    }
    while (index < value.size() && value[index] >= '0' && value[index] <= '9') {
      ++index;
    }
    return true;
  };
  if (!part() || index >= value.size() || value[index++] != '.') {
    return false;
  }
  if (!part() || index >= value.size() || value[index++] != '.') {
    return false;
  }
  return part() && index == value.size();
}

bool ReadFixed(const std::string& value, std::size_t index, int width, int* out) {
  int number = 0;
  for (int i = 0; i < width; ++i) {
    const unsigned char ch = static_cast<unsigned char>(value[index + static_cast<std::size_t>(i)]);
    if (ch < '0' || ch > '9') {
      return false;
    }
    number = number * 10 + (ch - '0');
  }
  *out = number;
  return true;
}

bool IsLeapYear(int year) {
  return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

bool IsUtcTimestamp(const std::string& value) {
  if (value.size() != 20 || value[4] != '-' || value[7] != '-' || value[10] != 'T' ||
      value[13] != ':' || value[16] != ':' || value[19] != 'Z') {
    return false;
  }
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (!ReadFixed(value, 0, 4, &year) || !ReadFixed(value, 5, 2, &month) ||
      !ReadFixed(value, 8, 2, &day) || !ReadFixed(value, 11, 2, &hour) ||
      !ReadFixed(value, 14, 2, &minute) || !ReadFixed(value, 17, 2, &second)) {
    return false;
  }
  if (month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59) {
    return false;
  }
  static const int kDays[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int days = kDays[month];
  if (month == 2 && IsLeapYear(year)) {
    days = 29;
  }
  return day >= 1 && day <= days;
}

bool IsWindow(const std::string& value) {
  if (value.size() != 11 || value[2] != ':' || value[5] != '-' || value[8] != ':') {
    return false;
  }
  const auto hour = [](char high, char low) {
    if (high < '0' || high > '9' || low < '0' || low > '9') {
      return false;
    }
    const int number = (high - '0') * 10 + (low - '0');
    return number <= 23;
  };
  const auto minute = [](char high, char low) {
    if (high < '0' || high > '9' || low < '0' || low > '9') {
      return false;
    }
    const int number = (high - '0') * 10 + (low - '0');
    return number <= 59;
  };
  return hour(value[0], value[1]) && minute(value[3], value[4]) &&
         hour(value[6], value[7]) && minute(value[9], value[10]);
}

bool IsReleasePath(const std::string& path) {
  constexpr char kPrefix[] = "files/";
  if (path.size() < sizeof(kPrefix) || path.compare(0, 6, kPrefix) != 0) {
    return false;
  }
  const std::string segment = path.substr(6);
  if (segment == "." || segment == "..") {
    return false;
  }
  return IsToken(segment, 128, false);
}

bool NonNegativeInteger(const json& object, const char* key, bool required,
                        long long* out, std::string* error) {
  const auto it = object.find(key);
  if (it == object.end()) {
    if (!required) {
      return true;
    }
    *error = std::string("missing integer field: ") + key;
    return false;
  }
  if (it->is_boolean() || !it->is_number_integer()) {
    *error = std::string("invalid integer field: ") + key;
    return false;
  }
  if (it->is_number_unsigned()) {
    const auto value = it->get<std::uint64_t>();
    if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      *error = std::string("integer out of range: ") + key;
      return false;
    }
    *out = static_cast<long long>(value);
    return true;
  }
  const auto value = it->get<std::int64_t>();
  if (value < 0) {
    *error = std::string("negative integer field: ") + key;
    return false;
  }
  *out = value;
  return true;
}

bool RequireString(const json& object, const char* key, std::string* out,
                   std::string* error) {
  const auto it = object.find(key);
  if (it == object.end() || !it->is_string()) {
    *error = std::string("missing or invalid string field: ") + key;
    return false;
  }
  *out = it->get<std::string>();
  return true;
}

bool Contains(const std::vector<std::string>& values, const std::string& target) {
  return std::find(values.begin(), values.end(), target) != values.end();
}

void AppendEscaped(std::string* out, const std::string& text) {
  static const char kHex[] = "0123456789abcdef";
  out->push_back('"');
  for (const unsigned char ch : text) {
    if (ch == '"') {
      out->append("\\\"");
    } else if (ch == '\\') {
      out->append("\\\\");
    } else if (ch < 0x20) {
      out->append("\\u00");
      out->push_back(kHex[ch >> 4]);
      out->push_back(kHex[ch & 0x0f]);
    } else {
      out->push_back(static_cast<char>(ch));
    }
  }
  out->push_back('"');
}

bool AppendValue(std::string* out, const json& value, const std::string* key);

bool AppendObject(std::string* out, const json& value) {
  std::vector<std::string> keys;
  keys.reserve(value.size());
  for (auto it = value.begin(); it != value.end(); ++it) {
    keys.push_back(it.key());
  }
  std::sort(keys.begin(), keys.end());
  out->push_back('{');
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if (i != 0) {
      out->push_back(',');
    }
    AppendEscaped(out, keys[i]);
    out->push_back(':');
    if (!AppendValue(out, value.at(keys[i]), &keys[i])) {
      return false;
    }
  }
  out->push_back('}');
  return true;
}

bool AppendArray(std::string* out, const json& value, const std::string* key) {
  std::vector<json> items;
  items.reserve(value.size());
  for (const auto& item : value) {
    items.push_back(item);
  }
  if (key != nullptr && (*key == "hardware_compat" || *key == "layouts")) {
    for (const auto& item : items) {
      if (!item.is_string()) {
        return false;
      }
    }
    std::sort(items.begin(), items.end(), [](const json& left, const json& right) {
      return left.get<std::string>() < right.get<std::string>();
    });
  } else if (key != nullptr && *key == "components") {
    for (const auto& item : items) {
      if (!item.is_object() || !item.contains("name") || !item["name"].is_string()) {
        return false;
      }
    }
    std::sort(items.begin(), items.end(), [](const json& left, const json& right) {
      return left["name"].get<std::string>() < right["name"].get<std::string>();
    });
  }
  out->push_back('[');
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (i != 0) {
      out->push_back(',');
    }
    if (!AppendValue(out, items[i], nullptr)) {
      return false;
    }
  }
  out->push_back(']');
  return true;
}

bool AppendValue(std::string* out, const json& value, const std::string* key) {
  if (value.is_object()) {
    return AppendObject(out, value);
  }
  if (value.is_array()) {
    return AppendArray(out, value, key);
  }
  if (value.is_string()) {
    AppendEscaped(out, value.get<std::string>());
    return true;
  }
  if (value.is_boolean()) {
    out->append(value.get<bool>() ? "true" : "false");
    return true;
  }
  if (value.is_number_unsigned()) {
    out->append(std::to_string(value.get<std::uint64_t>()));
    return true;
  }
  if (value.is_number_integer()) {
    out->append(std::to_string(value.get<std::int64_t>()));
    return true;
  }
  return false;
}

bool CanonicalBytes(const json& root, std::string* out, std::string* error) {
  json copy = root;
  copy.erase("release_id");
  copy.erase("created_at");
  if (!copy.contains("min_version_code")) {
    copy["min_version_code"] = 0;
  }
  if (!copy.contains("min_data_schema_version")) {
    copy["min_data_schema_version"] = 0;
  }
  if (copy.contains("data_schema_version") && copy["data_schema_version"].is_number_integer()) {
    const bool unlimited = copy["data_schema_version"].is_number_unsigned()
                               ? copy["data_schema_version"].get<std::uint64_t>() == 0
                               : copy["data_schema_version"].get<std::int64_t>() == 0;
    if (unlimited) {
      copy.erase("data_schema_version");
    }
  }
  std::string canonical;
  if (!AppendValue(&canonical, copy, nullptr)) {
    *error = "cannot canonicalize manifest";
    return false;
  }
  *out = std::move(canonical);
  return true;
}

std::string Sha256Hex(const std::string& data) {
  unsigned char hash[EVP_MAX_MD_SIZE];
  unsigned int length = 0;
  if (EVP_Digest(data.data(), data.size(), hash, &length, EVP_sha256(), nullptr) != 1 ||
      length != 32) {
    return {};
  }
  static const char kHex[] = "0123456789abcdef";
  std::string hex(64, '\0');
  for (unsigned int i = 0; i < length; ++i) {
    hex[static_cast<std::size_t>(i) * 2] = kHex[hash[i] >> 4];
    hex[static_cast<std::size_t>(i) * 2 + 1] = kHex[hash[i] & 0x0f];
  }
  return hex;
}

bool Validate(const json& root, Manifest* manifest, std::string* error) {
  long long schema_version = 0;
  if (!NonNegativeInteger(root, "schema_version", true, &schema_version, error)) {
    return false;
  }
  if (schema_version != 1) {
    *error = "unsupported schema_version";
    return false;
  }
  manifest->schema_version = 1;

  if (!RequireString(root, "release_id", &manifest->release_id, error) ||
      !IsLowerHex(manifest->release_id, 64)) {
    *error = "release_id must be 64 lowercase hex digits";
    return false;
  }
  if (!RequireString(root, "version", &manifest->version, error) ||
      !IsVersion(manifest->version)) {
    *error = "version must be major.minor.patch without leading zeros";
    return false;
  }
  if (!NonNegativeInteger(root, "version_code", true, &manifest->version_code, error) ||
      !NonNegativeInteger(root, "security_version", true, &manifest->security_version,
                          error)) {
    return false;
  }
  if (!RequireString(root, "model", &manifest->model, error) ||
      !IsToken(manifest->model, 64, false)) {
    *error = "invalid model";
    return false;
  }

  const auto hardware = root.find("hardware_compat");
  if (hardware == root.end() || !hardware->is_array()) {
    *error = "missing hardware_compat array";
    return false;
  }
  for (const auto& item : *hardware) {
    if (!item.is_string()) {
      *error = "hardware_compat entries must be strings";
      return false;
    }
    const std::string id = item.get<std::string>();
    if (!IsToken(id, 64, true)) {
      *error = "invalid hardware_compat entry";
      return false;
    }
    if (Contains(manifest->hardware_compat, id)) {
      *error = "duplicate hardware_compat entry";
      return false;
    }
    manifest->hardware_compat.push_back(id);
  }
  if (manifest->hardware_compat.empty()) {
    *error = "hardware_compat is empty";
    return false;
  }

  if (!NonNegativeInteger(root, "min_version_code", false, &manifest->min_version_code,
                          error) ||
      !NonNegativeInteger(root, "min_data_schema_version", false,
                          &manifest->min_data_schema_version, error) ||
      !NonNegativeInteger(root, "data_schema_version", false, &manifest->data_schema_version,
                          error)) {
    return false;
  }
  if (manifest->data_schema_version > 0 &&
      manifest->data_schema_version < manifest->min_data_schema_version) {
    *error = "data_schema_version is below min_data_schema_version";
    return false;
  }

  if (!RequireString(root, "created_at", &manifest->created_at, error) ||
      !IsUtcTimestamp(manifest->created_at)) {
    *error = "created_at must be YYYY-MM-DDThh:mm:ssZ";
    return false;
  }

  const auto install = root.find("install");
  if (install == root.end() || !install->is_object()) {
    *error = "missing install object";
    return false;
  }
  if (!RequireString(*install, "mode", &manifest->install_mode, error)) {
    return false;
  }
  if (manifest->install_mode != "download-only" &&
      manifest->install_mode != "reboot-required" &&
      manifest->install_mode != "immediate") {
    *error = "invalid install.mode";
    return false;
  }
  const auto layouts = install->find("layouts");
  if (layouts == install->end() || !layouts->is_array()) {
    *error = "missing install.layouts";
    return false;
  }
  for (const auto& item : *layouts) {
    if (!item.is_string()) {
      *error = "install.layouts entries must be strings";
      return false;
    }
    const std::string layout = item.get<std::string>();
    if (layout != "ab" && layout != "recovery") {
      *error = "invalid install layout";
      return false;
    }
    if (Contains(manifest->layouts, layout)) {
      *error = "duplicate install layout";
      return false;
    }
    manifest->layouts.push_back(layout);
  }
  if (manifest->layouts.empty()) {
    *error = "install.layouts is empty";
    return false;
  }
  const auto window = install->find("window");
  if (window != install->end()) {
    if (!window->is_string() || !IsWindow(window->get<std::string>())) {
      *error = "invalid install.window";
      return false;
    }
  }
  long long reboot_delay = 0;
  if (!NonNegativeInteger(*install, "reboot_delay_seconds", false, &reboot_delay, error)) {
    return false;
  }

  const auto components = root.find("components");
  if (components == root.end() || !components->is_array()) {
    *error = "missing components array";
    return false;
  }
  for (const auto& entry : *components) {
    if (!entry.is_object()) {
      *error = "component must be an object";
      return false;
    }
    Component component;
    if (!RequireString(entry, "name", &component.name, error) ||
        !IsToken(component.name, 64, false)) {
      *error = "invalid component name";
      return false;
    }
    if (!RequireString(entry, "path", &component.path, error) ||
        !IsReleasePath(component.path)) {
      *error = "invalid component path";
      return false;
    }
    if (!RequireString(entry, "sha256", &component.sha256, error) ||
        !IsLowerHex(component.sha256, 64)) {
      *error = "component sha256 must be 64 lowercase hex digits";
      return false;
    }
    long long size = 0;
    if (!NonNegativeInteger(entry, "size", true, &size, error)) {
      return false;
    }
    if (size <= 0) {
      *error = "component size must be greater than 0";
      return false;
    }
    component.size = static_cast<std::uint64_t>(size);
    if (!RequireString(entry, "target", &component.target, error) ||
        (component.target != "boot" && component.target != "rootfs")) {
      *error = "component target must be boot or rootfs";
      return false;
    }
    for (const auto& existing : manifest->components) {
      if (existing.name == component.name) {
        *error = "duplicate component name";
        return false;
      }
    }
    manifest->components.push_back(std::move(component));
  }
  if (manifest->components.empty()) {
    *error = "components array is empty";
    return false;
  }
  return true;
}

bool Inspect(const std::string& text, Manifest* manifest, std::string* digest,
             std::string* error) {
  json root;
  if (!LoadJson(text, &root, error)) {
    return false;
  }
  Manifest parsed;
  if (!Validate(root, &parsed, error)) {
    return false;
  }
  std::string canonical;
  if (!CanonicalBytes(root, &canonical, error)) {
    return false;
  }
  const std::string release_id = Sha256Hex(canonical);
  if (release_id.size() != 64) {
    *error = "sha256 failed";
    return false;
  }
  if (manifest != nullptr) {
    *manifest = std::move(parsed);
  }
  if (digest != nullptr) {
    *digest = release_id;
  }
  return true;
}

Decision Reject(RejectReason reason, std::string message) {
  Decision decision;
  decision.reason = reason;
  decision.message = std::move(message);
  return decision;
}

bool HardwareOverlap(const std::vector<std::string>& manifest,
                     const std::vector<std::string>& device) {
  for (const auto& id : device) {
    if (Contains(manifest, id)) {
      return true;
    }
  }
  return false;
}
}  // namespace

bool ComputeReleaseId(const std::string& text, std::string* release_id_out,
                      std::string* error) {
  if (release_id_out == nullptr || error == nullptr) {
    return false;
  }
  try {
    return Inspect(text, nullptr, release_id_out, error);
  } catch (const std::exception& exception) {
    *error = exception.what();
    return false;
  }
}

bool ParseManifest(const std::string& text, Manifest* out, std::string* error) {
  if (out == nullptr || error == nullptr) {
    return false;
  }
  try {
    Manifest manifest;
    std::string release_id;
    if (!Inspect(text, &manifest, &release_id, error)) {
      return false;
    }
    if (manifest.release_id != release_id) {
      *error = "release_id does not match the canonical manifest";
      return false;
    }
    *out = std::move(manifest);
    return true;
  } catch (const std::exception& exception) {
    *error = exception.what();
    return false;
  }
}

Decision CheckApplicability(const Manifest& manifest, const DeviceContext& device) {
  if (manifest.schema_version != 1) {
    return Reject(RejectReason::kUnsupportedSchema,
                  "unsupported schema_version " + std::to_string(manifest.schema_version));
  }
  if (device.model.empty() || manifest.model != device.model) {
    return Reject(RejectReason::kModelMismatch,
                  "model mismatch: manifest=" + manifest.model + " device=" + device.model);
  }
  if (device.hardware_compat.empty() || manifest.hardware_compat.empty() ||
      !HardwareOverlap(manifest.hardware_compat, device.hardware_compat)) {
    return Reject(RejectReason::kHardwareMismatch, "no matching hardware_compat");
  }
  if (!device.layout.has_value() ||
      !Contains(manifest.layouts, *device.layout)) {
    return Reject(RejectReason::kLayoutUnsupported,
                  device.layout.has_value() ? "layout not supported: " + *device.layout
                                            : "device layout is missing");
  }
  if (manifest.security_version < device.security_version_floor) {
    return Reject(RejectReason::kRollback,
                  "security_version " + std::to_string(manifest.security_version) +
                      " is below the device floor " +
                      std::to_string(device.security_version_floor));
  }
  if (device.current_data_schema < manifest.min_data_schema_version ||
      (manifest.data_schema_version > 0 &&
       device.current_data_schema > manifest.data_schema_version)) {
    return Reject(RejectReason::kDataSchema,
                  "device data schema " + std::to_string(device.current_data_schema) +
                      " is outside [" + std::to_string(manifest.min_data_schema_version) +
                      ", " + std::to_string(manifest.data_schema_version) + "]");
  }
  if (device.version_code < manifest.min_version_code) {
    return Reject(RejectReason::kNeedsIntermediate,
                  "needs an intermediate version (min_version_code=" +
                      std::to_string(manifest.min_version_code) + ")");
  }
  if (manifest.version_code <= device.version_code) {
    return Reject(RejectReason::kNotNewer,
                  "manifest is not newer (version_code=" +
                      std::to_string(manifest.version_code) + ")");
  }
  if (Contains(device.blacklist, manifest.release_id)) {
    return Reject(RejectReason::kBlacklisted,
                  "release_id is blacklisted: " + manifest.release_id);
  }
  Decision decision;
  decision.accepted = true;
  return decision;
}

}  // namespace ota
