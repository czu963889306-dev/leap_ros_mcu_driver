# leap_ros_mcu_driver MAVLink 与 micro-ROS 协议说明

软件版本：`v2.2`

本文档说明 `leap_ros_mcu_driver` 固件提供的网络与串口通信协议。

## 运行模式

固件同一时间只启用一种通信模式：

| 模式 | 运行值 | 默认 |
| --- | --- | --- |
| micro-ROS | `micro_ros` | 是 |
| micro-ROS UART | `microros_uart` | 否 |
| MAVLink UDP | `mavlink_udp` | 否 |
| MAVLink UART | `uart_mavlink` | 否 |

通信模式保存在 NVS 的运行配置中，可通过网页配置页面修改。默认 micro-ROS agent 地址为 `192.168.31.214:8888`。

## 单位约定

| 数据 | 内部单位 | MAVLink 单位 | ROS 单位 |
| --- | --- | --- | --- |
| 线性位置 | mm | m | m |
| 线速度 | mm/s | m/s | m/s |
| 航向角 / 角速度 | rad / rad/s | rad / rad/s | rad / rad/s |
| IMU 加速度 | g | `SCALED_IMU` 中为 mg，ROS 中为 m/s^2 | m/s^2 |
| IMU 陀螺仪 | deg/s | rad/s 或 mrad/s | rad/s |
| 雷达距离 | mm | `OBSTACLE_DISTANCE` 中为 cm | m |
| 电池电压 | V | mV | V |

## micro-ROS

`micro_ros` 模式使用 Wi-Fi UDP；`microros_uart` 模式使用与 MAVLink UART 相同的 UART0，不依赖 Wi-Fi 连接。UART 参数为 GPIO43 (TX)、GPIO44 (RX)、默认 921600 波特率（网页可修改，范围 9600–5000000）、8N1、无硬件流控。进入 UART 模式后固件默认等待系统启动 8 秒，再建立 micro-ROS 会话，无需额外握手；串口接收数据按二进制 XRCE-DDS 帧处理，不打印接收内容。

`micro_ros` 传输方式为基于 Wi-Fi 的自定义 UDP；`microros_uart` 传输方式为 UART0 自定义串口传输。

| 项目 | 值 |
| --- | --- |
| 节点名称 | `leap_ros` |
| 本地 UDP 端口 | `CONFIG_MICRO_ROS_LOCAL_PORT`，默认 `8888` |
| Agent 地址 | 运行时 `g_microros_agent_ip:g_microros_agent_port`，默认 `192.168.31.214:8888` |
| 定时器周期 | 20 ms |

### 订阅话题

| 话题 | 类型 | QoS | 映射 |
| --- | --- | --- | --- |
| `/cmd_vel` | `geometry_msgs/msg/Twist` | sensor data | `linear.x/y` 由 m/s 转为目标 `vx/vy`，单位 mm/s；`angular.z` 转为目标 `wz`，单位 rad/s |
| `/host_info` | `std_msgs/msg/String` | sensor data | 目标主机信息：`hostname=<name> ip=<ipv4>` 或 `hostname=<name> hostip=<ipv4>` |

收到 `/cmd_vel` 后会向 `q_motion_cmd` 写入速度指令，将控制来源标记为 micro-ROS，并清除 `g_emergency_stop`。

### I²C 手柄控制

固件以 20 Hz 轮询地址 `0x50` 的 I²C 手柄。有效摇杆输入进入独立的手动控制通道，使用与 `/cmd_vel` 相同的速度语义，不会覆盖导航命令：

| 手柄输入 | 控制量 | 最大值 |
| --- | --- | --- |
| 左摇杆 Y | 前后线速度 `linear.x` | `300 mm/s`（等价于 `0.3 m/s`） |
| 右摇杆 X | 转向角速度 `angular.z` | `2.5 rad/s` |

摇杆死区为 12（原始范围 `-127..127`）。摇杆离开死区时手柄临时接管底盘；回到死区、断连或数据帧无效时，仅释放手动接管，不发送零速 `/cmd_vel`，随后继续执行最近一次导航指令。

### 时间戳同步

