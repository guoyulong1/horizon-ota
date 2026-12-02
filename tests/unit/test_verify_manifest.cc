// Copyright 2026 GuoYuLong. All rights reserved.
// Author: GuoYuLong
//
// verify/manifest：发布清单解析、release_id 规范化，以及适用性判断。

#include "manifest.h"

#include <optional>
#include <string>

#include <gtest/gtest.h>

namespace ota {
namespace {

constexpr char kPlaceholder[] =
    "0000000000000000000000000000000000000000000000000000000000000000";
constexpr char kGolden[] =
    "674a9169d75343093270742e007b75b609f45a4b456f537a081e55b016f0bc69";
constexpr char kNoteGolden[] =
    "a119ec387ba688ff38449e80252496d05b57233da77dec641c4b1b7b125ab414";
constexpr char kSha256[] =
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

std::string TemplateJson() {
  return std::string(R"({
  "version_code": 20260301,
  "schema_version": 1,
  "release_id": ")") + kPlaceholder + R"(",
  "security_version": 5,
  "version": "2.3.1",
  "model": "X3-ABC",
  "hardware_compat": ["x3m30x-v2", "x3m30x"],
  "min_version_code": 100,
  "created_at": "2026-11-26T00:00:00Z",
  "install": {"layouts": ["recovery", "ab"], "mode": "reboot-required"},
  "components": [
    {"target": "rootfs", "size": 1024, "sha256": ")" +
         std::string(kSha256) + R"(", "path": "files/rootfs.squashfs",
     "name": "rootfs"}
  ]
})";
}

std::string NoteJson() {
  return std::string(R"({
  "schema_version": 1,
  "release_id": ")") + kPlaceholder + R"(",
  "version": "2.3.1",
  "version_code": 20260301,
  "security_version": 5,
  "model": "X3-ABC",
  "note": "a\"b\n版本",
  "hardware_compat": ["x3m30x", "x3m30x-v2"],
  "min_version_code": 100,
  "created_at": "2026-11-26T00:00:00Z",
  "install": {"mode": "reboot-required", "layouts": ["ab", "recovery"]},
  "components": [
    {"name": "rootfs", "path": "files/rootfs.squashfs",
     "sha256": ")" + std::string(kSha256) + R"(",
     "size": 1024, "target": "rootfs"}
  ]
})";
}

std::string ReleaseIdOf(const std::string& text) {
  std::string id;
  std::string error;
  EXPECT_TRUE(ComputeReleaseId(text, &id, &error)) << error;
  return id;
}

std::string Sign(const std::string& text) {
  const std::string id = ReleaseIdOf(text);
  std::string signed_text = text;
  const auto pos = signed_text.find(kPlaceholder);
  EXPECT_NE(pos, std::string::npos);
  if (pos != std::string::npos) {
    signed_text.replace(pos, 64, id);
  }
  return signed_text;
}

Manifest BaseManifest() {
  Manifest manifest;
  manifest.schema_version = 1;
  manifest.release_id = kGolden;
  manifest.version = "2.3.1";
  manifest.version_code = 20260301;
  manifest.security_version = 5;
  manifest.model = "X3-ABC";
  manifest.hardware_compat = {"x3m30x", "x3m30x-v2"};
  manifest.min_version_code = 100;
  manifest.created_at = "2026-11-26T00:00:00Z";
  manifest.install_mode = "reboot-required";
  manifest.layouts = {"ab", "recovery"};
  Component component;
  component.name = "rootfs";
  component.path = "files/rootfs.squashfs";
  component.sha256 = kSha256;
  component.size = 1024;
  component.target = "rootfs";
  manifest.components.push_back(component);
  return manifest;
}

DeviceContext BaseDevice() {
  DeviceContext device;
  device.model = "X3-ABC";
  device.version_code = 500;
  device.security_version_floor = 3;
  device.current_data_schema = 0;
  device.hardware_compat = {"x3m30x"};
  device.layout = "ab";
  return device;
}

void ExpectRejected(const Manifest& manifest, const DeviceContext& device,
                    RejectReason reason) {
  const Decision decision = CheckApplicability(manifest, device);
  EXPECT_FALSE(decision.accepted);
  EXPECT_EQ(decision.reason, reason);
  EXPECT_FALSE(decision.message.empty());
}

TEST(ComputeReleaseId, MatchesCanonicalDigest) {
  EXPECT_EQ(ReleaseIdOf(TemplateJson()), kGolden);
}

