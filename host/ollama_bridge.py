#!/usr/bin/env python3
"""
ollama_bridge - let WSL use the Ollama server that runs on Windows.

Ollama for Windows listens on 127.0.0.1:11434, which WSL2 (NAT networking)
cannot reach. Run this script ON WINDOWS while you use the Ollama planner:

    python host\\ollama_bridge.py

It listens only on the Windows side of the WSL virtual network (the
"vEthernet (WSL)" adapter, e.g. 172.18.96.1), accepts connections only from
that same private subnet (i.e. from WSL), and relays them to 127.0.0.1:11434.
Nothing is exposed to Wi-Fi or other networks, and no system setting changes.
Stop it with Ctrl+C.

Standard library only.
"""
import argparse
import asyncio
import ipaddress
import subprocess


def wsl_adapter() -> ipaddress.IPv4Interface:
    """Address/prefix of the Windows side of the WSL virtual switch."""
    ps = ("Get-NetIPAddress -AddressFamily IPv4 | "
          "Where-Object { $_.InterfaceAlias -like 'vEthernet (WSL*' } | "
          "ForEach-Object { \"$($_.IPAddress)/$($_.PrefixLength)\" }")
    out = subprocess.run(["powershell", "-NoProfile", "-Command", ps],
                         capture_output=True, text=True, timeout=20).stdout.split()
    if not out:
        raise SystemExit("No 'vEthernet (WSL...)' adapter found. Is WSL running?")
    return ipaddress.IPv4Interface(out[0])


async def pipe(reader: asyncio.StreamReader, writer: asyncio.StreamWriter):
    try:
        while data := await reader.read(65536):
            writer.write(data)
            await writer.drain()
    except (ConnectionError, asyncio.CancelledError):
        pass
    finally:
        writer.close()


def make_handler(allowed: ipaddress.IPv4Network, upstream: tuple, verbose: bool):
    async def handle(c_reader, c_writer):
        peer = c_writer.get_extra_info("peername")[0]
        if ipaddress.IPv4Address(peer) not in allowed:
            print(f"refused connection from {peer} (not in {allowed})")
            c_writer.close()
            return
        try:
            u_reader, u_writer = await asyncio.open_connection(*upstream)
        except OSError as e:
            print(f"Ollama not reachable at {upstream[0]}:{upstream[1]}: {e}")
            c_writer.close()
            return
        if verbose:
            print(f"relay {peer} -> {upstream[0]}:{upstream[1]}")
        await asyncio.gather(pipe(c_reader, u_writer), pipe(u_reader, c_writer))
    return handle


async def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=11434, help="port to listen on (default 11434)")
    ap.add_argument("--upstream", default="127.0.0.1:11434", help="Ollama address on Windows")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()

    iface = wsl_adapter()
    host, port = args.upstream.rsplit(":", 1)
    server = await asyncio.start_server(make_handler(iface.network, (host, int(port)), args.verbose),
                                        host=str(iface.ip), port=args.port)
    print(f"Ollama bridge: {iface.ip}:{args.port} -> {args.upstream}  (only from {iface.network})")
    print(f"In WSL the planner finds it automatically (or set OLLAMA_HOST_URL=http://{iface.ip}:{args.port})")
    async with server:
        await server.serve_forever()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