UDP 和 UART 模式均与 micro-ROS Agent 同步时间。首次同步超时为 1000 ms；失败后每隔 1 秒重试，成功后每 5 秒重新同步。运行时同步的超时为 50 ms。

当前会话同步成功后才发布 `/odom`、`/imu`、`/scan`、`/battery_state` 和 `/ultrasonic`。刷新失败时继续使用最近一次成功校准的时间，超过 30 秒失效后暂停发布；主机时钟向后调整时，暂停至校准时间超过上一条时间戳。`/wifi_config`、订阅和服务继续运行，重建会话时重新同步。

`header.stamp` 使用 Agent 主机系统时间对应的发布时刻，精度为毫秒；当前传感器队列不包含采样时间，且此机制不使用 ROS 仿真时间 `/clock`。

可在主机上运行回归测试：

```bash
cmake -S tests -B /tmp/leap-time-sync-tests
cmake --build /tmp/leap-time-sync-tests
ctest --test-dir /tmp/leap-time-sync-tests --output-on-failure
```

### 发布话题

| 话题 | 类型 | 频率 | 坐标系 | 说明 |
| --- | --- | --- | --- | --- |
| `/odom` | `nav_msgs/msg/Odometry` | 50 Hz | `odom`，子坐标系 `base_link` | 来自运动状态的位置与速度 |
| `/imu` | `sensor_msgs/msg/Imu` | 50 Hz | `imu_link` | 四元数、陀螺仪、加速度 |
| `/scan` | `sensor_msgs/msg/LaserScan` | 10 Hz | `laser_frame` | 360 个点，角度增量 1 度，范围 0.02-12.0 m |
| `/battery_state` | `sensor_msgs/msg/BatteryState` | 10 Hz | `battery` | 电压与电量百分比；锂电池，放电状态 |
| `/ultrasonic` | `sensor_msgs/msg/Range` | 10 Hz | `ultrasonic_link` | HC-SR04 超声波距离，单位 m |
| `/wifi_config` | `std_msgs/msg/String` | 1 Hz | 无 | 已保存的 STA 凭据 JSON：`{"ssid":"<name>","password":"<password>"}` |

雷达在 UART1（RX GPIO41）自动识别 STL26（230400 波特率）与欢创 Camsense（115200 波特率）。每种波特率探测 1.5 秒，收到 3 个有效协议帧后锁定；连续 2 秒无有效帧则清空旧扫描并重新探测。

STL26 不加角度偏置，欢创使用 18.5° 偏置，两种雷达采用相同方向镜像，无扇区屏蔽和额外的 10 cm 近距过滤。整圈按 0–359° 的 360 个方向保存同角度最近的有效距离，避免超过 500 个采样点时丢失后续角度。无有效回波的方向仍为 0。

`/battery_state` 字段：

| 字段 | 值 |
| --- | --- |
| `voltage` | 实测电池电压，单位 V |
| `percentage` | `0.0` 到 `1.0` |
| `power_supply_status` | `DISCHARGING` |
| `power_supply_health` | `GOOD` |
| `power_supply_technology` | `LIPO` |
| `present` | `true` |
| `temperature/current/charge/capacity/design_capacity` | `NaN` |

## MAVLink UDP

传输方式：绑定到 `14550` 端口的 UDP socket。

| 项目 | 值 |
| --- | --- |
| 本地端口 | `14550` |
| 初始目标 | 广播地址 `255.255.255.255:14550` |
| 已连接目标 | 第一个发送 MAVLink 数据的地址 |
| System ID | `1` |
| Component ID | `1` |
| 主循环周期 | 20 ms |
| 车辆类型 | `MAV_TYPE_GROUND_ROVER` |
| Autopilot | `MAV_AUTOPILOT_GENERIC` |

## MAVLink UART

传输方式：`UART0`，波特率 `230400`，8N1。运行日志与 MAVLink UART 共用 UART0 串口。

| 项目 | 值 |
| --- | --- |
| TX 引脚 | GPIO43 |
| RX 引脚 | GPIO44 |
| 日志端口 | 共用 UART0 |
| System ID | `1` |
| Component ID | `1` |
| 主循环周期 | 20 ms |

## MAVLink 消息

### 接收消息

