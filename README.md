# taier

OpenWrt 上用的轻量三网测速工具：对信通院「全球网测」（GlobalSpeed）的电信、联通、移动节点做多流 HTTP 下行 / 上行测速。

- 纯 C 单文件，单线程 poll，无 TLS、无第三方依赖，musl 静态编译，70–130 KB
- 默认自动识别本机线路，只测自己的运营商，按全球网测官方推荐选节点（本市优先）
- 提供 aarch64 / x86_64 / armv7 / armv5 / mipsel / mips / riscv64 二进制，以及 opkg 用的 ipk 和 OpenWrt 25 起用的 apk
- 附带 LuCI 界面 luci-app-taier（服务 → 三网测速），以及原生 macOS App

```
$ taier
本机 203.0.113.10  江苏 南京 联通
节点                   运营商       延迟  下行 Mbps  上行 Mbps
南京                   联通       2.9 ms     362.25      48.61
```

![LuCI 界面](docs/luci.png)

## 安装

从 [Releases](../../releases) 下载对应架构的包，`opkg print-architecture` 或 `cat /etc/apk/arch` 可以看路由器架构。

OpenWrt 24.10 及更早版本用 opkg 安装 ipk：

```sh
opkg install /tmp/taier_*.ipk
opkg remove taier                  # 卸载
```

OpenWrt 25.12 起改用 apk。包没有签名，需要加 `--allow-untrusted`：

```sh
apk add --allow-untrusted /tmp/taier-*.apk
apk del taier                      # 卸载
```

两种包都装到 `/usr/bin/taier`。要网页界面再装 `luci-app-taier`（与架构无关，依赖 taier）：

```sh
opkg install /tmp/luci-app-taier_*_all.ipk                 # opkg
apk add --allow-untrusted /tmp/luci-app-taier-*.apk        # apk
```

装好后刷新 LuCI，在「服务 → 三网测速」里点开始即可，结果实时刷新。架构不在列表里，或者不是 OpenWrt 的系统，直接下载 `taier-<cpu>` 二进制，`chmod +x` 后运行即可（静态编译，无依赖）。

| 包架构 | 二进制 |
|---|---|
| aarch64_cortex-a53 / a72 / a76 / aarch64_generic | taier-aarch64 |
| x86_64 | taier-x86_64 |
| arm_cortex-a7_neon-vfpv4 | taier-armv7 |
| mipsel_24kc / mipsel_24kc_24kf / mipsel_74kc | taier-mipsel |
| mips_24kc | taier-mips |
| riscv64_generic | taier-riscv64 |
| —（ARMv5 等老设备） | taier-armv5 |

## 用法

```
taier                         # 只测本机运营商（自动选点）
taier -o ct,cu,cm             # 三网都测，本机运营商排第一
taier -r                      # 重新识别线路、刷新推荐节点缓存
taier -c default              # 固定测北京 / 上海 / 广州 × 三网
taier -c jiangsu -o cu        # 江苏全部城市的联通
taier -c jiangsu -a           # 江苏范围内各运营商挑最近的
taier -s 61.135.214.54:65499  # 直接测某个节点
taier -I pppoe-wan            # 多 WAN 时指定出口
taier -l                      # 列出内置节点
```

| 参数 | 说明 |
|---|---|
| `-c 城市` | 逗号分隔：`-l` 里的 id、省份前缀（`jiangsu`）、城市名（`nanjing`）、`all`、`default` |
| `-a` | 配合 `-c`，在这些城市里自动挑最近的节点 |
| `-o 运营商` | `ct` `cu` `cm` `edu` `cbn` `other` 或 `all`；默认只测本机运营商，识别失败或用 `-c` 时为 `ct,cu,cm` |
| `-r` | 重新识别线路、刷新缓存 |
| `-6` | 用 IPv6 节点测（官方推荐接口 ipv6=1，退路是内置的 89 个 v6 节点；只支持自动选点和 `-s`） |
| `-s IP:端口` | 直接测指定节点，IPv6 写成 `[地址]:端口` |
| `-n 流数` | 并发连接数，默认 8（1–32） |
| `-t 秒` / `-w 秒` | 每个方向计时秒数（默认 4）/ 不计入结果的预热秒数（默认 1） |
| `-d` / `-u` | 只测下行 / 只测上行 |
| `-I 网卡` | 绑定出口网卡 |
| `-l` | 列出内置节点 |
| `-S` | 多线程测完再用 1 条连接测一轮，单线程对照 |
| `-j` | 每行输出一个 JSON 事件（LuCI 界面用） |

