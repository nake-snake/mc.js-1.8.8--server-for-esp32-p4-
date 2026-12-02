#ESP32-P4 MC 服务器

一个运行在 ESP32-P4 上的极简 Minecraft 服务器固件。以 bareiron 为内核，通过 ESP-IDF（PlatformIO）编译烧录，内置时间系统与多人联机支持，并借助跨网 P2P 通道实现无公网 IP 的异地联机。

项目概述

本项目将 Minecraft 服务器下沉到 ESP32-P4 微控制器上运行。受限于 MCU 的 RAM 与算力，服务器不追求与原版完全兼容，而是在内存占用、实时响应、多人并发之间取得平衡。适用于局域网小规模联机、嵌入式网络实验，以及“把服务器揣进口袋”的极客玩法。

当前目标 Minecraft 协议版本为 772（对应 1.21.8 附近），建议使用原版客户端连接。

#开发环境与烧录

为什么是 ESP-IDF 而非 Arduino

bareiron 针对 ESP 系列设备的官方编译路径是 PlatformIO + ESP-IDF 框架，不是 Arduino。Arduino 框架在内存管理和底层网络套接字控制上开销较大，不适合同时承载 MC 协议解析和多人联机。ESP32-P4 目前可由第三方 PlatformIO 平台 pioarduino/platform-espressif32 支持，同时在 ESP-IDF 和 Arduino 框架下编译；但 MC 服务器项目应选择 ESP-IDF。

#platformio.ini 关键配置

```ini
[env:esp32-p4]
platform = https://github.com/pioarduino/platform-espressif32/releases/download/stable/platform-espressif32.zip
board = esp32-p4
framework = espidf
```

将 bareiron 源码克隆到 PlatformIO 项目目录之上，按 bareiron 的编译说明执行构建。烧录时根据开发板实际型号选择 esp32-p4-evboard 或通用 esp32-p4。

必要的前置步骤：注册表数据提取

bareiron 在编译前需要从原版 Minecraft 服务器中提取注册表数据（registries） 。在 Linux 下可直接运行项目自带的 extract_registries.sh；其他平台需要手动创建 notchian 目录、放入 Minecraft 服务端 JAR，按 bareiron 文档导出注册表后再运行 build_registries.js。缺少这一步，服务器无法正常解析物品、方块等基础数据。

#核心功能

#多人联机

多人联机的实现要点不在“同时维护多个 socket”，而在于 FreeRTOS 任务模型下的非阻塞网络循环。bareiron 在 ESP32 上以异步方式处理数据包分帧、区块推送和 keepalive，单台设备可承载的并发玩家数取决于堆内存余量和 MAX_PLAYERS 配置。

在参考实现 macerun（ESP32-S3）中，设计目标为最多 4 名并发玩家，使用 raw lwIP TCP socket 直接管理连接，不经过标准服务器包装层。ESP32-P4 的内存条件优于 S3，实际可承载人数可在 bareiron 的配置中上调，但需同步关注堆碎片和 tick 延迟。多人场景下建议：

· 将 MAX_PLAYERS 保持在 8–100（100人不推荐） 人量级进行起步验证；
· 适当增大 VISITED_HISTORY 以缓解重复区块生成造成的卡顿，该值每提升到 64 仅增加约 240 字节/玩家；
· 关闭或精简不必要的后台任务，把 CPU 时间留给网络协议处理。

时间系统

MC 服务器的“时间系统”包含两个层面，需要分开处理。

第一层：游戏内时间（世界刻 / 昼夜）
bareiron 的起始游戏时间和 MOTD 等参数位于 src/globals.c 中，编译时写入。游戏内时间由服务器 tick 驱动，与真实时钟解耦，修改后需重新编译烧录。

第二层：系统真实时间（NTP 同步 + RTC 保持）
ESP32-P4 通过 SNTP 从网络获取真实时间，写入系统时钟。ESP-IDF 的典型用法是 esp_netif_sntp_sync_wait 等待同步完成，或使用平滑同步模式 SNTP_SYNC_MODE_SMOOTH 避免时间跳变对日志和会话记录造成干扰。同步后的时间由 RTC 定时器在睡眠和复位期间持续保持（上电复位除外），适合在断电重启后仍需要合理时间戳的场景。

