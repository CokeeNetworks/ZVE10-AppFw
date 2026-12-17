#!/usr/bin/env python3
"""cam.py — 通过 agent_v14 的 TCP 7777 通道操作相机（毫秒级，无需 USB）

协议（长度前缀，避免空格换行被相机截断）：
  "RUN <n>\n"  + n 字节命令           → "OUT <m>\n" + m 字节输出
  "PULL <n>\n" + n 字节路径           → "DATA <m>\n" + m 字节
  "PUSH <n>\n" + n 字节 "路径\0数据"  → "OK\n" / "ERR ...\n"
  "PING\n"                            → "PONG\n"

用法:
  ./cam.py run "id"
  ./cam.py run "/bin/busybox ls -la /log"
  ./cam.py pull /log/zve10_agent.log --out agent.log
  ./cam.py put /log/wbi.img --file nflasha5.img     # 新: 流式大文件上传(无 16MB 限制)
  ./cam.py get /log/wbi.img --out x.img [--offset N --length M]  # 新: 流式大文件下载
  ./cam.py wr /dev/nflasha5 --offset 0 --file wbi.img            # 新: 按偏移直接写设备
  ./cam.py size /log/wbi.img
  ./cam.py sync
  ./cam.py ping
"""
import argparse, os, socket, sys

def conn(ip, port, timeout=15):
    s = socket.create_connection((ip, port), timeout=timeout)
    s.settimeout(timeout)
    return s

def read_exact(s, n):
    b = b""
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c: raise EOFError("连接中断")
        b += c
    return b

def read_line(s):
    b = b""
    while not b.endswith(b"\n"):
        c = s.recv(1)
        if not c: raise EOFError("连接中断")
        b += c
    return b

def cmd_run(s, command):
    data = command.encode() if isinstance(command, str) else command
    s.sendall(b"RUN %d\n" % len(data) + data)
    hdr = read_line(s).decode(errors="replace").strip()
    if not hdr.startswith("OUT "):
        return None, hdr
    n = int(hdr[4:])
    return read_exact(s, n), hdr

def cmd_pull(s, path):
    p = path.encode()
    s.sendall(b"PULL %d\n" % len(p) + p)
    hdr = read_line(s).decode(errors="replace").strip()
    if not hdr.startswith("DATA "):
        return None, hdr
    n = int(hdr[5:])
    return read_exact(s, n), hdr

def cmd_push(s, path, data):
    """PUSH <n>\n + "path\0data"  → "OK" / "ERR ..." """
    p = path.encode()
    blob = p + b"\0" + data
    s.sendall(b"PUSH %d\n" % len(blob) + blob)
    return read_line(s).decode(errors="replace").strip()

def _send_file(s, f, size):
    left = size
    while left > 0:
        chunk = f.read(min(left, 262144))
        if not chunk:
            raise EOFError("本地文件提前结束")
        s.sendall(chunk)
        left -= len(chunk)

def cmd_put(s, path, f, size):
    """PUT <total>\n + path\0 + data → OK / ERR"""
    p = path.encode()
    s.sendall(b"PUT %d\n" % (len(p) + 1 + size) + p + b"\0")
    _send_file(s, f, size)
    return read_line(s).decode(errors="replace").strip()

def cmd_get(s, path, offset, length):
    """GET <off> <len> <path>\n → DATA <n>\n + n 字节"""
    off = 0 if offset is None else offset
    ln = 0 if length is None else length
    s.sendall(("GET %d %d %s\n" % (off, ln, path)).encode())
    hdr = read_line(s).decode(errors="replace").strip()
    if not hdr.startswith("DATA "):
        return None, hdr
    return int(hdr[5:]), hdr

def cmd_wr(s, path, offset, f, size):
    p = path.encode()
    s.sendall(("WR %d %d\n" % (offset, size)).encode() + p + b"\0")
    _send_file(s, f, size)
    return read_line(s).decode(errors="replace").strip()

def cmd_size(s, path):
    s.sendall(("SIZE %s\n" % path).encode())
    return read_line(s).decode(errors="replace").strip()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("action", choices=("ping","run","pull","push","put","get","wr","size","sync"))
    ap.add_argument("arg", nargs="?", default="")
    ap.add_argument("--ip", default=os.environ.get("CAM_IP", ""), help="相机 IP（或用环境变量 CAM_IP）")
    ap.add_argument("--port", type=int, default=7777)
    ap.add_argument("--out", help="pull 时保存到本地文件")
    ap.add_argument("--file", help="push/put/wr 时的本地源文件")
    ap.add_argument("--offset", type=int, default=0, help="get/wr 的偏移")
    ap.add_argument("--length", type=int, default=0, help="get 的长度，0=到文件尾")
    a = ap.parse_args()
    if not a.ip:
        print("错误：需要 --ip 或环境变量 CAM_IP", file=sys.stderr)
        print("  例：CAM_IP=192.168.1.100 ./cam.py ping", file=sys.stderr)
        sys.exit(2)

    try:
        s = conn(a.ip, a.port)
        if a.action == "ping":
            s.sendall(b"PING\n")
            print(read_line(s).decode().strip())
        elif a.action == "run":
            body, hdr = cmd_run(s, a.arg)
            if body is None:
                print("错误:", hdr); return 1
            print(body.decode("utf-8", errors="replace"), end="")
        elif a.action == "pull":
            body, hdr = cmd_pull(s, a.arg)
            if body is None:
                print("错误:", hdr); return 1
            if a.out:
                open(a.out,"wb").write(body)
                print("已保存 %s (%d B)" % (a.out, len(body)))
            else:
                sys.stdout.buffer.write(body)
        elif a.action == "push":
            if not a.file:
                print("push 需要 --file", file=sys.stderr); return 1
            data = open(a.file, "rb").read()
            print(cmd_push(s, a.arg, data))
        elif a.action == "put":
            if not a.file:
                print("put 需要 --file", file=sys.stderr); return 1
            size = os.path.getsize(a.file)
            with open(a.file, "rb") as f:
                print(cmd_put(s, a.arg, f, size))
        elif a.action == "get":
            length = a.length
            if length == 0:
                sz = cmd_size(s, a.arg)
                if not sz.startswith("SIZE "):
                    print("错误:", sz); return 1
                length = max(0, int(sz.split()[1]) - a.offset)
            n, hdr = cmd_get(s, a.arg, a.offset, length)
            if n is None:
                print("错误:", hdr); return 1
            if a.out:
                with open(a.out, "wb") as f:
                    left = n
                    while left > 0:
                        chunk = s.recv(min(left, 262144))
                        if not chunk: raise EOFError("连接中断")
                        f.write(chunk); left -= len(chunk)
                print("已保存 %s (%d B)" % (a.out, n))
            else:
                sys.stdout.buffer.write(read_exact(s, n))
        elif a.action == "wr":
            if not a.file:
                print("wr 需要 --file", file=sys.stderr); return 1
            size = os.path.getsize(a.file)
            with open(a.file, "rb") as f:
                print(cmd_wr(s, a.arg, a.offset, f, size))
        elif a.action == "size":
            if not a.arg:
                print("size 需要路径", file=sys.stderr); return 1
            print(cmd_size(s, a.arg))
        elif a.action == "sync":
            s.sendall(b"SYNC\n")
            print(read_line(s).decode(errors="replace").strip())
        s.close()
        return 0
    except Exception as e:
        print("失败:", type(e).__name__, e, file=sys.stderr)
        return 2

if __name__ == "__main__":
    sys.exit(main())
