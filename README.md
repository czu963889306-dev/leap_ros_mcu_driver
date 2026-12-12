# leap_ros_mcu_driver

Leap_ROS 两轮差速底盘的 ESP32-S3 下位机固件，当前版本为 `v2.2`。固件负责电机控制、里程计和传感器采集，支持 micro-ROS 和 MAVLink。默认通过 **micro-ROS UART** 与上位机通信。

## 首次使用

### 通过串口连接 micro-ROS

默认使用 UART0，TX 为 `GPIO43`，RX 为 `GPIO44`，波特率为 `921600`，格式为 8N1，无硬件流控。上位机的 micro-ROS Agent 应使用相同的波特率。只使用串口时可以跳过 Wi-Fi 配置。

启动顺序取决于设备中保存的网络配置。固件先连接 Wi-Fi 或开启配网热点，再启动网页服务，最后创建 micro-ROS 任务。UART 模式下，micro-ROS 任务启动后等待 **2 秒** 再尝试连接 Agent，原先需要等待 8 秒。如果保存的网络不可用，设备会先等待 Wi-Fi 连接超时。

### 配置 Wi-Fi

固件不再内置目标网络的名称和密码。已保存的网络和通信设置在升级后继续生效，前提是保留了 NVS 数据。

| 启动时的网络状态 | 设备行为 |
| --- | --- |
| 首次使用、已清除 Wi-Fi 配置或 SSID 为空 | 直接开启配网热点，状态灯快闪 |
| 已保存 Wi-Fi，且在 15 秒内取得 IP | 使用该网络，可通过设备的局域网 IP 访问设置页 |
| 已保存 Wi-Fi，但 15 秒内未取得 IP | 切换到配网热点，状态灯快闪 |

