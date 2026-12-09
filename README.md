# leap_ros_mcu_driver

软件版本：`v2.2`

`leap_ros_mcu_driver` 是 Leap_ROS 底盘的 ESP32-S3 下位机驱动固件，用于电机控制、里程计、IMU、雷达、超声波、电池状态、状态灯和外设数据采集。固件支持 micro-ROS 与 MAVLink 通信模式，并提供 Wi-Fi 配网页用于运行参数配置。

## v2.2 功能

- 支持自动识别 LD STL26 和欢创 Camsense 雷达，断流后自动重新探测。
- STL26 使用零角度偏置，两种雷达采用相同的角度镜像，输出完整 360° 扫描。
- micro-ROS 定期校准时间，同步失败时重试，避免发布未同步的传感器时间戳。
- 工程及生成固件统一命名为 `leap_ros_mcu_driver`。

- 支持通过服务通讯修改速度 PID 参数，并提供获取 PID 参数服务。
- 支持独立 HC-SR04 超声波传感器，TRIG 使用 `GPIO21`，ECHO 使用 `GPIO47`。
- micro-ROS 通过 `/ultrasonic` 话题发布超声波距离数据。
- 支持 MAVLink UDP、MAVLink UART 与 micro-ROS 通信模式切换。
- 支持 micro-ROS UART 模式：复用 MAVLink UART 的 UART0，默认 921600 波特率，可通过网页在线修改并断电保存，默认启动等待 8 秒后连接 Agent。
- 支持长按 BOOT 键清除 Wi-Fi 配置，并重启回到配网模式。
- 接入 I²C 手柄控制：左摇杆 Y 控制前后，右摇杆 X 控制转向；断连后自动发送零速指令。

## 底盘参数

- 两轮差速底盘：轮径 `65 mm`、轮距 `131.7 mm`、每圈编码器计数 `4680`，集中在 `main/config/motion_config.h`。
- 雷达在 UART1、RX GPIO41 自动识别 LD STL26（230400 波特率）或欢创 Camsense（115200 波特率）。STL26 不加角度偏置，欢创保留 18.5° 偏置，两种雷达均采用相同的角度镜像并开放完整 360°。支持电池 ADC、HC-SR04、单舵机、I²C 手柄和四种通信模式。
- 目录组织参考 `leap_ros_four`；硬件参数和协议保持本工程配置，不包含机械臂运动学、机械臂任务或机械臂 ROS 接口。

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
        └── provision/                # 任务入口、HTTP/DNS、独立 HTML 页面
```

共享状态通过 `system_globals()` 访问，例如 `system_globals().queues.motion_cmd`、`system_globals().runtime.wifi_comm_mode`。主机信息的临界区锁仍保留。

## 常用配置位置

| 修改内容 | 文件 | 配置项 |
| --- | --- | --- |
| micro-ROS UART 启动等待 | `main/config/network_config.h` | `kMicroRosUartStartupDelayMs`，默认 `8000`；设为 `10000` 即等待 10 秒 |
| Agent 默认地址和端口 | `main/config/network_config.h` | `kDefaultMicroRosAgentIp`、`kDefaultMicroRosAgentPort` |
| micro-ROS 串口波特率 | 网页“通信设置” | `microros_uart_baud_rate`，9600–5000000；仅修改此项无需重启，保存到 NVS |
| micro-ROS 默认 / MAVLink 串口波特率 | `main/config/network_config.h` | `kMicroRosUartBaudRate` / `kMavlinkUartBaudRate` |
| 雷达串口、自动识别和波特率 | `main/config/network_config.h` | `kLidarUartPort`、`kLidarBaudRate`（STL26）、`kCamsenseLidarBaudRate`、`kLidarProbePeriodMs`、`kLidarDisconnectTimeoutMs` |
| 电机、编码器、传感器引脚 | `main/config/board_config.h` | 对应的 `kMotor*`、`kEncoder*`、`kUltrasonic*` 等 |
| 轮径、轮距、编码器方向 | `main/config/motion_config.h` | `kWheelDiameterMm`、`kTrackWidthMm`、`kEncoderSigns` |
| 速度 PID 默认值 | `main/config/motion_config.h` | `kDefaultSpeedKp`、`kDefaultSpeedKi`、`kDefaultSpeedKd` |
| ROS 名称及发布周期 | `main/config/ros_config.h` | `kNodeName`、`k*Topic`、`k*Service`、`kPublishPeriodMs` |

默认通信模式为 micro-ROS UART，默认波特率为 `921600`。启动等待只作用于 micro-ROS UART 模式，从通信任务启动时开始计时。编译期参数修改后需要重新编译、烧录。已保存的 Wi-Fi、通信模式、Agent 地址、micro-ROS UART 波特率和速度 PID 仍优先使用 NVS 配置；micro-ROS 本地 UDP 端口继续支持 `CONFIG_MICRO_ROS_LOCAL_PORT`。

在网页“通信设置”中修改 micro-ROS UART 波特率并保存。仅修改波特率时，固件会释放当前 micro-ROS 会话，等待串口发送完成，再使用新波特率重新连接，无需重启；同时修改通信模式或 Agent 地址/端口则仍会重启。上位机 Agent 的串口波特率必须同步修改，否则会持续等待连接。其他通信模式只保存此项，待进入 micro-ROS UART 模式后使用。首次升级时若 NVS 没有该配置，使用默认 `921600`。

ESP32 每秒检查一次当前 XRCE 会话，连续三次无响应后释放并重新创建节点、话题和服务。上位机更换 ROS 域时，在 Agent 启动脚本中从当前 `ROS_DOMAIN_ID` 取值。例如 UDP 模式可以这样启动：

```bash
export XRCE_DOMAIN_ID_OVERRIDE="${ROS_DOMAIN_ID:-0}"
exec ros2 run micro_ros_agent micro_ros_agent udp4 --port 8888
```

UART 模式沿用现有的串口启动命令，在它前面执行同一行 `export`。固件使用保留值 255，需要支持域覆盖的 Agent。若由 systemd 或 Docker 启动，请让服务或容器与上位机 ROS 2 应用读取同一份持久化的 `ROS_DOMAIN_ID` 配置，例如 `42`。[Agent 域配置说明](https://micro-xrce-dds.docs.eprosima.com/en/stable/agent.html#domain-id)

## 构建与验证

在已加载 ESP-IDF 环境的终端中执行 `idf.py build`。固件为 `build/leap_ros_mcu_driver.bin`，整包为 `build/merged-binary.bin`。

两轮运动学可在主机上独立验证，无需连接开发板：

```bash
g++ -std=c++17 -Wall -Wextra -Werror -I main/config -I main/control \
    tests/differential_kinematics_test.cpp main/control/differential_kinematics.cpp \
    -o /tmp/leap_low_kinematics_test
/tmp/leap_low_kinematics_test
```

雷达解析与自动识别可执行 `bash tests/run_lidar_tests.sh` 在主机验证，覆盖 STL26 全 360°、高密度扫描、近距与空回波、错帧、欢创解析、自动识别和断流重探测。

上板验证应覆盖前进/后退/原地转向、手柄接管、四种通信模式、ROS 电池和超声波话题、两种雷达的自动识别及断流恢复，以及配网和 PID 保存重启。

## 协议说明

MAVLink 与 micro-ROS 的消息、话题和参数说明见 [doc/protocols.md](doc/protocols.md)。
