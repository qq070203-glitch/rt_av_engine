# rt_av_engine — Linux 实时音视频传输引擎（v1.0）

一个基于 **Linux 用户态 C 语言** 开发的轻量级实时音频传输引擎。采用 **TCP（`epoll`）控制信令 + UDP 实时媒体流** 的标准流媒体分离架构，手写线程安全环形 **Jitter Buffer（抖动缓冲区）** 实现乱序重排与丢包隐藏（PLC），并接入 **ALSA（`libasound`）** 实现低延迟边收边播。

> 当前版本：**`v1.0`（实时音频传输闭环 + 抗弱网 Jitter Buffer + 量化压测）**  
> 架构按 `protocol / transport / buffer / io` 四层解耦设计，支持平滑演进至 `v2.0`（RTP/RTCP、NACK/FEC、动态 Jitter Buffer、C++11/14）与 `v3.0`（H.264 视频流 + 音画同步 + RTSP）。

---

## 一、系统架构

```mermaid
flowchart LR
    subgraph SRV["服务端 (server)"]
        WAV["WAV 音频文件 (48kHz / 16bit)"] --> READER["wav_reader (每 20ms 切一帧 1920B)"]
        READER --> UDP_TX["UDP 发包器 (sendto + 12B 包头)"]
        EPOLL["TCP epoll 控制服务 (8888 端口)"] -.->|"收到 START 后触发推流"| READER
    end

    subgraph NET["网络传输层"]
        TCP_CH["TCP 控制信令 (4B 大端长度头防粘包)"]
        UDP_CH["UDP 媒体流 (12B packed 包头: seq + ts)"]
    end

    subgraph CLI["客户端 (client · 生产者-消费者双线程)"]
        CTRL["TCP 握手 (START / OK / STOP)"]
        RX["线程 1: UDP 收包 (生产者)"] --> JB["Jitter Buffer (64 格环形重排 + 锁/条件变量 + PLC 补静音)"]
        JB --> PLAY["线程 2: ALSA 实时放音 / WAV 导出 (消费者)"]
    end

    EPOLL <--> TCP_CH <--> CTRL
    UDP_TX --> UDP_CH --> RX

    classDef srv fill:#eff6ff,stroke:#3b82f6,color:#1e3a8a;
    classDef net fill:#fef3c7,stroke:#f59e0b,color:#78350f;
    classDef cli fill:#ecfdf5,stroke:#10b981,color:#065f46;
    class WAV,READER,UDP_TX,EPOLL srv;
    class TCP_CH,UDP_CH net;
    class CTRL,RX,JB,PLAY cli;
```

---

## 二、模块划分（4 层解耦）

```mermaid
flowchart TB
    APP["app/ 主程序入口 (server_main.c / client_main.c)"]

    TRANS["transport/ 传输层 (tcp_ctrl.c + udp_media.c)"]
    BUF["buffer/ 缓冲层 (jitter_buffer.c: O(1) 环形重排 + PLC)"]
    IO["io/ 输入输出层 (wav_reader.c + alsa_player.c)"]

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
sudo apt install gcc make libasound2-dev valgrind
```

### 编译
```bash
make clean && make
```

### 运行示例
1. **正常模式（终端 1 启动服务端，终端 2 启动客户端实时放音）**：
   ```bash
   ./server
   ./client --delay 100
   ```
2. **弱网模拟模式（5% 丢包 + 60~100ms 随机抖动）**：
   ```bash
   ./server --chaos
   ./client --delay 100 --out received_out.wav
   ```
   - `--delay <ms>`：设置 Jitter Buffer 初始缓冲深度（默认 `100` ms）
   - `--out <file>`：同时导出接收处理后的 WAV 文件用于波形/听感对比
   - `--no-audio`：关闭 ALSA 声卡输出，用于无声卡环境压测或 Valgrind 内存检测

---

## 四、量化实测数据与内存安全验证

### 1. 弱网抗抖动压测（`--chaos`：5% 丢包 + 60ms / 100ms 随机抖动，共 100 帧）

| Jitter Buffer 缓冲深度 | 正常播放帧 (`played_ok`) | 静音补帧 (`plc_silence`) | 过迟丢弃 (`late_dropped`) | ALSA 欠载 (`underruns`) | 结论 |
| :---: | :---: | :---: | :---: | :---: | :--- |
| **`40 ms`（2 帧）** | 87 / 100 | 13 | 8 | 0 | 延迟最低，但无法吸收 60~100ms 抖动 |
| **`100 ms`（5 帧）** | 92 / 100 | 8 | 3 | 0 | **实时交互最佳折中**（兼顾低延迟与抗抖动） |
| **`200 ms`（10 帧）** | **95 / 100** | **5** | **0** | 0 | 全部抖动乱序包 100% 救活，仅 5 帧真丢包补静音 |

### 2. Valgrind 内存泄漏检测
```text
valgrind --leak-check=full --show-leak-kinds=all ./client --delay 100 --no-audio
== HEAP SUMMARY:
==     in use at exit: 0 bytes in 0 blocks
==   total heap usage: 2 allocs, 2 frees, 4,384 bytes allocated
== All heap blocks were freed -- no leaks are possible
== ERROR SUMMARY: 0 errors from 0 contexts
```

---

## 五、演进路线图（Roadmap）

- [x] **`v1.0`（已完成）**：TCP `epoll` 信令 + UDP 自定义包头 + 环形 `Jitter Buffer` + `ALSA` 实时播音 + 弱网量化压测 + `Valgrind` 0 泄漏
- [ ] **`v2.0`（进阶抗弱网）**：升级标准 **RTP / RTCP**（计算实时 RTT 与丢包率）、加入 **NACK 重传 / FEC 前向纠错**、自适应动态 Jitter Buffer、上层演进为 **C++11/14**
- [ ] **`v3.0`（完整音视频引擎）**：接入 **V4L2 / FFmpeg + H.264** 视频流、基于 `timestamp` 的音画同步（A/V Sync）、支持标准 **RTSP** 推拉流