在服务器代码中集成时，建议将 SNTP 初始化放在 Wi-Fi 连接成功之后，异步同步、非阻塞主循环，避免同步超时拖慢 MC 服务器的启动与响应。

跨网联机（无公网 IP 方案）

家庭宽带通常没有公网 IPv4，MC 客户端无法直接“输入 ESP32 的 IP 就连接”。本项目采用的跨网思路是 P2P 打洞 + 中继回退，让异地玩家在不开放路由器端口的前提下接入服务器。

Connectivitizer 是与本项目契合度较高的方案：ESP32 侧作为一个被暴露的服务，App/客户端侧通过设备名寻址，底层优先 UDP 打洞建立 P2P 直连；当网络环境不允许直连时，自动回退到中继转发。打洞在 IPv6 环境下成功率更高，手机移动数据（IPv4 CGNAT）也能借助 IPv6 直连设备。ESP-IDF 中可直接通过 idf.py add-dependency "huelake/connectivitizer" 引入，使用 cz.h 头文件和 esp_http_server 风格的暴露接口。

Husarnet 是另一个可选的 P2P VPN 方案：它将 ESP32 拉入一个虚拟 IPv6 网络，节点之间零配置组网，P2P 直连失败时才走 Husarnet 中继，加密和鉴权内建。对 MC 这种 TCP 长连接场景，Husarnet 的虚拟网卡模式对上层 socket 代码几乎透明，改动量更小；Connectivitizer 则更偏向“暴露单个服务端口”的轻量集成。两者可根据实际网络环境二选一，不必同时引入。

注：用户提到的“wet”应为跨网联机工具的口语化称呼；在 ESP32-P4 MC 服务器的技术选型中，Connectivitizer 和 Husarnet 是当前可落地的两条 P2P 路径。

#配置入口

大多数面向用户的配置集中在 include/globals.h，包括 Wi-Fi 凭据、服务器基础参数等。其他需要编译期修改的项：

· MOTD、游戏起始时间：src/globals.c；
· 最大玩家数 MAX_PLAYERS：在性能相关头文件中调整，需结合 P4 实际堆余量验证；
· Tick 间隔 TIME_BETWEEN_TICKS：控制服务器逻辑刷新频率，过短会增加 CPU 负担，过长会影响移动和方块交互的流畅度。

所有配置均需重新编译烧录生效，bareiron 不提供运行时热改配置的机制。

已知限制与注意事项

兼容性：bareiron 不保证与原版 MC 完全一致，Fabric 或类似模组客户端已有问题报告，建议使用原版客户端连接。服务器实现了 MC 协议的一个受限子集，高版本特性、复杂红石、实体 AI 等大概率不可用或行为简化。

性能边界：ESP32-P4 的 RAM 仍然是硬约束。区块生成是主要的内存与 CPU 消耗点；若出现频繁卡顿或连接被踢，优先调大 VISITED_HISTORY、降低视距，而非盲目增加 MAX_PLAYERS。

网络稳定性：跨网 P2P 的成功率取决于双方 NAT 类型和运营商 IPv6 部署情况。打洞失败时中继回退会增加延迟，对 MC 的实时移动手感有可感知影响。建议在跨网联机前先确认设备所在网络是否具备可用的 IPv6。

#Wi-Fi 联网配置

如果需要让 ESP32-P4 MC 服务器接入网络并支持多人联机，烧录前必须先修改项目中的 `MC WiFi.c` 文件，将里面的 Wi-Fi 名称（SSID）和密码替换为你所在网络的凭据。

找到类似以下字段并按实际情况填写：

```c
#define WIFI_SSID     "你的WiFi名称"
#define WIFI_PASSWORD "你的WiFi密码"
```
#编译指令
cd c:/you_file
idf.py set-target esp32p4
idf.py -p COM flash
idf.py -p COM monitor
idf.py -p COM flash monitor


