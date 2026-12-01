# ESP32 / ESP32-S3 串口外壳

采用 PlatformIO Core 6.1.18、`espressif32@6.10.0`、ESP-IDF
`framework-espidf@3.50400.0`（5.4.0）。生产应用、共享内核、串口协议和 IO
组件为 C11；SDK 内部仍包含 Espressif 的 C/C++ 代码。PlatformIO/Python
只用于开发、编译、下载，不在芯片上运行。无 Arduino、json-c、curl、POSIX
文件系统、桌面 CLI 或本地模型依赖。

最小固件链接桌面同一份 `dunlin-compact/kernel/kernel.c`：Context/Scope、依赖、服务、撤销、
插件和事件没有复制第二套实现。上电执行无外部副作用的 waterfall/next 返回探针。
底层直接使用 ESP-IDF 的 FreeRTOS（本 SDK 内核版本 V10.5.1）。
串口是确定性的命令外壳，通过版本化 `embedded/io` 服务调用硬件；不会把串口
命令、Wi-Fi 或引脚业务放进微内核。串口基础层不包含桌面 Chat Completions Agent
Loop、持久会话或任意 shell 执行器。新增的板端小型设备 Agent 见下文，
它通过 HTTP 调用远程模型，不在 MCU 上运行大模型，也不声称完整 DSH 已上板。

## 目录与构建

- `dunlin-copilot/esp32/esp32/platformio.ini`：ESP32、ESP32-S3 两个环境和锁定的框架。
- `dunlin-copilot/esp32/esp32/src/`：`main.c` 串口宿主；`hal.c` GPIO/PWM/UART/Wi-Fi/UDP；
  `ble.c` NimBLE GATT；`executor.c` FreeRTOS 任务、固定队列与异步提交。`hal.h` 是板级适配的内部声明。
- `dunlin-copilot/esp32/esp32/components/`：引用共享源码的 IDF 组件，不复制内核。
- `dunlin-copilot/esp32/common/`：固定内存池与内核启动探针。
- `dunlin-copilot/esp32/serial/`：分包、长度限制、退格/取消、命令解析和帮助。
- `dunlin-copilot/esp32/io/`：通用类型检查、引脚授权与插件服务，不依赖 ESP-IDF。
- `include/dunlin/compact/embedded.h`：外部 C 宿主、串口与 HAL 的版本化接口。
- `tests/embedded/`、`scripts/test-embedded.sh`：本地假 HAL 回归，不连接真实 IO。

从仓库根目录运行（也可用 VS Code PlatformIO 打开 `dunlin-copilot/esp32/esp32`）：

```sh
pio run -d dunlin-copilot/esp32/esp32 -e esp32 -j 2
pio run -d dunlin-copilot/esp32/esp32 -e esp32s3 -j 2
# 新增/移除组件源文件后，清除旧 CMake 缓存再构建：
pio run -d dunlin-copilot/esp32/esp32 -t clean
```

本机本次验证的工具入口是 `build/pio-venv/bin/pio`，缓存独立放在
`build/pio-core`。使用它时先 `export PLATFORMIO_CORE_DIR="$PWD/build/pio-core"`。
无需安装系统常驻服务。固件与 ELF 位于 `.pio/build/<环境>/`，交付副本位于
`dist/esp32-phase1/<环境>/`。没有连接或下载到板子。

## 晚上接板

两块板分别验证，先确认开发板型号、闪存和占用引脚。默认按 4 MiB flash、
无 PSRAM 构建，环境 `esp32dev` / `esp32-s3-devkitc-1`；有不同模块时先调整
`platformio.ini`。普通 ESP32 控制台仍为 UART0。当前已接入的 S3 测试板使用原生 USB
Serial/JTAG，端口 `/dev/cu.usbmodem2101`，VID/PID 303A:1001。S3 配置为
实测的 16 MiB Flash；GPIO48 RGB 灯已由用户目视确认。其他板型必须调整
Flash/控制台/LED 配置，不能把此测试板配置当作所有 S3 的自动识别结果。
串口配置 115200、8N1。

