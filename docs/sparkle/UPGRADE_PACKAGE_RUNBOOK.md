# Snapmaker Orca — macOS Sparkle 升级包发布流程（归档）

> 归档日期：2026-12-08  
> 适用范围：**只做升级包 + 云端资源**（不依赖 `.app` 内是否已嵌入 `Sparkle.framework`）  
> Sparkle 版本：官方预编译 **2.10.1**  
> 首个实测版本：**2.6.6**（arm64）

---

## 1. 目标与边界

### 要产出什么
1. 已 Apple **Developer ID 签名 + 公证 + staple** 的升级 zip（内含 `Snapmaker Orca.app`）
2. EN / CN 两份可公网访问的 `appcast.xml`
3. zip 的 `length` + Sparkle EdDSA `sparkle:edSignature`

### 本流程不做
- 不把 `Sparkle.framework` 打进 `.app`（后续软升级客户端集成另开）
- 不做 delta / BinaryDelta
- 不把私钥提交进 git

### 两套签名（不要混）
| 类型 | 工具 | 作用对象 | 目的 |
|---|---|---|---|
| Apple 代码签名 + 公证 | `codesign` / `notarytool` / `stapler` | `.app` → zip | Gatekeeper 可安装运行 |
| Sparkle EdDSA | `bin/sign_update` | **zip 文件本身** | 证明更新包由官方发布 |

---

## 2. 云端地址约定（已验证可用）

桶：`snapmaker-public-resource`（`us-east-1`，需匿名可读）

| 区域 | 仓库文件 | 线上 URL |
|---|---|---|
| EN appcast | `docs/sparkle/en/appcast.xml` | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/en/appcast.xml` |
| CN appcast | `docs/sparkle/cn/appcast.xml` | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/cn/appcast.xml` |
| EN zip | （构建产物） | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/en/Snapmaker_Orca_<ver>_arm64.zip` |
| CN zip | （构建产物） | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/cn/Snapmaker_Orca_<ver>_arm64.zip` |

注意：
- `SUFeedURL` 必须指向 **appcast.xml**，不能直接指向 zip/dmg
- 本地文件名与线上一致，都叫 `appcast.xml`；用 `en/` / `cn/` 目录区分
- 曾用过的 `snapmaker-resource` 桶匿名访问 403，**不要再用**

---

## 3. 密钥材料

| 项 | 位置 / 值 |
|---|---|
| 公钥 `SUPublicEDKey` | `docs/sparkle/SUPublicEDKey.txt` → `taWwL7dB1fnzkdYO0dc9b/+BMn+X7CsEuul8dOakz9Q=` |
| 私钥 seed（机密） | `docs/sparkle/secrets/ed25519_private_seed.b64`（已 gitignore） |
| Keychain account | `snapmaker-orca` |
| Info.plist 片段（客户端集成用） | `docs/sparkle/Info.plist.sparkle.snippet.xml` |

导入私钥到本机 Keychain（发布机）：

```bash
/path/to/Sparkle-2.10.1/bin/generate_keys \
  --account snapmaker-orca \
  -f docs/sparkle/secrets/ed25519_private_seed.b64
```

打印公钥确认：

```bash
/path/to/Sparkle-2.10.1/bin/generate_keys --account snapmaker-orca -p
```

---

## 4. 版本号必须改对的地方

`Info.plist` **不读** `common_func.hpp`，读的是 CMake/`version.inc`。

| 文件 | 作用 |
|---|---|
| `version.inc` → `Snapmaker_VERSION` | **决定** `CFBundleShortVersionString` /（已补）`CFBundleVersion` |
| `src/common_func/common_func.hpp` | About / 日志等运行时宏，需与上面一致 |
| `src/CMakeLists.txt` | `MACOSX_BUNDLE_SHORT_VERSION_STRING` + `MACOSX_BUNDLE_BUNDLE_VERSION` |

改版本后必须：
1. 改 `version.inc`（以及必要时 `common_func.hpp`）
2. **重新 CMake configure**
3. 再编译；检查  
   `Snapmaker Orca.app/Contents/Info.plist` 里两个版本字段

Sparkle 比较：已安装 app 版本 vs appcast 的 `sparkle:version`。升级包内 `.app` 版本必须 **大于** 被升级机上的版本。

---

## 5. 标准发布步骤（可复用）

### Step A — 编译出正确版本的 `.app`
```bash
# 确认 version.inc / common_func.hpp
# reconfigure + build（按你们现有 mac 流程）
plutil -p "build/arm64/Snapmaker_Orca/Snapmaker Orca.app/Contents/Info.plist" \
  | rg 'CFBundle(ShortVersionString|Version)'
```

### Step B — 签名、公证、打 zip
脚本：`scripts/sign_and_package_sparkle_zip.sh`  
（复用 `sign_and_package.sh` 的证书/公证环境变量）

```bash
export CERTIFICATE_ID='Developer ID Application: Shenzhen Snapmaker Technologies Co., Ltd. (5NGD3B3V37)'
export NOTARY_APPLE_ID='...'
export NOTARY_TEAM_ID='5NGD3B3V37'
export NOTARY_PASSWORD='...'
# 或：export NOTARY_KEYCHAIN_PROFILE='...'

./scripts/sign_and_package_sparkle_zip.sh arm64 \
  "./build/arm64/Snapmaker_Orca/Snapmaker Orca.app"
```

产物：
- `build/arm64/sparkle_zip/Snapmaker_Orca_<ver>_arm64.zip`
- `build/arm64/sparkle_zip/upload_meta.txt`（含 `zip_bytes`）

