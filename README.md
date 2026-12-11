# rt_av_engine — Linux 实时音视频传输引擎（v2.0）

一个基于 **Linux 用户态 C / 现代 C++14 混合架构** 开发的实时音频传输引擎。采用 **TCP（`epoll`）控制信令 + UDP 实时媒体流** 分离架构，使用 **C++14** 重构线程安全环形 **Jitter Buffer（抖动缓冲区）** 与 `RAII` 资源管理，并新增 **`NACK` 丢包重传机制**，接入 **ALSA（`libasound`）** 实现低延迟边收边播。

> 当前版本：**`v2.0`（C++14 核心重构 + `RAII` 资源管理 + `NACK` 丢包重传抗弱网）**  
> 历史基线：**[`v1.0`](https://github.com/qq070203-glitch/rt_av_engine/releases/tag/v1.0)**（纯 C 闭环 + 环形 Jitter Buffer + ALSA）  
> 演进方向：**`v3.0`**（H.264 视频流 + 音画同步 + RTSP）

---

## 一、系统架构（v2.0 含 NACK 反馈闭环）

```mermaid
flowchart LR
    subgraph SRV["服务端 (server · C)"]
        WAV["WAV 音频文件 (48kHz / 16bit)"] --> READER["wav_reader (每 20ms 切一帧 1920B)"]
        READER --> HIST["64 格环形发送历史缓存 (seq % 64)"]
        HIST --> UDP_TX["UDP 发包器 (sendto + 12B 包头)"]
        EPOLL["TCP epoll 控制服务 (8888 端口)"] -.->|"收到 START 推流 / 收到 NACK 补发"| HIST
    end

    subgraph NET["网络传输层"]
        TCP_CH["TCP 信令通道 (START / OK / NACK / STOP)"]
        UDP_CH["UDP 媒体流 (12B packed 包头: seq + ts)"]
    end

    subgraph CLI["客户端 (client · C++14 双线程)"]
        CTRL["SocketGuard (RAII) + TCP NACK 发送"]
        RX["线程 1: std::thread UDP 收包 (unordered_set 去重发 NACK)"] --> JB["C++14 JitterBuffer (lock_guard / unique_lock / Lambda / std::move / PLC)"]
        JB --> PLAY["线程 2: ALSA 实时放音 / WAV 导出 (steady_clock 控速)"]
    end

    EPOLL <--> TCP_CH <--> CTRL
    UDP_TX --> UDP_CH --> RX

    classDef srv fill:#eff6ff,stroke:#3b82f6,color:#1e3a8a;
    classDef net fill:#fef3c7,stroke:#f59e0b,color:#78350f;
    classDef cli fill:#ecfdf5,stroke:#10b981,color:#065f46;
    class WAV,READER,HIST,UDP_TX,EPOLL srv;
    class TCP_CH,UDP_CH net;
    class CTRL,RX,JB,PLAY cli;
```

---

## 二、模块划分（底层 C + 上层 C++14 混合架构）

```mermaid
flowchart TB
    APP["app/ 主程序入口 (server_main.c [C] / client_main.cpp [C++14 + SocketGuard])"]

    TRANS["transport/ 传输层 (tcp_ctrl.c + udp_media.c · extern C)"]
    BUF["buffer/ 缓冲层 (jitter_buffer.hpp/.cpp · C++14 类封装 + 零拷贝 move)"]
    IO["io/ 输入输出层 (wav_reader.c + alsa_player.c · extern C)"]

    PROTO["protocol/ 协议层 (av_packet.h 12B媒体头 + ctrl_proto.h 信令常量)"]

    APP --> TRANS
    APP --> BUF
    APP --> IO
    TRANS --> PROTO
    BUF --> PROTO

    classDef top fill:#f3e8ff,stroke:#8b5cf6,color:#4c1d95;
    classDef mid fill:#eff6ff,stroke:#3b82f6,color:#1e3a8a;
    classDef base fill:#fef2f2,stroke:#ef4444,color:#7f1d1d;
    class APP top;
    class TRANS,BUF,IO mid;
    class PROTO base;
```

---

## 三、编译与运行

### 依赖环境（Ubuntu 22.04 / WSL2）
```bash
sudo apt install gcc g++ make libasound2-dev valgrind
```

### 编译
```bash
make clean && make
```

### 运行示例
1. **弱网模拟 + v2.0 NACK 抗丢包开启（推荐体验）**：
   ```bash
   # 终端 1
   ./server --chaos
   # 终端 2
   ./client --delay 100 --nack
   ```
2. **A/B 对比压测（关闭 vs 开启 NACK）**：
   ```bash
   ./client --delay 100 --no-nack --no-audio   # v1.0 基线对照
   ./client --delay 100 --nack --no-audio      # v2.0 开启 NACK 重传
   ```

---

## 四、量化实测数据与内存安全验证

### 1. v1.0 vs v2.0 弱网 A/B 对比（`--chaos`：5% 丢包 + 60/100ms 抖动，缓冲 `100ms`）

| 版本 / 模式 | NACK 重传数 | 正常播放帧 (`played_ok`) | 静音补帧 (`plc_silence`) | 有效播放率 |
| :--- | :---: | :---: | :---: | :---: |
| **`v1.0` 基线（`--no-nack`）** | 0 | 92 / 100 | 8 | **92.0%** |
| **`v2.0` 升级（`--nack`）** | 12 | **99 / 100** | **1** | **99.0%（静音中断减少 87.5%）** |

### 2. 不同 Jitter Buffer 缓冲深度压测（`v1.0` 基线对照）

| Jitter Buffer 缓冲深度 | 正常播放帧 (`played_ok`) | 静音补帧 (`plc_silence`) | 过迟丢弃 (`late_dropped`) | 结论 |
| :---: | :---: | :---: | :---: | :--- |
| **`40 ms`（2 帧）** | 87 / 100 | 13 | 8 | 延迟最低，但无法吸收 60~100ms 抖动 |
| **`100 ms`（5 帧）** | 92 / 100 | 8 | 3 | **实时交互最佳折中** |
| **`200 ms`（10 帧）** | **95 / 100** | **5** | **0** | 全部抖动乱序包 100% 救活 |

### 3. Valgrind 内存泄漏检测（v2.0 C++14 + NACK）
```text
valgrind --leak-check=full --show-leak-kinds=all ./client --delay 100 --nack --no-audio
== HEAP SUMMARY:
==     in use at exit: 0 bytes in 0 blocks
==   total heap usage: 126 allocs, 126 frees, 288,912 bytes allocated
== All heap blocks were freed -- no leaks are possible
== ERROR SUMMARY: 0 errors from 0 contexts
```

---

## 五、演进路线图（Roadmap）

- [x] **`v1.0`（已完成）**：纯 C 四层解耦 + TCP `epoll` + UDP 自定义包头 + 环形 `Jitter Buffer` + `ALSA` 放音 + 量化压测
- [x] **`v2.0`（已完成）**：`C++14` 重构核心引擎（`RAII` / `std::unique_lock` / `Lambda` / `std::move`）+ **`NACK` 丢包重传**（播放率 `92% → 99%`）+ `Valgrind` 0 泄漏
- [ ] **`v3.0`（规划中）**：接入 **V4L2 / FFmpeg + H.264** 视频流、基于 `timestamp` 的音画同步（A/V Sync）、标准 **RTP/RTCP** 与 **RTSP** 推拉流