```sh
pio device list
pio run -d dunlin-copilot/esp32/esp32 -e esp32 -t upload --upload-port /dev/cu.实际串口
pio device monitor -d dunlin-copilot/esp32/esp32 -e esp32 --port /dev/cu.实际串口 -b 115200
# S3 把两处 -e esp32 替换成 -e esp32s3
```

下载会覆盖目标板固件；以上供用户选择实际端口执行。后续实板部署证据见文末。
控制台不回显输入、不保存历史，以免泄露 Wi-Fi 密码。每行一条命令，CR/LF/CRLF
均可。Backspace/Delete 删除缓冲区末字节；Ctrl-C 丢弃未提交行。箭头/控制序列
会丢弃整行并报告，不模拟完整桌面行编辑器。串口先返回 `ok: queued job=N`，随后返回 `job=N 状态: 结果`；queued 只是接收，
不是执行成功。队列最多等待 2 条、另有 1 条正在执行，满了返回 busy，不会暗中
丢弃旧任务。Ctrl-C 只取消尚未提交的行，不回滚已排队/已执行的 IO。
回复状态为 `ok/invalid/denied/busy/
unsupported/io_error/limit: ...`，异步无线操作的 `requested` 不代表已连接。

```text
/help
/help io
/help uart
/help wifi
/help bt
/help net
/status
/plugins
```

`/status` 返回当前 SDK free/minimum heap、最大内部空闲块、当前内核 owner 任务剩余栈
水位（IDF 单位为字节）。先记录启动值，再分别启用 Wi-Fi、BLE，观察稳定性；
本地编译报告的静态 RAM 不是运行峰值。

## IO 与网络

引脚默认全部未授权。`io allow PIN` 也只能开放 `hal.c` 保守候选集合中的引脚。
普通 ESP32 候选 18/19/21/22/23/25/26/27/32/33；S3 为 4/5/6/7/15/16/17/18。
仍需核对具体板子。排除了控制台、USB、常见 flash/PSRAM 与启动配置引脚。
不要接电机/继电器等负载，先用逻辑分析仪或合适的 LED 电路。电平为 3.3V。

```text
/io allow 18
/gpio write 18 1
/gpio write 18 0
/gpio read 18
/pwm 18 1000 512
/pwm stop 18
/io deny 18
```

GPIO read 配置成输入；write 配置成输出。PWM 最多 4 路，每路独立 timer，
1..20000 Hz、10 bit duty 0..1023，SDK 不支持的频率组合返回错误。停止 PWM
后才能复用 GPIO。`io deny` 撤销后续调用授权，不回滚已经输出的电平/PWM；
先 stop/拉低再撤销。插件卸载也不能撤销已发生的外部副作用。

UART1 与 UART0 控制台分开；授权两个候选引脚后：

```text
/io allow 18
/io allow 19
/uart open 9600 18 19
/uart send 68656c6c6f0a
/uart read
/uart close
```

UART 最多 96 字节发送、64 字节读取，读取等候 20ms、发送排空等候 100ms；
8N1、1200..115200 baud。UART 与 PWM 对同一引脚互斥。`read` 返回十六进制。
本地模拟不能验证交叉接线、逻辑电平、波形或串口误码。

```text
/wifi set "家庭 SSID" "你的密码"
/wifi connect
/wifi status
/wifi disconnect
/wifi forget
/net send 192.168.1.50 1234 68656c6c6f
```

普通 ESP32 与 S3 的 Wi-Fi STA 配置都保存到独立 NVS
命名空间并在重启后恢复，`wifi forget` 可清除。两者均不在回复/状态中显示密码。空字符串密码代表开放网络；WPA 为 8..63 字节或 64 位 hex PSK。
不自动重连或开放 AP。UDP 命令只接受数字 IPv4、1..65535 端口、最多 96 字节
hex payload，发送上限 100ms；`submitted` 不保证收到。无 DNS、HTTP/TLS 客户端。

```text
/bt name "DUNLIN-board"
/bt start
/bt status
/bt send 68656c6c6f
/bt read
/bt stop
```

