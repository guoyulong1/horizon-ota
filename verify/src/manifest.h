// 发布清单模型、解析与适用性判断（纯函数，便于单元测试）。
#ifndef OTA_VERIFY_MANIFEST_H_
#define OTA_VERIFY_MANIFEST_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ota {

struct Component {
  std::string name;
  std::string path;
  std::string sha256;
  std::uint64_t size = 0;
  std::string target;
};

struct Manifest {
  int schema_version = 0;
  std::string release_id;
  std::string version;
  long long version_code = 0;
  long long security_version = 0;
  std::string model;
  std::vector<std::string> hardware_compat;
  long long min_version_code = 0;
  long long min_data_schema_version = 0;
  // 0 表示不设上限（字段缺省或显式 0）。
  long long data_schema_version = 0;
  std::string created_at;
  std::string install_mode;
  std::vector<std::string> layouts;
  std::vector<Component> components;
};

struct DeviceContext {
  std::string model;
  long long version_code = 0;
  long long security_version_floor = 0;
  // 本机当前 data 格式。缺省 0。
  long long current_data_schema = 0;
  std::vector<std::string> hardware_compat;
  std::vector<std::string> blacklist;
  std::optional<std::string> layout;
};

enum class RejectReason {
  kNone,
  kUnsupportedSchema,
  kModelMismatch,
  kHardwareMismatch,
  kLayoutUnsupported,
  kRollback,
  kDataSchema,
  kNeedsIntermediate,
  kNotNewer,
  kBlacklisted,
};

struct Decision {
  bool accepted = false;
  RejectReason reason = RejectReason::kNone;
  std::string message;
};

// 做与 ParseManifest 相同的结构校验，并返回规范化描述的 SHA-256
// （64 位小写十六进制）。不比对清单里已经写下的 release_id。
bool ComputeReleaseId(const std::string& text, std::string* release_id_out,
                      std::string* error);

// 解析发布清单 JSON。release_id 必须等于 ComputeReleaseId 的结果。
bool ParseManifest(const std::string& text, Manifest* out, std::string* error);

// 按 docs/OTA.md 3.5 的顺序判断适用性。设备型号、硬件列表或布局缺失即拒绝。
Decision CheckApplicability(const Manifest& manifest, const DeviceContext& device);

}  // namespace ota

#endif  // OTA_VERIFY_MANIFEST_H_