TEST(ComputeReleaseId, IgnoresReleaseIdCreatedAtAndKeyOrder) {
  std::string changed = TemplateJson();
  const auto date = changed.find("2026-11-26T00:00:00Z");
  ASSERT_NE(date, std::string::npos);
  changed.replace(date, std::string("2026-11-26T00:00:00Z").size(),
                  "2024-02-29T12:34:56Z");
  const auto id = changed.find(kPlaceholder);
  ASSERT_NE(id, std::string::npos);
  changed.replace(id, 64, std::string(64, 'a'));
  EXPECT_EQ(ReleaseIdOf(changed), kGolden);
}

TEST(ComputeReleaseId, TreatsExplicitDefaultDataSchemaAsAbsent) {
  std::string text = TemplateJson();
  const auto pos = text.find("\"created_at\"");
  ASSERT_NE(pos, std::string::npos);
  text.insert(pos, "\"data_schema_version\": 0,\n  ");
  EXPECT_EQ(ReleaseIdOf(text), kGolden);
}

TEST(ComputeReleaseId, EscapesStringsAndSortsNewFields) {
  EXPECT_EQ(ReleaseIdOf(NoteJson()), kNoteGolden);
}

TEST(ComputeReleaseId, ComponentOrderDoesNotChangeIdentity) {
  const std::string kernel =
      std::string(R"({"name":"kernel","path":"files/Image","sha256":")") + kSha256 +
      R"(","size":8,"target":"boot"})";
  const std::string rootfs =
      std::string(R"({"name":"rootfs","path":"files/rootfs.squashfs","sha256":")") +
      kSha256 + R"(","size":9,"target":"rootfs"})";
  auto make = [&](const std::string& first, const std::string& second) {
    return std::string(R"({
      "schema_version": 1,
      "release_id": ")") + kPlaceholder + R"(",
      "version": "1.0.0",
      "version_code": 2,
      "security_version": 1,
      "model": "X3-ABC",
      "hardware_compat": ["x3m30x"],
      "created_at": "2026-01-01T00:00:00Z",
      "install": {"mode": "immediate", "layouts": ["ab"]},
      "components": [)" + first + "," + second + R"(]
    })";
  };
  EXPECT_EQ(ReleaseIdOf(make(kernel, rootfs)), ReleaseIdOf(make(rootfs, kernel)));
}

TEST(ParseManifest, ParsesSignedManifest) {
  const std::string text = Sign(TemplateJson());
  Manifest manifest;
  std::string error;
  ASSERT_TRUE(ParseManifest(text, &manifest, &error)) << error;
  EXPECT_EQ(manifest.release_id, kGolden);
  EXPECT_EQ(manifest.version, "2.3.1");
  EXPECT_EQ(manifest.version_code, 20260301);
  EXPECT_EQ(manifest.security_version, 5);
  EXPECT_EQ(manifest.model, "X3-ABC");
  ASSERT_EQ(manifest.hardware_compat.size(), 2U);
  EXPECT_EQ(manifest.hardware_compat[0], "x3m30x-v2");
  EXPECT_EQ(manifest.min_version_code, 100);
  EXPECT_EQ(manifest.min_data_schema_version, 0);
  EXPECT_EQ(manifest.data_schema_version, 0);
  EXPECT_EQ(manifest.install_mode, "reboot-required");
  ASSERT_EQ(manifest.layouts.size(), 2U);
  EXPECT_EQ(manifest.layouts[0], "recovery");
  ASSERT_EQ(manifest.components.size(), 1U);
  EXPECT_EQ(manifest.components[0].name, "rootfs");
  EXPECT_EQ(manifest.components[0].path, "files/rootfs.squashfs");
  EXPECT_EQ(manifest.components[0].sha256, kSha256);
  EXPECT_EQ(manifest.components[0].size, 1024U);
  EXPECT_EQ(manifest.components[0].target, "rootfs");
}

TEST(ParseManifest, AcceptsOneNonStandardComponentAndVersionZero) {
  const std::string text = Sign(R"({
    "schema_version": 1,
    "release_id": "0000000000000000000000000000000000000000000000000000000000000000",
    "version": "0.0.0",
    "version_code": 1,
    "security_version": 0,
    "model": "demo-board",
    "hardware_compat": ["example,demo-board"],
    "created_at": "2024-02-29T00:00:00Z",
    "install": {"mode": "download-only", "layouts": ["recovery"], "window": "02:00-05:00"},
    "components": [
      {"name": "app", "path": "files/app.img",
       "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
       "size": 3, "target": "boot"}
    ]
  })");
  Manifest manifest;
  std::string error;
  ASSERT_TRUE(ParseManifest(text, &manifest, &error)) << error;
  EXPECT_EQ(manifest.version, "0.0.0");
  EXPECT_EQ(manifest.components[0].name, "app");
  EXPECT_EQ(manifest.install_mode, "download-only");
}

