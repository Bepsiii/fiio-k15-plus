#!/usr/bin/env python3
"""Minimal pure-Python ADB client for FiiO K15 over TCP port 5555.

Usage:
  K15_HOST=192.168.x.x python tools/k15adb.py shell "<cmd>"
  K15_HOST=192.168.x.x python tools/k15adb.py push <local> <remote>
  K15_HOST=192.168.x.x python tools/k15adb.py pull <remote> <local>
"""
import argparse
import os
import sys
from pathlib import Path


def connect(host: str, port: int, key_path: Path):
    try:
        from adb_shell.adb_device import AdbDeviceTcp
        from adb_shell.auth.keygen import keygen
        from adb_shell.auth.sign_pythonrsa import PythonRSASigner
    except ImportError:
        sys.exit("Missing dependency: run 'pip install -r tools/requirements.txt'")

    if not host:
        sys.exit("Missing K15 IP address: set K15_HOST env var or pass --host <ip>")

    if not key_path.exists():
        key_path.parent.mkdir(parents=True, exist_ok=True)
        keygen(str(key_path))

    signer = PythonRSASigner(Path(str(key_path) + ".pub").read_text(), key_path.read_text())
    dev = AdbDeviceTcp(host, port, default_transport_timeout_s=10)
    dev.connect(rsa_keys=[signer], auth_timeout_s=30)
    return dev


def main():
    p = argparse.ArgumentParser(description="Pure-Python ADB helper for FiiO K15")
    p.add_argument("--host", default=os.environ.get("K15_HOST", ""), help="K15 IP address (or set K15_HOST)")
    p.add_argument("--port", type=int, default=int(os.environ.get("K15_PORT", "5555")), help="ADB TCP port (default 5555)")
    p.add_argument("--key", default=os.environ.get("ADB_KEY", str(Path(__file__).resolve().parent.parent / ".adbkey")),
                   help="Path to ADB RSA key (created automatically if missing)")
    sub = p.add_subparsers(dest="cmd", required=True)

    p_sh = sub.add_parser("shell", help="Run shell command on K15")
    p_sh.add_argument("command", nargs="?", default="id")

    p_push = sub.add_parser("push", help="Push local file to K15")
    p_push.add_argument("local")
    p_push.add_argument("remote")

    p_pull = sub.add_parser("pull", help="Pull file from K15")
    p_pull.add_argument("remote")
    p_pull.add_argument("local")

    args = p.parse_args()
    dev = connect(args.host, args.port, Path(args.key))
    try:
        if args.cmd == "shell":
            out = dev.shell(args.command, timeout_s=60, read_timeout_s=60)
            sys.stdout.write(out)
        elif args.cmd == "push":
            dev.push(args.local, args.remote)
            print(f"pushed {args.local} -> {args.remote}")
        elif args.cmd == "pull":
            dev.pull(args.remote, args.local)
            print(f"pulled {args.remote} -> {args.local}")
    finally:
        dev.close()


if __name__ == "__main__":
    main()
