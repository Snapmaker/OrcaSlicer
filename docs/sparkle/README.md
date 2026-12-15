# Snapmaker Orca — Sparkle 升级资源

**完整发布流程归档：** [`UPGRADE_PACKAGE_RUNBOOK.md`](./UPGRADE_PACKAGE_RUNBOOK.md)

当前状态（2026-12-08）：

- **2.6.6 arm64** 升级包云端资源已就绪
- **客户端已接官网 Sparkle 2.10.1**（R1：mac 只用 Sparkle，旧 HTTP 软件更新无兜底）
- 官网 framework + dSYM：`deps/Sparkle/`

## 云端映射

| 区域 | 仓库 | 线上 | 测试语义 |
|---|---|---|---|
| EN | `docs/sparkle/en/appcast.xml` | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/en/appcast.xml` | **强更**（`<sparkle:criticalUpdate />`） |
| CN | `docs/sparkle/cn/appcast.xml` | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/cn/appcast.xml` | **普通升级**（可 Skip / Remind） |
| EN zip | 构建产物 | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/en/Snapmaker_Orca_2.6.6_arm64.zip` | 与 CN 同包 |
| CN zip | 构建产物 | `https://snapmaker-public-resource.s3.us-east-1.amazonaws.com/test/cn/Snapmaker_Orca_2.6.6_arm64.zip` | 与 EN 同包 |

客户端：`country_code == CN` → CN feed，否则 → EN feed。强更时锁定主窗口；Dismiss/关窗则退出进程。

## 密钥与配置

| 项 | 路径 / 值 |
|---|---|
| `SUPublicEDKey` | `taWwL7dB1fnzkdYO0dc9b/+BMn+X7CsEuul8dOakz9Q=`（`SUPublicEDKey.txt`） |
| 私钥 | `docs/sparkle/secrets/`（**勿提交**） |
| Info.plist 片段 | `Info.plist.sparkle.snippet.xml` |
| 出包脚本 | `scripts/sign_and_package_sparkle_zip.sh` |

## 2.6.6 速查

- `length`：`161408259`
- `edSignature`：`AxPAu0aeaIEMskbIL3Fgoy6r33D692u9/Na92qhg1Gkr2QROOmHfEefaDaxkzpAT63xciBKoG9IzX2FVBgljCA==`
- `minimumSystemVersion`：`12.0`
- 无 delta

下次发版按 `UPGRADE_PACKAGE_RUNBOOK.md` 第 5 节逐步执行即可。
