# rt_av_engine — Linux 实时音视频传输引擎（v3.0）

一个基于 **Linux 用户态 C / 现代 C++14 混合架构** 开发的双流实时音视频传输引擎。采用 **TCP（`epoll`）控制信令 + UDP 双流媒体传输** 分离架构，集成 **`libopus` 低延迟音频编解码**、**H.264 `FU-A` 视频分片重组**、**C++14 线程安全 `Jitter Buffer` + `NACK` 丢包重传**、**以音频为主时钟的音画同步（A/V Sync）**，以及 **ALSA（`libasound`）** 实时播音。

> 当前版本：**`v3.0`（Opus 音频压缩 + H.264 FU-A 视频分片 + 音画同步三线程引擎）**  
> 演进历史：**[`v1.0`](https://github.com/qq070203-glitch/rt_av_engine/releases/tag/v1.0)**（纯 C 闭环） → **[`v2.0`](https://github.com/qq070203-glitch/rt_av_engine/releases/tag/v2.0)**（C++14 + NACK 重传） → **[`v3.0`](https://github.com/qq070203-glitch/rt_av_engine/releases/tag/v3.0)**（Opus + 视频分片 + 音画同步）

---

## 一、系统架构（v3.0 双流 + 三线程 + 音画同步）

```mermaid
flowchart LR
    subgraph SRV["服务端 (server · C)"]
        WAV["WAV 音频 (48kHz)"] --> OPUS_E["Opus 编码器 (32kbps, 省 95.6% 带宽)"]
        OPUS_E --> HIST["64 格环形历史缓存 (NACK 补发)"]
        VID["H.264 I/P 帧生成"] --> FUA["FU-A 分片器 (<=1200B/片防 IP 分片)"]
        EPOLL["TCP epoll 控制服务 (8888)"] -.->|"START / NACK"| HIST
    end

    subgraph NET["网络传输层"]
        TCP_CH["TCP 信令通道 (START / OK / NACK / STOP)"]
        UDP_CH["UDP 双流通道 (Audio Opus + Video H.264 FU-A)"]
    end

    subgraph CLI["客户端 (client · C++14 三线程引擎)"]
        RX["线程 1: UDP 解复用收包 + NACK 去重"] -->|"Audio"| JB["JitterBuffer (O(1) 重排 + std::move)"]
        RX -->|"Video"| VA["VideoAssembler (FU-A 帧重组 + 超时清理)"]
        JB -->|"音频主时钟 audio_clock_ms"| PLAY["主线程: Opus 解码/PLC + ALSA 放音"]
        VA -->|"对比音频主时钟"| SYNC["线程 2: 音画同步渲染 (等/播/丢帧, diff=0.4ms)"]
        PLAY -.->|"更新主时钟"| SYNC
    end

    EPOLL <--> TCP_CH <--> RX
    HIST --> UDP_CH
    FUA --> UDP_CH
    UDP_CH --> RX

    classDef srv fill:#eff6ff,stroke:#3b82f6,color:#1e3a8a;
    classDef net fill:#fef3c7,stroke:#f59e0b,color:#78350f;
    classDef cli fill:#ecfdf5,stroke:#10b981,color:#065f46;
    class WAV,OPUS_E,HIST,VID,FUA,EPOLL srv;
    class TCP_CH,UDP_CH net;
    class RX,JB,VA,PLAY,SYNC cli;
```

---

## 二、模块划分（底层 C + 上层 C++14 混合架构）

```mermaid
flowchart TB
    APP["app/ 主程序入口 (server_main.c [C] / client_main.cpp [C++14 三线程 + SocketGuard])"]

    TRANS["transport/ 传输层 (tcp_ctrl.c + udp_media.c · extern C)"]
    BUF["buffer/ 缓冲与重组层 (jitter_buffer.cpp + video_assembler.cpp · C++14)"]
    IO["io/ 编解码与声卡层 (opus_codec.c + wav_reader.c + alsa_player.c · extern C)"]

    PROTO["protocol/ 协议层 (av_packet.h 12B媒体头 + 8B VideoFragHeader + ctrl_proto.h)"]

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
sudo apt install gcc g++ make libasound2-dev libopus-dev valgrind
```

### 编译
```bash
make clean && make
```

### 运行示例
1. **v3.0 完整双流 + 弱网模拟（Opus + NACK + H.264 FU-A + A/V Sync）**：
   ```bash
   # 终端 1
   ./server --chaos
   # 终端 2
   ./client --codec opus --delay 100 --nack
   ```
2. **PCM vs Opus 带宽与性能对比**：
   ```bash
   ./client --codec pcm --delay 100 --no-audio
   ./client --codec opus --delay 100 --no-audio
   ```

---

## 四、量化实测数据与内存安全验证

### 1. PCM vs Opus 音频编码压缩对比（2 秒 48kHz / 16-bit / 单声道）

| 音频编码 | 原始体积 | 网络传输体积 | 带宽节省率 | 平均单帧编码耗时 | 平均单帧解码耗时 |
| :---: | :---: | :---: | :---: | :---: | :---: |
| **`PCM`（无压缩）** | 192,000 B | 192,000 B | 0.0% | 0.0 us | 0.0 us |
| **`Opus`（32 kbps）** | 192,000 B | **8,469 B** | **95.6%** | **146.1 us** | **34.1 us** |

### 2. v3.0 弱网双流压测（`--chaos`：5% 音频丢包 + 60/100ms 抖动 + H.264 FU-A 视频）

| 指标类别 | 实测结果 |
| :--- | :--- |
| **音频传输（Opus + NACK）** | `played_ok = 99 / 100`、`plc = 1`、`nack_sent = 12`（对比 `v1.0` 无 NACK 的 92.0%，有效播放率提升至 **99.0%**） |
| **视频分片重组（H.264 FU-A）** | 50 帧（含 5 个 4KB I 帧拆成 4 片/帧）共 `110` 个分片，**`assembled = 50 / 50`**、`incomplete = 0` |
| **音画同步（Audio Master）** | `rendered = 50 / 50`、`dropped = 0`，**平均音画同步误差 `avg_av_diff = 0.4 ms`** |

### 3. Valgrind 内存泄漏检测（v3.0 全链路）
```text
valgrind --leak-check=full --show-leak-kinds=all ./client --codec opus --delay 100 --nack --no-audio
== HEAP SUMMARY:
==     in use at exit: 0 bytes in 0 blocks
==   total heap usage: 449 allocs, 449 frees, 275,869 bytes allocated
== All heap blocks were freed -- no leaks are possible
== ERROR SUMMARY: 0 errors from 0 contexts
```

---

## 五、版本演进总览

- [x] **`v1.0`**：纯 C 四层解耦 + TCP `epoll` + UDP 自定义包头 + 环形 `Jitter Buffer` + `ALSA` 放音 + 量化压测
- [x] **`v2.0`**：`C++14` 重构核心引擎（`RAII` / `std::unique_lock` / `Lambda` / `std::move`）+ `NACK` 丢包重传（播放率 `92% → 99%`）
- [x] **`v3.0`**：`libopus` 实测压缩 **95.6%** + `H.264 FU-A` 视频分片重组 + 以音频为主时钟的 `A/V Sync`（平均误差 **0.4ms**）+ `Valgrind` 0 泄漏
