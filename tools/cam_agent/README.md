# ZV-E10 相机端 Agent（LD_PRELOAD 网络命令通道）

`zve10_agent.so` 是一个 18 KB 的 `LD_PRELOAD` 库：注入索尼 ZV-E10 相机后，
构造函数 fork 出独立 daemon，监听 **TCP 7777**，提供 shell 命令通道，
不需要 USB 线、不需要服务模式。相机连上热点后，`cam.py` 毫秒级跑命令/传文件。

> 该目录整理自本地 `oss/tools/payload/` 与 `oss/docs/` 中所有 agent 相关资料，
> 归并到 appFw 仓库统一维护。

## 目录结构

| 路径 | 说明 |
|---|---|
| `agent.c` | 当前生产版 agent 源码（`zve10_agent.so`, 18,344 B） |
| `Makefile` | 交叉编译（`arm-buildroot-linux-gnueabihf-gcc -shared -fPIC -O2`） |
| `SAFETY.md` / `LICENSE` | 安全约束与许可证 |
| `prebuilt/zve10_agent.so` | 当前生产版预编译库（sha256 `9f200250ff750df1f0a11a5c6068b032f2688557c8afdd12c6586da69acf6755`） |
| `client/cam.py` | 客户端：ping / run / pull / push（`python3 cam.py --ip <IP> ...`） |
| `client/camrun.py` | 在 /tmp 满时改用 /log 暂存的 RUN 包装器 |
| `helpers/set_agent_preload.py` | 用 Sony `change_mode.sh` 写 `/setting/mode/preload`（Boot 预加载路径） |
| `helpers/agent_cmd.py` | 通过 USB 服务模式（054c:0d95）一次性发命令的备用通道 |
| `legacy/` | 历史版本（agent_v14/agent_b/agent_soft 源码与 .so、`repair_agent.py` FAT 簇链修复） |
| `diagnostics/payload_diag_agent.c|.so` | 诊断 payload：检查 /log 里 agent 文件是否存在/可读 |
| `docs/` | agent 链排查、使用说明、属性 API 记录 |

## 部署

1. 把 `prebuilt/zve10_agent.so` 推到相机（经现有通道或 `client/cam.py push`）到 `/etc/zve10_agent.so`（旧版本存在 `/log/agent_v14.so`）。
2. 写 `/etc/ld.so.preload`（**只写存在的库**）：

   ```
   /etc/zve10_agent.so
   ```

   历史教训：`/etc/ld.so.preload` 里写过 `/usr/lib/sdload.so`，但机器内并没有这个
   文件，每次 ld.so 都报 `object '/usr/lib/sdload.so' ... cannot be preloaded: ignored`。
   已把该行删掉（2026-12-17）。不要在 preload 里留不存在的库。

3. 重启相机，`python3 client/cam.py --ip <IP> ping` 应返回 `PONG`。

### 另一条加载路径：/setting/mode/preload

bootin.elf 还读 `/setting/mode/preload`（boot 时 LD_PRELOAD，值需要以
`/usr/tool/libefence.so` 这类白名单调试库开头）。`helpers/set_agent_preload.py`
会用 Sony 自己的 `change_mode.sh` 写
`/setting/mode/preload = /usr/tool/libefence.so:/log/agent_v14.so`。

## 客户端用法

```bash
python3 client/cam.py --ip 192.168.122.1 ping
python3 client/cam.py --ip 192.168.122.1 run "cat /proc/mounts"
python3 client/cam.py --ip 192.168.122.1 pull /log/astra/boot.log --out boot.log
python3 client/cam.py --ip 192.168.122.1 push /tmp/x.so --file ./x.so   # 先给远程路径
```

协议：`PING` / `RUN <n>` / `PULL <n>` / `PUSH <n>`（长度前缀，二进制安全）。
`PUSH` 有 8 KB 上限，大文件需分块（`busybox base64 -d` 追加）。

## 注意

- 构造函数里**禁止** `pthread_create`（ld.so 初始化阶段会死锁）、
  **禁止** `dl_iterate_phdr`（回调 NULL 段错误 → 无限重启）。
- 单实例锁：`AF_UNIX` 抽象命名空间 `@zve10_agent_v14`。
- 相机 busybox 缺 `head/tail/find` 等 applet，命令里尽量用 `/bin/busybox <applet>`。
- `/tmp` (nflasha10) 极小，写文件用 `/log`。