## 工作方式

**选点**：向全球网测控制服务器查询本机出口的省市和运营商，再取该运营商的官方推荐节点列表（本市排第一）。整份列表并发 TCP 握手一遍，按推荐顺序取前 3 个能连上的，依次尝试（排队被拒或连不上就换下一个）。部分节点只在本运营商网内开放（如广东移动的 9443 端口节点），跨网测时会在这一步被筛掉。

拿不到推荐列表时，改用编进程序的节点表（253 个城市、603 个节点）：优先本省，按握手延迟就近选，并在输出里注明。

**缓存**：控制服务器对单个 IP 限频较严，短时间请求十来次就会被暂时拒绝（测速节点本身不受影响）。因此识别结果和推荐列表缓存在 `/tmp/taier.cache`，3 天内不再请求；首次运行只请求 2 次。识别失败后 30 分钟内不重试。

**测速**：先向节点申请排队名额（`/speed/dovalid`），再开多条 HTTP/1.1 连接下载 `/speed/File(1G).dl`、上传到 `/speed/doAnalsLoad.do`，结束后释放名额（Ctrl-C 也会先释放再退出）。

- 下行用 `recv(MSG_TRUNC)` 在内核里直接丢弃数据，不拷贝到用户态，弱 CPU 也能测满千兆以上。
- 上行按「已发送 − `SIOCOUTQ` 未确认字节」计数，是对端实际收到的量，不受发送缓冲影响；结束时用 `SO_LINGER 0` 直接 RST，避免残留缓冲继续占用上行、干扰下一个节点。
- 延迟取 5 次 TCP 握手的中位数。

## LuCI 界面

`luci-app-taier/` 是一个 JS 视图加 rpcd 插件：`luci.taier` 的 `start` 在后台跑 `taier -j`，输出写进 `/tmp/taier-luci.log`；页面每秒调用 `status` 增量读取事件并刷新表格，`stop` 发 SIGINT（taier 会先释放排队名额再退出）。界面选项存在浏览器 localStorage 里。

## macOS App

`macos/` 是 SwiftUI 写的原生界面（macOS 14+，arm64 / x86_64 通用），内置同一份 taier.c 编译的引擎，读 `-j` 事件驱动界面：毛玻璃窗口跟随系统浅色 / 深色，弧形仪表实时显示读数，读数卡片里的曲线显示测速过程的稳定性，支持 IPv4 / IPv6。

```sh
sh macos/build.sh        # 生成 macos/build/Taier.app（需要 Xcode 命令行工具）
```

App 只做了 ad-hoc 签名，从网上下载后第一次打开需要在「系统设置 → 隐私与安全性」里允许，或执行 `xattr -cr Taier.app`。

## 构建

需要 [zig](https://ziglang.org/)（用作交叉编译器）：

```sh
sh build.sh       # 编译全部架构到 dist/
sh mkipk.sh       # 打 ipk 到 ipk/；也可只打指定架构：sh mkipk.sh aarch64_cortex-a53
APK=/path/to/apk sh mkapk.sh   # 打 apk 到 apk/，需要 Linux 上的 apk-tools v3（如 Alpine 的 apk.static），非 root 需要 fakeroot
```

更新内置节点表：用 [Lowendaff/bench_data](https://github.com/Lowendaff/bench_data) 最新的 `servers/taier.json` 替换本目录的 `taier.json`，运行 `python3 gen_nodes.py taier.json` 生成 `nodes.h` 后重新构建。

程序刻意不使用 malloc（不用 stdio 读文件、`scanf`、`getaddrinfo`，自带极简 DNS 解析），否则在 armv5 上会因缺少原子操作而无法链接。

## 致谢与声明

- 协议和测速方法参考 [Lowendaff/lowendaff_bench](https://github.com/Lowendaff/lowendaff_bench)（`network.taier`）和 [MiaM1ku/taierspeedtest](https://github.com/MiaM1ku/taierspeedtest)。
- 内置节点表 `taier.json`、`taier-ipv6.json` 来自 [Lowendaff/bench_data](https://github.com/Lowendaff/bench_data)（MIT，见 [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES)）。

本项目是基于公开逆向成果的非官方工具，与中国信息通信研究院及全球网测无关。官方协议变更后可能失效。请勿高频或批量调用，以免给测速节点和控制服务器造成负担。

## 许可证

[MIT](LICENSE)