TEST(ParseManifest, RejectsReleaseIdMismatch) {
  std::string text = TemplateJson();
  const auto pos = text.find(kPlaceholder);
  ASSERT_NE(pos, std::string::npos);
  text.replace(pos, 64, std::string(64, 'a'));
  Manifest manifest;
  std::string error;
  EXPECT_FALSE(ParseManifest(text, &manifest, &error));
  EXPECT_FALSE(error.empty());
}

TEST(ParseManifest, RejectsMalformedDocuments) {
  Manifest manifest;
  std::string error;
  EXPECT_FALSE(ParseManifest("not json", &manifest, &error));
  EXPECT_FALSE(ParseManifest(std::string(64 * 1024 + 1, ' '), &manifest, &error));
  EXPECT_FALSE(ParseManifest(TemplateJson(), nullptr, &error));
  EXPECT_FALSE(ParseManifest(TemplateJson(), &manifest, nullptr));

  const std::string cases[] = {
      R"({"schema_version":1,"schema_version":1})",
      R"({"schema_version":1,"window":null})",
      R"({"schema_version":1.5})",
      R"({"schema_version":2})",
      R"({"schema_version":1,"version":"01.2.3"})",
      R"({"schema_version":1,"created_at":"2023-02-29T00:00:00Z"})",
      R"({"schema_version":1,"model":"bad model"})",
      R"({"schema_version":1,"hardware_compat":["bad id"]})",
      R"({"schema_version":1,"components":[]})",
      R"({"schema_version":1,"install":{"window":"25:00-01:00"}})",
      R"({"schema_version":1,"install":{"reboot_delay_seconds":-1}})",
  };
  for (const auto& text : cases) {
    EXPECT_FALSE(ParseManifest(text, &manifest, &error)) << text;
    EXPECT_FALSE(error.empty()) << text;
  }
}

TEST(ParseManifest, RejectsBadComponentShape) {
  auto wrap = [](const std::string& component) {
    return std::string(R"({
      "schema_version": 1,
      "release_id": "0000000000000000000000000000000000000000000000000000000000000000",
      "version": "1.2.3",
      "version_code": 2,
      "security_version": 1,
      "model": "X3-ABC",
      "hardware_compat": ["x3m30x"],
      "created_at": "2026-11-26T00:00:00Z",
      "install": {"mode": "reboot-required", "layouts": ["ab"]},
      "components": [)") + component + "]}";
  };
  Manifest manifest;
  std::string error;
  const std::string cases[] = {
      wrap(R"({"name":"rootfs","path":"images/rootfs.img","sha256":")" +
           std::string(kSha256) + R"(","size":1,"target":"rootfs"})"),
      wrap(R"({"name":"rootfs","path":"files/..","sha256":")" + std::string(kSha256) +
           R"(","size":1,"target":"rootfs"})"),
      wrap(R"({"name":"rootfs","path":"files/rootfs.squashfs","sha256":")" +
           std::string(kSha256) + R"(","size":0,"target":"rootfs"})"),
      wrap(R"({"name":"rootfs","path":"files/rootfs.squashfs","sha256":"ABCDEF","size":1,"target":"app"})"),
      wrap(R"({"name":"rootfs","path":"files/rootfs.squashfs","sha256":")" +
           std::string(kSha256) +
           R"(","size":1,"target":"rootfs"},{"name":"rootfs","path":"files/other.img","sha256":")" +
           std::string(kSha256) + R"(","size":1,"target":"boot"})"),
  };
  for (const auto& text : cases) {
    EXPECT_FALSE(ParseManifest(text, &manifest, &error)) << text;
  }
}

TEST(ParseManifest, RejectsInvertedDataSchema) {
  std::string text = TemplateJson();
  const auto pos = text.find("\"created_at\"");
  ASSERT_NE(pos, std::string::npos);
  text.insert(pos,
              "\"min_data_schema_version\": 5,\n  \"data_schema_version\": 4,\n  ");
  Manifest manifest;
  std::string error;
  EXPECT_FALSE(ParseManifest(text, &manifest, &error));
  EXPECT_FALSE(ComputeReleaseId(text, &manifest.release_id, &error));
}