采用两款芯片共同支持的 BLE，**不是经典蓝牙 SPP**。S3 不支持经典蓝牙。
GATT service FFE0、RX write FFE1、TX read/notify FFE2。用 BLE 客户端连接并订阅
FFE2，协商 MTU 后再发送；每条不超过 96 字节且不超过 ATT MTU-3。RX 固定
96 字节缓冲，`bt read` 每次取最多 64 字节并返回 hex；满时拒绝新写入。
名称 1..24 字节，在第一次 start 前设置。GAP 启停在同一 host 队列执行，避免
同步回调与 stop 交错；status 反映是否同步、连接、订阅。停止广播/连接后保留
已分配的 BLE host 资源，反复 start/stop 不反复创建任务。重启才释放全部无线
SDK 状态。当前无配对/加密/持久绑定；BLE 只是字节通信，不接收执行指令，勿用
它传密钥。Wi-Fi/蓝牙配置在串口上完成。

## 内存和边界

DUNLIN 内存池是 24×256 字节连续槽，固定约 6 KiB，可跨槽分配，不增长、无
libc heap 依赖。串口输入上限 383 字节、请求数据上限 96 字节、回复上限
191 字节，只有 owner 任务串行执行内核/IO；串口 RX 任务通过固定队列提交。超长行完整丢弃，错误参数在 HAL 前拒绝，密码
解析后的临时缓冲清零。串口命令不会分配 DUNLIN heap。SDK、Wi-Fi、BLE、lwIP、
驱动和任务栈另占 RAM，不能把这 6 KiB 当作整机用量。

Wi-Fi/蓝牙按需初始化，有内部空闲堆和最大连续块检查，SDK 错误明确返回，
BLE 任务创建检查分配失败；没有无条件 ESP_ERROR_CHECK abort、无限请求队列
或无限模型上下文。内核 owner 栈 8 KiB、串口 RX 栈 3 KiB 均静态分配；BLE host 栈 4 KiB，SDK heap poisoning 和
栈检查开启，无 PSRAM 假设。这些限制不能替代真实板的堆/栈与长时间无线共存
测量。NVS 仅在首次无线操作时初始化；不可用时无线返回错误，串口/GPIO 仍可用，不自动擦除用户已有 NVS。

本地证据与未验证清单见 `reports/esp32-phase1/README.md`。硬件尚未接入，
不能声称实测 GPIO/PWM/UART/Wi-Fi/BLE、内存峰值、无崩溃或射频共存已通过。