# ESP32-P4 MC Server

A minimalist Minecraft server firmware running on the ESP32-P4. It uses bareiron as its core, is built and flashed via ESP-IDF (PlatformIO), includes a built-in time system and multiplayer support, and uses a cross-network P2P channel to enable remote multiplayer without a public IP.

## Project Overview

This project moves a Minecraft server down onto an ESP32-P4 microcontroller. Limited by the MCU's RAM and compute power, the server does not aim for full vanilla compatibility; instead, it balances memory usage, real-time responsiveness, and multiplayer concurrency. It is suitable for small-scale LAN multiplayer, embedded networking experiments, and the geeky use case of “carrying a server in your pocket.”

The current target Minecraft protocol version is 772 (corresponding roughly to 1.21.8). Connecting with a vanilla client is recommended.

## Development Environment and Flashing

### Why ESP-IDF Instead of Arduino

The official build path for bareiron on ESP-series devices is PlatformIO + the ESP-IDF framework, not Arduino. The Arduino framework has higher overhead in memory management and low-level network socket control, making it unsuitable for handling both MC protocol parsing and multiplayer at the same time. The ESP32-P4 is currently supported by the third-party PlatformIO platform `pioarduino/platform-espressif32`, and can be compiled under both ESP-IDF and Arduino frameworks; however, the MC server project should choose ESP-IDF.

### Key platformio.ini Configuration

```ini
[env:esp32-p4]
platform = https://github.com/pioarduino/platform-espressif32/releases/download/stable/platform-espressif32.zip
board = esp32-p4
framework = espidf
```

Clone the bareiron source code into the PlatformIO project directory, then build according to bareiron's build instructions. When flashing, choose esp32-p4-evboard or the generic esp32-p4 depending on the actual development board model.

Required Prerequisite: Registry Data Extraction

Before compilation, bareiron needs registry data extracted from the vanilla Minecraft server. On Linux, you can directly run the project's included extract_registries.sh; on other platforms, you need to manually create a notchian directory, place the Minecraft server JAR into it, export the registries according to bareiron's documentation, and then run build_registries.js. Without this step, the server cannot correctly parse basic data such as items and blocks.

Core Features

Multiplayer

The key to multiplayer is not “maintaining multiple sockets at the same time,” but rather the non-blocking network loop under the FreeRTOS task model. On ESP32, bareiron handles packet framing, chunk pushing, and keepalive asynchronously. The number of concurrent players a single device can support depends on the remaining heap memory and the MAX_PLAYERS configuration.

In the reference implementation macerun (ESP32-S3), the design target is at most 4 concurrent players, using raw lwIP TCP sockets to manage connections directly without going through a standard server wrapper layer. The ESP32-P4 has better memory conditions than the S3, so the actual supported player count can be increased in bareiron's configuration, but heap fragmentation and tick latency should also be monitored. For multiplayer scenarios, it is recommended to:

· Keep MAX_PLAYERS at around 8–100 (100 players is not recommended) for initial validation;
· Appropriately increase VISITED_HISTORY to alleviate stuttering caused by repeated chunk generation; increasing this value to 64 adds only about 240 bytes per player;
· Disable or streamline unnecessary background tasks to leave CPU time for network protocol handling.

Time System

The MC server's “time system” contains two layers that need to be handled separately.

Layer 1: In-game time (world ticks / day-night cycle)
Parameters such as bareiron's starting game time and MOTD are located in src/globals.c and are written at compile time. In-game time is driven by server ticks and is decoupled from the real clock. Changes require recompilation and flashing.

Layer 2: System real time (NTP synchronization + RTC retention)
The ESP32-P4 obtains real time from the network via SNTP and writes it to the system clock. Typical ESP-IDF usage is esp_netif_sntp_sync_wait to wait for synchronization to complete, or smooth synchronization mode SNTP_SYNC_MODE_SMOOTH to avoid time jumps interfering with logs and session records. Once synchronized, the time is continuously maintained by the RTC timer during sleep and reset (except power-on reset), making it suitable for scenarios where reasonable timestamps are still needed after a power-cycle reboot.

