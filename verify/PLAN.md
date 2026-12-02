# verify

> 2026-11 的 M2 代理计划已按 `docs/adr/0001` 迁出。旧正文在 git 历史里，不再作为现行计划。
> 现行契约：`docs/adr/0001`、`docs/OTA.md` 2.1 / 2.3 / 3.5、本文件。

纯函数库：Ed25519 验签、发布清单解析、适用性判断。无网络、无下载、无状态机，不依赖 fsd API。

## 程序

- `VerifyEd25519`：对清单原始字节验签。摘要参数为空，一次喂完。签名必须是 64 字节。
- `ota-verify check` 只做这件事。退出码 0 只表示签名有效。公钥由调用者传入，不是设备信任锚。
- `ota-verify --self-test` 在进程内生成密钥并签名，不链接 `pack`。
- 解析和适用性只走库。`agent` 在验签通过之后调用。
- 验签 API 仍是一把公钥。多公钥是「任意一把」还是 M-of-N，等轮换时再定。

## 解析

`ParseManifest` 拒绝：原文超过 64 KiB、重复键、JSON `null`、浮点数、非 ASCII 对象键、`schema_version` 不是 1。

- `release_id` 恰好 64 位小写十六进制，且等于下面的规范化 SHA-256。
- `sha256` 恰好 64 位小写十六进制。`size` 大于 0。是否超过分区容量由 `agent` 判断，库不做。
- `version` 为 `主.次.修订`，每段无前导零，单独的 `0` 可以。`created_at` 为真实的 `YYYY-MM-DDThh:mm:ssZ`（无闰秒）。
- `model` 匹配 `[A-Za-z0-9._+-]{1,64}`。hardware id 匹配 `[A-Za-z0-9._+,-]{1,64}`。`hardware_compat` 必填、非空、无重复。
- `install` 必填。`mode` 只允许 `download-only`、`reboot-required`、`immediate`。`layouts` 只允许 `ab` 和 `recovery`，至少一项、无重复。`window` 若出现，形式为 `HH:MM-HH:MM`，否则省略。`reboot_delay_seconds` 若出现，必须 ≥ 0。
- `version_code`、`security_version`、`min_version_code`、`min_data_schema_version` 均 ≥ 0。`data_schema_version` 大于 0 时必须 ≥ `min_data_schema_version`；缺省或 0 表示不设上限。
- 不认识的附加字段不参与适用性判断，但进入 `release_id`。

## release_id

规范化描述去掉顶层 `release_id` 和 `created_at`，其余字段全部纳入。`min_version_code` 与 `min_data_schema_version` 缺省按 0 写入；`data_schema_version` 缺省或为 0 时省略。

对象键递归按 ASCII 字节序排列。`hardware_compat` 和 `layouts` 按字节序排序。`components` 按 `name` 排序。其余数组保持文件中的顺序。整数为十进制、无前导零、无指数。字符串为 UTF-8，只转义引号、反斜杠和 `U+0000`–`U+001F`（`\u00xx`）。输出无空白。`ComputeReleaseId` 与 `ParseManifest` 使用同一实现。`pack` 另行实现，不链接本库。

签名覆盖清单文件的原始字节。`release_id` 只标识规范化内容。

## 组件与路径

数组非空。`name` 不重复，匹配 `[A-Za-z0-9._+-]{1,64}`。`target` 只允许 `boot` 和 `rootfs`。`path` 为 `files/` 加一段 `[A-Za-z0-9._+-]{1,128}`，段不能是 `.` 或 `..`。

不要求 `kernel` / `dtb` / `rootfs` 齐全，不拒绝其他名字，不检查名字与 `target` 的对应。哪种升级方式要哪些包尚未确定，确定后再写成拒绝表。

设备下载地址由 `agent` 拼：`{base_url}/releases/{model}/{version}/{release_id}/{path}`。型号、版本和 `release_id` 取已验签清单里的值。

## 适用性

`CheckApplicability` 在 `schema_version` 不是 1 时拒绝，然后按 `docs/OTA.md` 3.5：

1. 型号一致。设备型号为空即拒绝。
2. 硬件列表有交集。任一侧为空即拒绝。
3. `layouts` 包含本机布局。未提供布局即拒绝。
4. `security_version` ≥ 下限。相等可以通过。
5. 本机 `current_data_schema` 落在 `[min_data_schema_version, data_schema_version]`。上限为 0 时不设上限。
6. 设备 `version_code` ≥ `min_version_code`。
7. 清单 `version_code` 大于设备 `version_code`。
8. `release_id` 不在调用方传入的拉黑列表里。

拉黑列表的落盘、data 分区里的真实格式号、防回滚下限的提高，都是 `agent` 的事。库不写状态。下限只用来比较，不在适用性通过后提高。

## 尚未跟随的调用方

`pack` 仍把 `release_id` 写成组件哈希的前 12 位，并把 `release_id` 编进 `path`，还会写出 `"window": null`。`agent` 仍把 `path` 直接接在 `base_url` 后面，并在适用性通过后抬高 `security_version_floor`。这些清单过不了现在的 `ParseManifest`。跟随改动不在本库这一轮里。