TEST(CheckApplicability, AcceptsApplicableRelease) {
  const Decision decision = CheckApplicability(BaseManifest(), BaseDevice());
  EXPECT_TRUE(decision.accepted);
  EXPECT_EQ(decision.reason, RejectReason::kNone);
}

TEST(CheckApplicability, RejectsUnsupportedSchema) {
  Manifest manifest = BaseManifest();
  manifest.schema_version = 2;
  ExpectRejected(manifest, BaseDevice(), RejectReason::kUnsupportedSchema);
}

TEST(CheckApplicability, RejectsModelMismatchAndEmptyModel) {
  DeviceContext device = BaseDevice();
  device.model = "X3-OTHER";
  ExpectRejected(BaseManifest(), device, RejectReason::kModelMismatch);
  device.model.clear();
  ExpectRejected(BaseManifest(), device, RejectReason::kModelMismatch);
}

TEST(CheckApplicability, RejectsHardwareMismatchAndEmptyLists) {
  Manifest manifest = BaseManifest();
  manifest.hardware_compat = {"x3m99x"};
  ExpectRejected(manifest, BaseDevice(), RejectReason::kHardwareMismatch);

  manifest.hardware_compat.clear();
  ExpectRejected(manifest, BaseDevice(), RejectReason::kHardwareMismatch);

  DeviceContext device = BaseDevice();
  device.hardware_compat.clear();
  ExpectRejected(BaseManifest(), device, RejectReason::kHardwareMismatch);
}

TEST(CheckApplicability, AcceptsWhenAnyDeviceHardwareIdMatches) {
  Manifest manifest = BaseManifest();
  manifest.hardware_compat = {"x3m99x", "x3m30x"};
  DeviceContext device = BaseDevice();
  device.hardware_compat = {"x3m77x", "x3m30x"};
  const Decision decision = CheckApplicability(manifest, device);
  EXPECT_TRUE(decision.accepted);
}

TEST(CheckApplicability, RejectsUnsupportedOrMissingLayout) {
  Manifest manifest = BaseManifest();
  manifest.layouts = {"recovery"};
  ExpectRejected(manifest, BaseDevice(), RejectReason::kLayoutUnsupported);

  DeviceContext device = BaseDevice();
  device.layout = std::nullopt;
  ExpectRejected(BaseManifest(), device, RejectReason::kLayoutUnsupported);
}

TEST(CheckApplicability, RejectsSecurityRollbackAndAcceptsFloor) {
  Manifest manifest = BaseManifest();
  manifest.security_version = 2;
  ExpectRejected(manifest, BaseDevice(), RejectReason::kRollback);

  manifest.security_version = 3;
  EXPECT_TRUE(CheckApplicability(manifest, BaseDevice()).accepted);
}

TEST(CheckApplicability, ChecksDataSchemaInterval) {
  Manifest manifest = BaseManifest();
  manifest.min_data_schema_version = 2;
  manifest.data_schema_version = 4;
  DeviceContext device = BaseDevice();
  device.current_data_schema = 5;
  ExpectRejected(manifest, device, RejectReason::kDataSchema);

  device.current_data_schema = 1;
  ExpectRejected(manifest, device, RejectReason::kDataSchema);

  device.current_data_schema = 4;
  EXPECT_TRUE(CheckApplicability(manifest, device).accepted);

  manifest.data_schema_version = 0;
  device.current_data_schema = 9;
  EXPECT_TRUE(CheckApplicability(manifest, device).accepted);
}

TEST(CheckApplicability, RejectsWhenIntermediateVersionNeeded) {
  Manifest manifest = BaseManifest();
  manifest.min_version_code = 600;
  ExpectRejected(manifest, BaseDevice(), RejectReason::kNeedsIntermediate);
}

TEST(CheckApplicability, RejectsReleaseThatIsNotNewer) {
  DeviceContext device = BaseDevice();
  device.version_code = 20260301;
  ExpectRejected(BaseManifest(), device, RejectReason::kNotNewer);
  device.version_code = 20260401;
  ExpectRejected(BaseManifest(), device, RejectReason::kNotNewer);
}

TEST(CheckApplicability, RejectsBlacklistedRelease) {
  DeviceContext device = BaseDevice();
  device.blacklist = {"other", kGolden};
  ExpectRejected(BaseManifest(), device, RejectReason::kBlacklisted);

  device.blacklist = {"other"};
  EXPECT_TRUE(CheckApplicability(BaseManifest(), device).accepted);
}

}  // namespace
}  // namespace ota