When integrating into the server code, it is recommended to place SNTP initialization after Wi-Fi connection succeeds, synchronize asynchronously, and keep the main loop non-blocking, so that synchronization timeouts do not slow down MC server startup and response.

Cross-Network Multiplayer (No Public IP Solution)

Home broadband usually does not have a public IPv4 address, so MC clients cannot simply “enter the ESP32's IP and connect.” The cross-network approach used in this project is P2P hole punching + relay fallback, allowing remote players to access the server without opening router ports.

Connectivitizer is a solution that fits this project well: the ESP32 side acts as an exposed service, and the app/client side addresses it by device name. The underlying layer prioritizes UDP hole punching to establish a direct P2P connection; when the network environment does not allow direct connection, it automatically falls back to relay forwarding. Hole punching has a higher success rate in IPv6 environments, and mobile data (IPv4 CGNAT) can also directly connect to the device via IPv6. In ESP-IDF, it can be introduced directly via idf.py add-dependency "huelake/connectivitizer", using the cz.h header and an esp_http_server-style exposure interface.

Husarnet is another optional P2P VPN solution: it pulls the ESP32 into a virtual IPv6 network, with zero-configuration networking between nodes, falling back to Husarnet relay only when direct P2P fails, with encryption and authentication built in. For TCP long-connection scenarios like MC, Husarnet's virtual NIC mode is almost transparent to upper-layer socket code, requiring smaller changes; Connectivitizer is more of a lightweight integration focused on “exposing a single service port.” The two can be chosen based on the actual network environment, and do not need to be introduced at the same time.

Note: The “wet” mentioned by the user is a colloquial name for a cross-network multiplayer tool; for the ESP32-P4 MC server, Connectivitizer and Husarnet are the two currently practical P2P paths.

Configuration Entry Points

Most user-facing configuration is concentrated in include/globals.h, including Wi-Fi credentials, basic server parameters, and so on. Other items that need compile-time modification:

· MOTD, starting game time: src/globals.c;
· Maximum player count MAX_PLAYERS: adjusted in performance-related header files; verify against the P4's actual remaining heap;
· Tick interval TIME_BETWEEN_TICKS: controls the server logic refresh rate; too short increases CPU load, too long affects the smoothness of movement and block interaction.

All configurations require recompilation and flashing to take effect; bareiron does not provide a runtime hot-reload configuration mechanism.

Known Limitations and Notes

Compatibility: bareiron does not guarantee full consistency with vanilla MC, and issues have been reported with Fabric or similar modded clients; connecting with a vanilla client is recommended. The server implements a limited subset of the MC protocol; high-version features, complex redstone, entity AI, etc. are likely unavailable or simplified in behavior.

Performance boundaries: ESP32-P4 RAM is still a hard constraint. Chunk generation is the main memory and CPU consumer; if frequent stuttering or connection kicks occur, prioritize increasing VISITED_HISTORY and reducing view distance rather than blindly increasing MAX_PLAYERS.

Network stability: The success rate of cross-network P2P depends on both parties' NAT types and the carrier's IPv6 deployment. When hole punching fails, relay fallback increases latency, which has a perceptible impact on MC's real-time movement feel. Before cross-network multiplayer, it is recommended to first confirm whether the device's network has usable IPv6.

Wi-Fi Network Configuration

If you need the ESP32-P4 MC server to connect to the network and support multiplayer, you must first modify the MC WiFi.c file in the project before flashing, replacing the Wi-Fi name (SSID) and password with the credentials of your network.

Find fields similar to the following and fill them in according to your actual situation:

```c
#define WIFI_SSID     "YourWiFiName"
#define WIFI_PASSWORD "YourWiFiPassword"
```

Build Commands

```bash
cd c:/you_file
idf.py set-target esp32p4
idf.py -p COM flash
idf.py -p COM monitor
idf.py -p COM flash monitor
```

```