### Step C — 上传 zip 到 EN/CN
上传同一 zip 到：
- `.../test/en/Snapmaker_Orca_<ver>_arm64.zip`
- `.../test/cn/Snapmaker_Orca_<ver>_arm64.zip`

确认匿名 `HTTP 200`，且 `Content-Length` 与本地 `stat -f%z` 一致。

若 EN/CN 字节完全相同 → **共用同一个 `edSignature`**。

### Step D — 生成 `edSignature`
```bash
/path/to/Sparkle-2.10.1/bin/sign_update \
  --account snapmaker-orca \
  -f docs/sparkle/secrets/ed25519_private_seed.b64 \
  build/arm64/sparkle_zip/Snapmaker_Orca_<ver>_arm64.zip
```

输出形如：
```text
sparkle:edSignature="...." length="...."
```

校验（可选）：
```bash
/path/to/Sparkle-2.10.1/bin/sign_update \
  --account snapmaker-orca \
  -f docs/sparkle/secrets/ed25519_private_seed.b64 \
  --verify path/to.zip 'SIGNATURE'
```

### Step E — 更新本地 appcast 并上传
编辑：
- `docs/sparkle/en/appcast.xml`
- `docs/sparkle/cn/appcast.xml`

必填 enclosure 字段：
- `url`
- `sparkle:version` / `sparkle:shortVersionString`
- `sparkle:minimumSystemVersion`（当前 `12.0`）
- `length`
- `sparkle:edSignature`

可选 item 字段：
- `<sparkle:criticalUpdate />`：强更（去掉 Skip；客户端会锁主窗口，Dismiss/关窗退出进程）
- 当前测试约定：EN feed 带 critical，CN feed 不带（普通升级）

上传覆盖云端 appcast 后核对：
```bash
curl -fsSL <EN_appcast_url> | diff -u docs/sparkle/en/appcast.xml -
curl -fsSL <CN_appcast_url> | diff -u docs/sparkle/cn/appcast.xml -
```

---

## 6. 2.6.6 实测归档（2026-12-08）

| 项 | 值 |
|---|---|
| 版本 | `2.6.6` |
| pubDate | `Tue, 02 Feb 2027 08:00:00 +0800` |
| 说明 | Fix known issues / 修复已知问题 |
| 架构 | arm64 |
| zip | `Snapmaker_Orca_2.6.6_arm64.zip` |
| zip bytes | `161408259` |
| SHA256 | `7953cbcce2c2a0ce745f99963a4a4676be5baebfb5eba5f6c44a46bb9a9e153b` |
| Apple 公证 | Accepted + stapled |
| edSignature | `AxPAu0aeaIEMskbIL3Fgoy6r33D692u9/Na92qhg1Gkr2QROOmHfEefaDaxkzpAT63xciBKoG9IzX2FVBgljCA==` |
| EN zip | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/en/Snapmaker_Orca_2.6.6_arm64.zip` |
| CN zip | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/cn/Snapmaker_Orca_2.6.6_arm64.zip` |
| EN appcast | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/en/appcast.xml` |
| CN appcast | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/cn/appcast.xml` |

云端核对结果（当日）：appcast 与本地一致；zip `200` 且 length 匹配。

---

## 7. 故障排查清单

| 现象 | 常见原因 |
|---|---|
| Info.plist 仍是旧版本 | 只改了 `common_func.hpp`，未改 `version.inc` / 未 reconfigure |
| S3 URL `403 AccessDenied` | 桶/对象未开匿名读，或用了错误桶 |
| S3/OSS `404` / `NoSuchKey` | 路径未上传或 feed URL 写错 |
| feed 用了 zip URL | `SUFeedURL` 必须是 appcast XML |
| edSignature 校验失败 | zip 被重新压缩/重传后字节变了，或签错文件 |
| Apple 公证失败 | 证书/账号不全，或 ad-hoc 签名 |

---

## 8. 相关脚本与文件索引

```text
scripts/sign_and_package_sparkle_zip.sh   # 签名+公证+出 zip
scripts/sign_and_package.sh               # 原 DMG 流程（参考）
docs/sparkle/en/appcast.xml
docs/sparkle/cn/appcast.xml
docs/sparkle/SUPublicEDKey.txt
docs/sparkle/Info.plist.sparkle.snippet.xml
docs/sparkle/secrets/                     # 私钥，勿提交
docs/sparkle/feed-urls.txt
```

## 9. 客户端集成（已落地，R1）

| 项 | 说明 |
|---|---|
| 官网预编译 | `deps/Sparkle/Sparkle.framework`（universal x86_64+arm64） |
| 官网 dSYM | `deps/Sparkle/Symbols/`（`Sparkle.framework.dSYM` 及 helper dSYM） |
| 嵌入 | CMake POST_BUILD → `Contents/Frameworks/Sparkle.framework` |
| Info.plist | 默认 EN `SUFeedURL` + `SUPublicEDKey` |
| 地区 | `get_country_code()==CN` → CN appcast，否则 EN（`SPUUpdaterDelegate`） |
| 入口 | 启动后台检查 + Help「Check for Update」 |
| mac 旧 HTTP 软件更新 | **已停用**（无兜底）；Win/Linux 暂保留 |
| 签名 | 打包脚本对 Sparkle 由内向外 Developer ID 重签（方案 A） |

代码：`src/slic3r/Utils/SparkleUpdater.{hpp,mm}`  
签名辅助：`scripts/macos_sign_framework_bundle.sh`
