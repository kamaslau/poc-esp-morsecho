# AGENTS.md — poc-esp-morsecho 项目历程

给后续接手的 agent / 维护者：这里记录本项目**为什么是现在这个样子**。代码现状看 README，踩过的坑看这里，避免重复排查。

## 项目定位

一块 ESP32-S3 开发板，通过 MQTT over TLS 向既有 broker 报到，并用板载 WS2812 以摩斯电码回执命令。没有屏幕、没有额外接线。目标是回答一个 POC 问题：**无屏设备能否通过站点已有的 broker 被触达并被肉眼确认**——在设计面板或做 App 之前先验证这一点。

仓库名 `poc-esp-morsecho`：沿用同系列 `poc-raspi-pca9685-barrier-gate` 的 `poc-<硬件>-<能力>` 命名，比早期候选名更短、可搜索、可讲清「morse + echo」的回执语义。

## 历程

1. **硬件探测。** 设备以 USB 直连，识别为 `VID 303A:PID 1001`（原生 USB Serial/JTAG，COM3），QFN56 模块，8 MB PSRAM、16 MB flash（rev v0.2）。最初想当然地把板载灯当 GPIO2 普通 LED，后来确认是 GPIO48 的 WS2812。

2. **固件首版与 MQTT 选型。** 需求是 TLS 8883、QoS1 retained 发布 `device/state = online`，并订阅 `system/command` 收到 `sos` 后闪 SOS。先试 `PubSubClient`，发现它只能 QoS0 发布，换成 `espMqttClient`（它自带网络任务，本项目用独立 FreeRTOS task 跑 `loop()`）。CA 用 `DigiCert Global Root G2`，不做证书校验绕过。端口 8084 是 WebSocket，不使用。

3. **工具链与烧录排障。** 本机缺 `esptool`，补装；Arduino core 下载多次截断，改用 ghproxy 预下载并校验 archive 大小；误装成 `EspMQTTClient` 后从 GitHub 取正确的 `espMqttClient`。串口一直无输出的原因是未设 `CDCOnBoot=cdc`；旧 bootloader / 分区表残留则通过完整烧录 bootloader + 分区表 + app 解决。

4. **网络接入。** 5 GHz SSID 无法被这颗 2.4 GHz  radio 加入，切换到 2.4 GHz WPA3 热点后拿到 IP `10.109.239.86`。clientId 最初全零，因为 `WiFi.macAddress()` 在 radio 初始化前调用；改用 `ESP.getEfuseMac()`，得到 `esp32s3-c768cc`。

5. **LED 与命令扩展。** 用户反馈「下发 sos 但灯不亮」，定位到 LED 类型判断错误，改用 FastLED + RMT 驱动 GPIO48。随后新增 `livez` 命令闪 R（`.-.`）。命令闪灯统一用白色，规避 WS2812 的 GRB/RGB 字节序差异。

6. **README 与日志。** 按参考仓库风格写了 README（徽章 / Hardware / Topics / Usage / Verify / Why this shape / License）。新增设备端日志：串口内容镜像到 LittleFS 编号文件，单文件 8 KB、最多 8 个文件、硬上限 64 KB， FIFO 删除最旧文件，mutex 跨核保护。第一版在新建文件前裁剪，留下 9 个文件（65645 字节）；改成按 `LOG_MAX_FILES - 1` 裁剪后，1200 行压力测试（约 150 KB）收敛到 `files=8 total=64980`。

7. **信号与故障状态。** 新增：发送任意消息后蓝灯闪 AR（`.-.-.`）；收到任意消息后蓝灯闪 R（`.-.`）；硬件异常红常亮、网络异常橙常亮、业务异常黄常亮。故障为锁存状态，优先级 硬件 > 业务 > 网络，锁存时丢弃排队中的闪灯；MQTT 回调只入队，`loop()` 用 `millis()` 非阻塞播放。自检曾因 core 默认 `PSRAM=disabled` 误判为红灯常亮，编译参数必须带 `PSRAM=opi`。

8. **未知命令回执。** 为 `system/command` 的未知 payload 新增白色 HH（`....  ....`，"copy that, unrecognised"），排在蓝 R 之后；未知 payload 不是故障，不锁存黄灯。同时修正播放器的空格语义：单空格 = 元素间隔 1 单位，双空格 = 字母间隔 3 单位，使 README 标注的时序与实际一致。

9. **发布。** 初始化 Git 仓库并推送到 `github.com/kamaslau/poc-esp-morsecho`。凭据只存在被 gitignore 的 `secrets.h`，仓库内只有 `secrets.example.h` 模板。

## 关键约束（改代码前先读）

| 约束 | 原因 |
| --- | --- |
| 编译/烧录必须带 `CDCOnBoot=cdc` | 否则 sketch 的 `Serial` 不输出到 USB |
| 编译必须带 `PSRAM=opi` | core 默认关闭 PSRAM，自检会锁存红色硬件故障，掩盖所有摩斯灯语 |
| Wi-Fi 必须 2.4 GHz WPA3-Personal | 射频不支持 5 GHz；用户热点 `REDMI Turbo 5 Max` 是 5G，不可用 |
| 板载灯是 GPIO48 WS2812（FastLED / RMT），不是 GPIO2 | `digitalWrite` 无效 |
| `secrets.h` 永不提交 | `config.h` 用 `__has_include` 给出友好报错；仓库只放模板 |
| 闪灯代码字符串用静态存储 | 队列里只存 `const char *`，不能用栈上临时 String |
| MQTT 回调不得阻塞 | 回调在 espMqttClient 的任务里，只做入队与日志 |
| 故障锁存优先于一切闪灯 | 恢复路径（如重连后重发 `online`）需要有可见回执，所以清除故障时不丢队列 |
| 命令 topic 不 retained | 重连后重放 `sos` 会对着空气闪；retained 只给 `device/state` |

## 文件地图

- `poc-esp-morsecho.ino` — setup / loop、MQTT 回调、命令分派、重连状态机
- `status_led.h/.cpp` — WS2812 状态机、摩斯队列、故障锁存、优先级
- `config.h` — 非敏感配置 + `secrets.h` 存在性检查（topic、GPIO、时序、日志上限）
- `ca_cert.h` — DigiCert Global Root G2 PEM
- `log.h/.cpp` — 串口 + LittleFS 双写，FIFO 轮转，mutex
- `secrets.example.h` — 凭据模板（复制为 `secrets.h` 填写）
- `README.md` — 对外说明；`AGENTS.md` — 本文件；`LICENSE` — AGPL-3.0

## 构建与验证

```shell
cp secrets.example.h secrets.h   # 填入 Wi-Fi / MQTT 凭据
arduino-cli compile --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" .
arduino-cli upload --fqbn "esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=opi" -p COM3 .
arduino-cli monitor -p COM3 -b 115200
```

端到端判据：`device/state` 为 retained QoS1 `online`；下发 `sos` / `livez` / 任意未知 payload 时先蓝 R，再白 SOS / R / HH；断网橙常亮，业务故障黄常亮，自检失败红常亮。

## 尚未实现

- MQTT last will：掉电会留下陈旧的 retained `online`，生产版应由 broker 代发 `offline`。
- 设备端日志尚无对外读取通道，目前只能串口或取下 flash 查看。