| 消息 | 作用 |
| --- | --- |
| `SET_POSITION_TARGET_LOCAL_NED` | 启用 x/y/yaw 字段时作为位置指令；启用 vx/vy/yaw_rate 字段时作为速度指令 |
| `COMMAND_LONG` | 处理解锁/上锁、里程计复位、舵机、直接轮速、相对运动和 PID 更新指令 |
| `PARAM_REQUEST_READ` | 返回单个 PID 参数 |
| `PARAM_REQUEST_LIST` | 返回全部 PID 参数 |
| `PARAM_SET` | 更新单个 PID 参数并返回新值 |

### 服务

| 服务 | 作用 |
| --- | --- |
| `/set_speed_pid` | 设置速度 PID 的 `kp/ki/kd`，并写入 NVS |
| `/get_speed_pid` | 获取当前速度 PID 参数 |

### COMMAND_LONG 指令

| 指令 | 参数 | 结果 |
| --- | --- | --- |
| `MAV_CMD_COMPONENT_ARM_DISARM` | `param1 < 0.5`：停止；否则清除急停 | `ACCEPTED` |
| `MAV_CMD_PREFLIGHT_SET_SENSOR_OFFSETS` | 无 | 复位里程计 |
| `MAV_CMD_DO_SET_SERVO` | `param2`：舵机角度 | 写入 `q_servo_cmd` |
| `MAV_CMD_DO_SET_ACTUATOR` | `param1`：左轮目标，`param2`：右轮目标 | 轮速模式 |
| `MAV_CMD_USER_2` | `param1`：相对距离，`param2`：相对航向角 | 相对运动模式 |
| `MAV_CMD_USER_4` | `param1`：PID 目标，`param2`：kp，`param3`：ki，`param4`：kd | 更新速度或位置 PID |

自定义指令 ID：

| 名称 | 值 | 含义 |
| --- | --- | --- |
| `MATURO_MAV_CMD_MOVE_RELATIVE` | `MAV_CMD_USER_2` | 相对运动 |
| `MATURO_MAV_CMD_SET_PID` | `MAV_CMD_USER_4` | 设置 PID 参数 |

PID 目标值：

| 值 | 目标 |
| --- | --- |
| `1` | 速度 PID |
| `2` | 位置 PID |

### 参数

MAVLink 参数协议暴露以下参数：

| 参数 | 类型 | 含义 |
| --- | --- | --- |
| `SPD_KP` | `MAV_PARAM_TYPE_REAL32` | 速度 PID kp |
| `SPD_KI` | `MAV_PARAM_TYPE_REAL32` | 速度 PID ki |
| `SPD_KD` | `MAV_PARAM_TYPE_REAL32` | 速度 PID kd |
| `POS_KP` | `MAV_PARAM_TYPE_REAL32` | 位置 PID kp |
| `POS_KI` | `MAV_PARAM_TYPE_REAL32` | 位置 PID ki |
| `POS_KD` | `MAV_PARAM_TYPE_REAL32` | 位置 PID kd |

### 发布消息

有对应源数据时每 20 ms 发布：

| 消息 | 内容 |
| --- | --- |
| `ATTITUDE` | roll/pitch/yaw 与陀螺仪，单位 rad |
| `ATTITUDE_QUATERNION` | 四元数与陀螺仪，单位 rad/s |
| `SCALED_IMU` | 加速度单位 mg，陀螺仪单位 mrad/s，磁力计为 0 |
| `ODOMETRY` | 本地 FLU 位姿与机体 FRD 速度 |

每 100 ms 发布：

| 消息 | 内容 |
| --- | --- |
| `DISTANCE_SENSOR` | 超声波距离，2-400 cm |
| `DEBUG` | index `1`，运动忙状态以 `0.0` 或 `1.0` 表示 |
| `RAW_RPM` | index `0`：左轮 RPM；index `1`：右轮 RPM |

每完成一帧雷达扫描后发布：

| 消息 | 内容 |
| --- | --- |
| `OBSTACLE_DISTANCE` | 360 度雷达扫描拆分为 5 个数据包；每包 72 个 1 度 bin，`angle_offset` 分别为 `0/72/144/216/288` 度 |

每 1 s 发布：