1. 连接以 `Maturo_` 开头、后接设备 MAC 地址的开放热点。
2. 如果配网页没有自动弹出，在浏览器中打开 [http://192.168.4.1](http://192.168.4.1)。
3. 选择目标 Wi-Fi，输入密码并保存。设备会自动重启并尝试连接该网络。

需要重新配网时，在设备正常运行期间按住 **BOOT** 键至少 3 秒。状态灯快闪后松开，设备将重启并进入配网模式。此操作只清除 Wi-Fi 凭据，保留通信模式和 PID 等设置。

> 配网热点无需密码。保存 Wi-Fi 后，micro-ROS 会通过 `/wifi_config` 话题发布包含 SSID 和密码的 JSON 数据。请在可信网络中配网，并限制该话题的访问范围。

## 通信与底盘功能

在网页的「通信设置」中选择一种通信模式。修改模式或 Agent 地址、端口后设备会重启。仅修改 micro-ROS UART 波特率时无需重启，新值会保存到 NVS。正在使用串口通信时，设备会以新波特率重建会话，请同步调整上位机 Agent。

| 通信模式 | 默认参数 |
| --- | --- |
| micro-ROS UART（默认） | UART0，`921600`，网页可设范围为 `9600–5000000` |
| micro-ROS UDP | Wi-Fi，Agent 地址为 `192.168.31.214:8888` |
| MAVLink UART | UART0，`230400` |
| MAVLink UDP | Wi-Fi，本地端口为 `14550` |

- **运动控制**使用两轮差速模型，轮径为 65 mm，轮距为 131.7 mm，每圈编码器计数为 4680。通过 `/get_speed_pid` 和 `/set_speed_pid` 服务读取和保存速度 PID。
- **雷达**通过 UART1 的 `GPIO41` 自动识别 LD STL26（230400）和欢创 Camsense（115200），断流后自动重新探测。两者采用相同的角度镜像，输出完整 360° 扫描，角度偏置分别为 0° 和 18.5°。
- **传感器**提供里程计、IMU、电池状态和超声波数据。HC-SR04 使用 `GPIO21` 触发、`GPIO47` 接收回波，距离通过 `/ultrasonic` 发布。
- **I²C 手柄**使用左摇杆 Y 轴控制前后、右摇杆 X 轴控制转向，断连后发送零速指令。
- **时间同步**由 micro-ROS 定期执行。首次同步成功后才发布带时间戳的传感器数据，失败时自动重试。

## 代码结构

```text
main/
├── app_main.cpp / app_runtime.cpp     # 入口、初始化和任务创建
├── config/                           # 编译期配置及 PID 持久化
│   ├── board_config.h                # GPIO、I²C、ADC、外设采样周期
│   ├── motion_config.h               # 两轮几何、编码器、PID 默认值、控制周期
│   ├── network_config.h              # Wi-Fi、NVS 键、串口、端口、启动等待
│   ├── ros_config.h                  # ROS 节点、话题、服务、frame、发布周期
│   └── pid_config.h / pid_config.cpp # 速度 PID 的 NVS 读取和保存
├── core/system_globals.*             # flags / runtime / queues / control 共享状态
├── platform/board.*                  # 硬件对象及初始化
├── control/
│   ├── differential_kinematics.*     # 两轮差速正逆运动学，轮序为左、右
│   └── motion_controller.*           # PID、里程计、位置和相对运动控制
├── network/wifi_app.*                # Wi-Fi 连接及运行配置持久化
├── msg/                              # 任务间消息
└── tasks/
    ├── control/ / sensors/ / io/
    └── network/
        ├── microros/                 # task、runtime、state、transport、发布、订阅、服务
        ├── mavlink/                  # 共用协议处理、UDP 和 UART 任务
        └── provision/                # 配网 HTTP/DNS 服务、独立 HTML 页面
```

共享状态通过 `system_globals()` 访问，例如 `system_globals().queues.motion_cmd`、`system_globals().runtime.wifi_comm_mode`。主机信息的临界区锁仍保留。

## 常用配置位置

| 修改内容 | 文件 | 配置项 |
| --- | --- | --- |
| Wi-Fi 连接超时 | `main/config/network_config.h` | `kWifiConnectTimeoutMs`，默认 `15000`（15 秒） |
| micro-ROS UART 启动等待 | `main/config/network_config.h` | `kMicroRosUartStartupDelayMs`，默认 `2000`（2 秒） |
| Agent 默认地址和端口 | `main/config/network_config.h` | `kDefaultMicroRosAgentIp`、`kDefaultMicroRosAgentPort` |
| micro-ROS 串口波特率 | 网页“通信设置” | `microros_uart_baud_rate`，9600–5000000；仅修改此项无需重启，保存到 NVS |
| micro-ROS 默认 / MAVLink 串口波特率 | `main/config/network_config.h` | `kMicroRosUartBaudRate` / `kMavlinkUartBaudRate` |
| 雷达串口、自动识别和波特率 | `main/config/network_config.h` | `kLidarUartPort`、`kLidarBaudRate`（STL26）、`kCamsenseLidarBaudRate`、`kLidarProbePeriodMs`、`kLidarDisconnectTimeoutMs` |
| 电机、编码器、传感器引脚 | `main/config/board_config.h` | 对应的 `kMotor*`、`kEncoder*`、`kUltrasonic*` 等 |
| 轮径、轮距、编码器方向 | `main/config/motion_config.h` | `kWheelDiameterMm`、`kTrackWidthMm`、`kEncoderSigns` |
| 速度 PID 默认值 | `main/config/motion_config.h` | `kDefaultSpeedKp`、`kDefaultSpeedKi`、`kDefaultSpeedKd` |
| ROS 名称及发布周期 | `main/config/ros_config.h` | `kNodeName`、`k*Topic`、`k*Service`、`kPublishPeriodMs` |

修改编译期参数后需要重新编译和烧录。已保存的通信模式、Agent 地址、串口波特率和速度 PID 优先使用 NVS 中的值。micro-ROS 本地 UDP 端口可通过 `CONFIG_MICRO_ROS_LOCAL_PORT` 设置。

## micro-ROS Agent 与 ROS 域

在已加载 ROS 2 和 micro-ROS Agent 环境的上位机上，按固件当前的通信模式选择一组命令。串口示例中的 `/dev/ttyUSB0` 需替换为实际设备路径。

**默认 UART 模式**

```bash
export XRCE_DOMAIN_ID_OVERRIDE="${ROS_DOMAIN_ID:-0}"
ros2 run micro_ros_agent micro_ros_agent serial --dev /dev/ttyUSB0 -b 921600
```

**UDP 模式**

确认网页中配置的 Agent 地址指向上位机，端口与下方命令一致。

```bash
export XRCE_DOMAIN_ID_OVERRIDE="${ROS_DOMAIN_ID:-0}"
ros2 run micro_ros_agent micro_ros_agent udp4 --port 8888
```

连接后可在同一 ROS 域内运行 `ros2 topic hz /odom` 检查里程计发布频率。ESP32 每秒检查一次 XRCE 会话，连续三次无响应后重新创建节点、话题和服务。

固件使用保留值 255，需要支持域覆盖的 Agent。若由 systemd 或 Docker 启动，请让服务或容器与上位机 ROS 2 应用读取同一份持久化的 `ROS_DOMAIN_ID` 配置，例如 `42`。[Agent 域配置说明](https://micro-xrce-dds.docs.eprosima.com/en/stable/agent.html#domain-id)

## 构建与验证

目标芯片为 ESP32-S3，已在 ESP-IDF v5.5.3 环境中构建。在已加载 ESP-IDF 环境的终端中，从仓库根目录执行 `idf.py build`。应用固件为 `build/leap_ros_mcu_driver.bin`，合并镜像为 `build/merged-binary.bin`。

以下三组主机测试无需连接开发板。

```bash
# 两轮差速运动学
g++ -std=c++17 -Wall -Wextra -Werror -I main/config -I main/control \
    tests/differential_kinematics_test.cpp main/control/differential_kinematics.cpp \
    -o /tmp/leap_low_kinematics_test
/tmp/leap_low_kinematics_test

# 雷达解析、自动识别和断流恢复
bash tests/run_lidar_tests.sh

# micro-ROS 时间同步、重连和时钟跳变
cmake -S tests -B build/host-tests
cmake --build build/host-tests
ctest --test-dir build/host-tests --output-on-failure
```

上板验证应覆盖前进/后退/原地转向、手柄接管、四种通信模式、ROS 电池和超声波话题、两种雷达的自动识别及断流恢复，以及配网和 PID 保存重启。

## 协议说明

MAVLink 与 micro-ROS 的消息、话题和参数说明见 [doc/protocols.md](doc/protocols.md)。