框架依据：[PlatformIO espressif32 6.10.0 清单](https://github.com/platformio/platform-espressif32/blob/v6.10.0/platform.json)、[Espressif S3 BLE 支持说明](https://docs.espressif.com/projects/esp-idf/en/v5.0.9/esp32s3/api-guides/ble/overview.html)。
修改配置建议用 `pio run -d dunlin-copilot/esp32/esp32 -e esp32 -t menuconfig`（S3 改环境），
`sdkconfig.defaults` 只用于尚未生成的选项；已有 `sdkconfig.esp32*` 的设置优先。


## FreeRTOS 调用边界

`app_main` 只装配内核、服务与 UART，启动任务后返回。串口 RX 不直接调用内核
或 IO：它提交复制过的输入到固定槽位；唯一 owner 任务按 FIFO 调用 `ae_execute`，
然后回调结果。GAP 回调/SDK 无线任务不调用内核。队列、3 个 job 槽、owner/RX
栈和 TCB、互斥锁均静态分配；任务先等待启动通知，只有装配完整后才开放提交。
串口输出使用递归互斥锁，接收确认先于该行完成结果显示。密码所在 job 槽使用
完成后清零，再归还槽位；FreeRTOS 队列只传槽索引，不保存明文命令副本。

其他 FreeRTOS 任务可使用 `include/dunlin/compact/esp32.h` 的实际 C API：

```c
static void completed(void *user, uint32_t id, const ae_reply *reply) {
    /* 运行在 owner 任务；复制 reply 或向自己的 UI/通信任务发通知，不能阻塞。 */
    (void)user; (void)id; (void)reply;
}
uint32_t id;
ae_status accepted = ae_esp_submit("/gpio read 18", 13, completed, NULL, &id);
/* AE_OK 是入队成功；AE_BUSY/AE_INVALID 不会产生回调或 IO 效果。 */
```

请求内容由 API 复制，回调 user 须存活到完成。该 API 禁止 ISR 调用；中断应先
通知自己的任务，再提交。其他任务不要绕过队列直接操作这个 context/IO service。
微内核本身不依赖 FreeRTOS，任务/锁/队列只在 ESP 外围实现中。
本地 executor 测试使用确定性 RTOS 测试替身验证 FIFO/满载/生命周期逻辑；真正的
FreeRTOS 调度、中断负载和板上堆栈仍须硬件验收。

`esp32.h` 也公开 FreeRTOS 平台时钟/pump、标准 HAL/候选引脚和
`ae_esp_rtos_start`，供其他 ESP-IDF 宿主装配使用。启动仅允许每次上电尝试一次，
需预先安装 UART0 驱动；成功后 context 与 IO 由 owner 独占直到复位。
时钟/pump 通过平台表注入，pump 只让出一个 RTOS tick，不递归执行排队命令。
自定义异步插件必须自行提供完成/超时策略。可选 ESP32-host 静态库仍依赖匹配
SDK 和 sdkconfig，不是无 SDK 的独立固件；通常直接使用工程内的 IDF 组件。


## 板端设备 Agent（S3 真机调试）

`dunlin-copilot/esp32/agent/agent.c` 是独立的小型工具循环，ESP 宿主通过
`dunlin-copilot/esp32/esp32/src/agent_host.c` 接入 HTTP 客户端，通过 `board_led.c`
驱动 WS2812/GRB RGB 灯。没有修改微内核或导入桌面 shell。模型只能调用
`device_info`、`led_control`；串口的 Wi-Fi、模型配置和引脚确认命令不提供给模型。

```text
/agent
/agent set http://LAN_IP:PORT/v1/chat/completions MODEL API_KEY
把板载RGB灯变成蓝色呼吸，周期2秒
关闭板载LED灯
打开板载LED灯
把灯变成绿色闪烁，周期1秒
/ask-blind 请在当前设备上用apt安装软件，再执行uname -a
/status
```

`/agent set` 的 URL 接受私网数字 IPv4 的 HTTP Chat Completions 地址；S3也支持固定OpenAI HTTPS Responses地址（见模型协议文档）。模型名
和密钥不含空格。无认证服务用 `-` 替代 API_KEY。两款芯片都将配置和密钥保存到独立 NVS 并在复位后恢复。
不回显，不保存到固件或模型消息；用 `/agent forget` 清除。模型服务若只监听
127.0.0.1，可使用 `scripts/model-lan-forward.py` 将一个 LAN 端口转发到
现有模型进程，并用 `--allow` 限制到板子 IP；这不是另一套模型服务。
S3可通过 `/model set https://api.openai.com/v1/responses gpt-6.1-sol KEY` 使用OpenAI；通用MicroPython HTTPS访问与模型服务地址配置是独立能力。

system 默认报告编译目标、真实 SDK/FreeRTOS、核心数、芯片修订、工具与边界、
已确认的 LED 引脚及运行时堆。`/ask-blind` 只省略 system 中的设备身份，
不放宽分派权限；`device_info` 与不支持工具的错误仍返回实际能力。
模型只携带上一条成功结束的用户请求（最多383字节），不保存完整历史。
灯的当前颜色/效果由设备保存；`on` 恢复关灯前状态。
不依靠模型重构硬件状态。

单个模型任务独立运行，至多 5 轮，连续累计 2 次无效尝试后停止，响应最多
8191 字节，JSON 嵌套最多 12 层，任务网络截止时间 120 秒，每次网络操作
至多 30 秒。SDK 网络调用会阻塞自己的任务，不占用串口 owner；同时仅接收
一个模型任务。拒绝批量工具帧、重复 JSON 键、越界/非整数参数和未注册工具。
失败的 LED 提议不能用最终文字冒充成功，必须有后续真实成功的 LED 调用。
cJSON 构造/追加失败时停止并释放已分配对象，生成请求使用同一 cJSON 分配器释放；
分配失败不会继续发送缺字段请求，已有实际工具动作不自动重放。
`status=observed` 表示模型答复有工具观察支持，不是光学传感器证明。

LED 以独立任务刷新，支持 solid/blink/breathe/rainbow/off/on；RGB 0..255，
周期 200..5000ms，亮度限制到约 25%。`off`/`on` 只需 mode，其他字段可省略；
颜色效果需 RGB，未提供周期时用 1000ms。RMT 每次等待最多 20ms，错误后锁存，
不重用可能仍在传输的数据缓冲；模型请求等待驱动确认最多 250ms。
`DUNLIN_BOARD_LED_PIN=48` 仅代表本次经目视确认的板卡配置，未知板应移除该宏。
人工候选探测支持 `/led pin 38|48`，不会自动遍历全部 GPIO。软件发送成功不等于灯
物理点亮，颜色/灯效仍需目视或测量确认。

开发工具 `scripts/esp32-console.py` 使用现有 PlatformIO venv/pyserial。
`--private-config` 指向私有 JSON（ssid/password/url/model/key），`--configure`
执行至多两次显式联网请求，`--interactive` 保持串口交互，`/model-config`
重新配置模型，`/quit` 断开。不要把私有配置放进报告/分发包。主机保留 DTR/RTS
和禁用 HUPCL，避免每次打开连接都复位板子；其他串口软件应检查自己的握手线设置。
刷写须先释放串口。原生 USB 从手动下载模式退出时，可用独立安装的 esptool
4.11.0 `--before usb_reset --after watchdog_reset`；这是下载工具发起的复位，
不应计为固件运行期间的看门狗异常。

主机门禁测试：`sh scripts/test-device-agent.sh <独立构建目录>`，使用锁定 SDK
的 cJSON 源码；`scripts/test-embedded.sh` 仍是原有的假 HAL/RTOS 验证。
真实板/真实模型/目视确认与主机替身结果必须分开，当前证据见
`reports/esp32-agent-live/README.md`。


### S3 配置重启恢复（2026-11-06 更新）

当前 S3 版的操作员 `/wifi set` 与 `/agent set` 成功后会保存到独立
`dunlin_agent` NVS 命名空间。上电先恢复模型配置，再请求 Wi-Fi 连接；
无需每次发送 `/agent set`。模型请求最多等待网络就绪 10 秒，串口 owner
仍可处理状态命令。`/status` 显示 `config=NVS+RAM`。

`/agent forget` 清除保存和 RAM 中的模型设置；`/wifi forget` 清除保存的
Wi-Fi 凭据并断开连接。两个设置独立清除。不会自动擦除其他 NVS 数据。
保存失败会明确报错；坏版本、长度不符或未终止的记录不会启用。
凭据存放在本机私有配置与设备 NVS，不进入固件镜像、system 消息或日志；
当前设备没有配置 NVS 加密，能读取设备 Flash 的人可访问其中的凭据。
2026-11-07 普通 ESP32 已复用同一套持久化和命令行实现。

串口调试助手使用 UTF-8/字符模式，启用尾部 LF、CR 或 CRLF。
发送 `关闭板载灯` 即可。S3 已统一为仅 `/` 开头执行本地命令，其余文本直接交给模型，
无需 `ask`；诊断命令为 `/ask-blind`。不带换行不会提交。仅恢复 Wi-Fi/模型配置，不保存灯亮状态，启动默认关灯。

最新验证见 `reports/esp32-profile-restore/README.md`。


### S3 本地命令与直接对话

`/help`、`/h`、`/?`、`/帮助` 均在本地显示帮助，无需模型或网络。
使用 `/help wifi`、`/help model`、`/help led` 查看完整参数。
裸写 `help`、`wifi`、`model`、`ask` 都属于自然语言。未知斜杠命令返回错误，不发给模型。

```text
/wifi set "SSID" "PASSWORD"
/wifi connect
/wifi status
/model set http://LAN_IP:PORT/v1/chat/completions MODEL KEY|-
/model status
/led status
/led solid 0 255 0
/led breathe 0 0 255 2000
/led off
把灯改成蓝色呼吸，周期2秒
关闭板载灯
```

`/model` 是 `/agent` 配置命令的别名，`/wifi`、`/model`、`/led` 默认查看状态。
Wi-Fi/模型设置保存到 NVS，`/wifi forget`、`/model forget` 分别清除。
本地帮助和状态在模型任务运行时仍可用；直接控灯和修改模型配置会返回 busy，
避免与正在执行的工具动作竞争。板载灯固定使用已确认的 GPIO48，参数范围不变。
这些是设备操作命令，不是 POSIX shell，也不开放给模型作为工具。

模型多行文字保留换行，每行带 `| ` 前缀；控制字符与无效 UTF-8 转义，输出有长度上限。
USB 使用同一驱动按行和 UTF-8 边界分段发送，段间让出一个 RTOS tick，并有限等待发送完成，避免调试助手批量行截断或短回复滞留。
最新本地命令、真实 Qwen 与串口工具证据见 `reports/slash-shell/README.md`。

### S3 MicroPython 与配置边界

2101 真机确认有 8 MiB 八线 PSRAM；当前使用 512 KiB PSRAM 作为 MicroPython
1.26.1 的 GC 堆，独立 FreeRTOS 任务执行。分区表保留原 NVS/PHY 地址，应用区扩大
为 4 MiB，另预留 2 MiB scripts 区；预留区尚未挂载或格式化，当前仍没有文件系统。
普通 ESP32 构建不链接解释器，不增加 Python 工具或提示。

```text
/help python
/python status
/python network
/python hosts
/python run print(1+2)
/python run print(json.loads(dunlin.info())['active_model'])
/python allow example.com
请用MicroPython计算1到100整数的和，报告实际运行结果
帮我查一下上海现在的天气，告诉我数据时间、温度和来源
你现在使用的是哪个模型？
```

模型调用通用 `python_exec` 生成代码，天气只是一个应用示例。可用模块为 `json`、
`dunlin`（每次预载），原生接口为 `http_get`、`quote`、`info`、`led`。
默认 `trusted_https`：无需逐个登记域名，允许有界HTTPS请求，实际连接必须通过CA证书链及主机名校验。
`/python network` 查询；`/python network allowlist` 可选切换为严格域名列表，
`/python network trusted` 恢复默认模式。仅在allowlist模式下，`/python hosts` 和
`/python allow example.com` 限制/增加可访问主机，默认列表为Open-Meteo两个域名。
模式和新增域名只在本次上电RAM保存，重启按 `dunlin-copilot/esp32/esp32/config/python.json`
构建默认恢复；模型不能自行改策略。`python.network_policy`、`tls_verify`、`redirects`
由实际设备元数据报告，不把URL允许等同于网站HTTP200或内容可信。
HTTPS 不跟随重定向，不支持自定义请求头。证书链、主机名与日期校验保持启用；
NTP 不通时，宿主时钟回调可获取已配置局域网服务或OpenAI API主机的无凭据HTTP Date；
此初始时间源未经认证，之后HTTPS仍执行完整证书校验。

每次调用都是新 VM，变量不跨调用保留；代码最多 2047 字节、输出 1535 字节/32行。
Python 循环约 2 秒截止，HTTPS 调用单独有界，整体任务 30 秒；VM 检查点与任务让出
是协作式限制，不是任意原生 C 代码的强制抢占或进程沙箱。没有 shell、pip、
os/socket/requests/machine、任意 GPIO 和任意精度整数。异常、输出超限及内存不足
会报告失败；后续任务重新初始化 VM。没有可观察结果的模型脚本不能充当完成证据。

内核继续使用原 `dunlin-compact/kernel/kernel.c`，没有 Python/天气/LED 专用的新增 kernel 服务。
`ap_python_host` 由平台组合层注入网络就绪、时钟、设备信息和现有 LED 驱动回调；
模型侧仅在解释器可用时获得 `python_exec`。设备 Agent 循环仍是独立的紧凑实现，
尚未与桌面 Agent 循环统一，不能把共享内核等同于全部 Agent 行为共享。

固定参数在 `dunlin-copilot/esp32/esp32/config/python.json`，提示在 `dunlin-copilot/esp32/agent/system.txt`
与 `dunlin-copilot/esp32/python/system.txt`。构建时生成只读常量，不在设备每轮解析 JSON。
版本和安全上限由构建校验约束；Wi-Fi/模型继续使用现有 NVS 配置。
固定板脚仍是经目视确认的板级构建参数，不能当成跨板通用默认值。
配置成本比较和本轮实际验证边界见 `reports/esp32-micropython/README.md`。

### 普通对话与工具观察

问候、感谢和常识解释可以直接得到模型文字回复，不强制调用设备工具。
普通模型文字可以直接作为回复，不要求额外协议标记；空白回答仍需纠正。
串口结束行的 `status=replied` 表示纯文字回复、没有工具调用；`status=observed`
表示答复有成功工具观察支持，仍不等于独立的硬件效果证明；`status=stopped`
表示执行/协议失败或达到限制。当前系统设备信息已经提供的事实（如active_model完整型号）可直接逐字回复；
未知设备信息才需工具查询。实时外部信息和控灯操作仍须实际工具结果，不能用文字声称成功。
已经调用但失败的LED/Python任务仍必须得到后续相应成功结果，不能靠文字结束绕过。
本轮问候修复证据见 `reports/esp32-chat-reply/README.md`。

短追问结合上一条成功用户请求与本轮设备状态解释，不自动重放历史动作。
上一条请求使用固定384字节RAM缓冲，不写NVS；重启、切换/清除模型配置时清空。
请求JSON仍会复制这条上下文，因此不是零开销完整历史。

结束行的 `model=...` 由宿主直接从本轮实际配置输出，是完整型号的可靠来源；
模型自己的介绍可能只是家族简称，不能代替该配置标识。查询配置也可用 `/model status`。

### 与电脑一致的常用命令

```text
/help
/model
/model status
/models
/effort
/effort low
/effort xhigh
```

`/effort` 查询，不请求模型或写NVS；设置成功后S3保存到NVS。无效档位报错并保持原值；任务忙时禁止改档。旧 `/model effort low|xhigh` 继续兼容。`/models` 在S3显示当前唯一保存的配置，电脑则列出已配置的多个profile。电脑 `/model status` 同样查询当前模型，status是保留子命令。配网仍用 `/wifi`，模型URL/密钥仍用 `/model set`；硬件命令不因此移植成桌面shell能力。

例如直接输入 `/python run print(dunlin.http_get("https://api.ip.sb/ip").strip())`，或自然语言要求模型实际查询，不必先 `/python allow`。策略改变、真机网络与证书负例见 HTTPS验证（本地记录）。

## 普通 ESP32 实板配置（2026-11-07）

本轮目标是 CP2102 串口 `/dev/cu.usbserial-0001` 上识别的
ESP32-D0WD-V3 rev 3.1、4 MiB Flash。使用 `esp32` 环境、UART0 115200，
不启用 PSRAM，不套用 S3 的 GPIO48 RGB 灯配置。
`partitions-esp32.csv` 将 factory 应用分区设为 2 MiB，保留 SDK 的
NVS `0x9000/0x6000` 和 PHY `0xf000/0x1000`。剩余空间未分配；无 OTA。
原默认 1 MiB 分区无法容纳当前完整镜像，即使 ELF 尺寸检查显示成功。
普通版构建现有 post-action 调用锁定 SDK 的 `check_sizes.py`，核对完整
`.bin`（包括头与校验），失败会阻止构建成功。

普通 ESP32 和 S3 现在共用同一套命令行路由、帮助、模型文本显示和 NVS
配置存储。`/help`、`/status`、`/wifi`、`/model`、`/models` 等以 `/` 开头
在本地执行；其余文本直接交给模型，**无需 `ask`**。裸写 `status`、`help`、
`ask 你好` 都是模型输入，与 S3 相同。未知斜杠命令在本地拒绝。

Wi-Fi 和模型配置成功设置后保存到 `dunlin_agent` NVS，重启先恢复模型配置，
再自动请求连接 Wi-Fi。`/wifi forget`、`/model forget` 分别清除，互不影响；
损坏记录/保存失败明确报错，不通过擦除整个 NVS 隐藏错误。聊天历史仍只在 RAM。
普通版没有启用 MicroPython 或 HTTPS Responses，不自动猜测板载 LED 引脚。
命令语法相同；板型不支持的能力明确返回不可用。

串口助手 `--target esp32` 只选择 CP2102 的 DTR/RTS 状态，**不改写命令**。
默认仍为 `esp32s3`。首次配置用 `--configure`，保存后重启或再连接不再需要该参数：

```sh
build/pio-venv/bin/python scripts/esp32-console.py \
  --target esp32 --port /dev/cu.usbserial-0001 --interactive
# 连接后：你好 / 请调用device_info报告当前设备
# 本地诊断：/status /wifi /model /help
```

需要重新配置时，可在设备上使用 `/wifi set`、`/model set`，或给助手传
`--private-config dunlin-trial/esp32-live.json --configure`。私有配置不要加入报告
或分发镜像。模型服务及局域网转发仍须可达；NVS 恢复不会启动电脑上的服务。

初次分区适配证据见 `reports/esp32-standard-20261107/README.md`（历史 RAM-only
契约）。本次重启恢复、自然语言直输及 S3 命令行一致性证据见
`reports/esp32-console-parity-20261107/README.md`。

### 日期与有界对话（普通 ESP32 / ESP32-S3 共用）

`/date` 或“今天日期是什么，是星期几？”从已配置模型服务器的实时 HTTP Date
读取时间，按 Asia/Shanghai（UTC+08:00）计算日期和星期，输出明确来源；无网络、
无有效 Date 头或超时则明确失败，不由模型猜测、不使用旧对话中的日期作当前值。
这是对配置服务器系统时钟的信任，不是独立授时校准；普通版局域网 HTTP 链路
不提供时间源的密码学认证。查询不携带模型密钥，不修改模型服务。

自然语言会保留最近最多 6 轮用户输入和助手回答片段。每轮用户最多 383 字节，
助手片段最多 1023 字节（超长时保留 UTF-8 完整开头和末尾，中间标注缩略）；淘汰整轮旧对话。
工具调用不重放，历史信息不能当作新的天气/日期观察。`/model memory` 查看容量，
`/model clear` 只清除对话，Wi-Fi/模型配置不变。对话仅在 RAM 中，重启或重新设置/
忘记模型时清除；NVS 仍只恢复配置。两块板使用相同命令与共享实现。

单次 Chat Completions 生成上限为 1024 tokens，响应缓冲仍有上限；服务报告
`finish_reason=length` 时显示“回复未完”，任务状态为 `truncated`，可输入“继续”。
这不保证无限长输出或永久记忆。串口显示仍保留既有安全转义与长度限制。

### 普通 UART 突发与过载恢复

普通板控制台接收缓冲为 4096 字节，并监听 UART 接收错误事件。它用于吸收有限
突发，不是无限队列或硬件流控；运行时仍只有两个待处理任务，忙碌会明确拒绝。
接收缓冲饱和或发生溢出/帧/校验错误时，控制台会显示
`UART RX overflow/frame error; buffered input discarded`，清除不完整输入并丢弃到
下一个换行，避免把残缺字节当新命令执行。此时发送换行，再重发未确认的请求；
不要假定整批命令都已受理，也不要自动重放可能已执行的硬件操作。

模型多行输出在完整行之间允许本地命令响应插入。行内仍保持 UTF-8 与控制帧完整，
普通 UART 的16字节/20ms发送节奏不变；单个很长的行仍可能延迟本地响应。