| 消息 | 内容 |
| --- | --- |
| `HEARTBEAT` | 地面车心跳 |
| `ONBOARD_COMPUTER_STATUS` | 堆内存、Flash、Wi-Fi 链路估计、有效时的板载温度 |
| `SYS_STATUS` | 电池电压，单位 mV；剩余电量百分比 |
| `BATTERY_STATUS` | 锂电池电压与剩余电量百分比 |

首次看到 MAVLink 客户端后发布一次：

| 消息 | 内容 |
| --- | --- |
| `COMPONENT_INFORMATION_BASIC` | vendor `Maturo`，model `Driver`，software `v2.2`，hardware `ESP32`，serial 为设备名 |

MAVLink 发布行为遵循当前启用的通信模式和对应传输方式。

### 电池上报

电池状态基于 GPIO3 ADC 采样：

| 字段 | 值 |
| --- | --- |
| 满电电压 | `8.4 V` |
| 空电估计电压 | `6.0 V` |
| 分压比 | `8.4 / 2.6857` |
| 百分比 | 根据 6.0 V 到 8.4 V 线性估算 |

MAVLink 电池字段：

| 消息 | 字段 | 值 |
| --- | --- | --- |
| `SYS_STATUS` | `voltage_battery` | 电池电压，单位 mV；无效时为 `UINT16_MAX` |
| `SYS_STATUS` | `current_battery` | `-1`，表示未知 |
| `SYS_STATUS` | `battery_remaining` | `0..100`，无效时为 `-1` |
| `BATTERY_STATUS` | `battery_function` | `MAV_BATTERY_FUNCTION_ALL` |
| `BATTERY_STATUS` | `type` | `MAV_BATTERY_TYPE_LIPO` |
| `BATTERY_STATUS` | `voltages[0]` | 电池电压，单位 mV |
| `BATTERY_STATUS` | `current_battery/current_consumed/energy_consumed` | `-1`，表示未知 |
| `BATTERY_STATUS` | `charge_state` | 正常；低电量为 <=20%；严重低电量为 <=10% |

## 模式切换说明

只有当前启用的模式会发送通信数据：

| 当前模式 | 行为 |
| --- | --- |
| `micro_ros` | 创建并运行 micro-ROS 实体；MAVLink UDP 和 MAVLink UART 不发布、不接收 |
| `mavlink_udp` | MAVLink UDP 任务接收和发布；micro-ROS 与 MAVLink UART 不工作 |
| `uart_mavlink` | MAVLink UART 任务接收和发布；micro-ROS 与 MAVLink UDP 不工作 |

网页运行配置会将通信模式、micro-ROS agent 地址和 micro-ROS UART 波特率保存到 NVS，重启后仍然生效。仅修改 UART 波特率时无需重启，micro-ROS 任务会重建串口会话；Agent 必须使用相同的波特率。通信模式或 Agent 地址/端口变更仍会触发设备重启。

### 网页运行配置接口

`GET /api/status` 的 `runtime.microros_uart_baud_rate` 返回当前配置的波特率（不表示 Agent 已连接）。`POST /api/runtime-config` 接收 `application/x-www-form-urlencoded`，例如当前已处于 `microros_uart` 模式且 Agent 地址、端口未变时：

```text
comm_mode=microros_uart&microros_agent_ip=192.168.31.214&microros_agent_port=8888&microros_uart_baud_rate=460800
```

成功返回 `{"ok":true,"restart":false}`；若同时修改模式或 Agent 地址/端口则返回 `{"ok":true,"restart":true}`。波特率必须是 9600–5000000 的十进制整数，非法值返回 HTTP 400 且不保存。旧客户端省略 `microros_uart_baud_rate` 时保留原值。该值保存在 NVS 的 `runtime_cfg/uros_baud`（u32）；旧配置没有该键或值超出范围时使用编译期默认值 `921600`。UART 驱动初始化失败时，通信任务保留目标配置并重试。

## BOOT 键回到配网模式

运行时长按 BOOT 键约 3 秒会清除已保存的 Wi-Fi STA 配置，状态灯进入快闪。松开 BOOT 键后设备会重启，并进入 Wi-Fi 配网模式。
