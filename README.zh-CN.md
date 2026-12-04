# ld-timewarp 简介（中文）

一个 `LD_PRELOAD` 小库：让某个 Linux 进程**对时间的感知**变快或变慢。

- `TIMEWARP_SCALE=10`：进程以为过了 1 秒，现实只过了约 0.1 秒
- `TIMEWARP_SCALE=0.5`：进程以为过了 1 秒，现实过了约 2 秒

原理：把「读时钟」和「Sleep/等待」按同一倍率一起缩放，进程内部时间线保持连续。

## 构建

```bash
make        # 生成 libtimewarp.so 和 examples/timesleep
make test   # 跑冒烟测试
```

需要 C 编译器和 glibc，目前只在 Linux x86_64 上测试过。

## 用法

```bash
# 直接注入
LD_PRELOAD=./libtimewarp.so TIMEWARP_SCALE=10 ./your_program

# 或用辅助脚本
./scripts/timewarp 10 -- ./your_program
./scripts/timewarp -r 10 -- ./your_program   # 连系统实时钟一起缩放
```

Demo（进程以为自己睡了 1 秒，现实只用了约 0.1 秒）：

```bash
LD_PRELOAD=./libtimewarp.so TIMEWARP_SCALE=10 ./examples/timesleep 100
```

## 环境变量

| 变量 | 含义 |
|---|---|
| `TIMEWARP_SCALE` | 初始倍率，默认 1.0；>1 加速，<1 减速；范围 0.01–1000 |
| `TIMEWARP_SCALE_REALTIME=1` | 连 `CLOCK_REALTIME` 一起缩放（默认关，见注意事项） |
| `TIMEWARP_CTL=/path/file` | 控制文件：运行时读它里面的数字作为新倍率（每 0.5 秒检查一次） |
| `TIMEWARP_LOG=/path/file` | 每个进程加载时写一行日志（pid/comm/倍率） |
| `TIMEWARP_SKIP_CHROMIUM=1` | 不缩放 Chromium/Electron 的 `--type=` 子进程 |

## 覆盖的接口

`clock_gettime`、`gettimeofday`、`time`、`nanosleep`、`clock_nanosleep`、
`sleep`、`usleep`、`poll`/`ppoll`、`epoll_wait`/`epoll_pwait`、
`select`/`pselect`、`timerfd_settime`、`pthread_cond_timedwait`、`sem_timedwait`。

## 注意事项

- **静态链接的程序无效**（Go/Rust-musl/静态二进制不经过动态链接器）
- 程序自己用 raw syscall / vDSO 内层直接读时钟的路径可能绕开拦截
- `TIMEWARP_SCALE_REALTIME=1` 会缩放墙钟时间，可能破坏 TLS 证书校验、请求签名、文件时间戳
- 高倍率可能触发目标程序自身的超时/重试假设，建议从小倍率开始试

## 许可

GPL-3.0-or-later，见 [LICENSE](LICENSE)。
