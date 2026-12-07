import argparse
import json
import socket
import time


def connect(path, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        connection = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        connection.settimeout(1)
        try:
            connection.connect(path)
            return connection
        except OSError:
            connection.close()
            time.sleep(0.25)
    raise TimeoutError(f"Timed out connecting to {path}")


def read_json_line(connection):
    data = bytearray()
    while b"\n" not in data:
        chunk = connection.recv(65536)
        if not chunk:
            raise ConnectionError("Socket closed before a complete JSON response")
        data.extend(chunk)
    line = bytes(data).split(b"\n", 1)[0].lstrip(b"\xff").strip()
    return json.loads(line)


def qga_call(connection, command, arguments=None):
    request = {"execute": command}
    if arguments is not None:
        request["arguments"] = arguments
    connection.sendall((json.dumps(request, separators=(",", ":")) + "\r\n").encode())
    response = read_json_line(connection)
    if "error" in response:
        raise RuntimeError(f"{command} failed: {response['error']}")
    return response.get("return")


def qmp_connect(path, timeout):
    connection = connect(path, timeout)
    stream = connection.makefile("rwb", buffering=0)
    json.loads(stream.readline())
    qmp_call(stream, "qmp_capabilities", 1)
    return connection, stream


def qmp_call(stream, command, command_id):
    stream.write((json.dumps({"execute": command, "id": command_id}) + "\r\n").encode())
    while True:
        response = json.loads(stream.readline())
        if response.get("id") == command_id:
            if "error" in response:
                raise RuntimeError(f"QMP {command} failed: {response['error']}")
            return response.get("return")


def qga_sync(path, timeout, sync_id):
    connection = connect(path, timeout)
    connection.settimeout(timeout)
    connection.sendall(b"\xff" + json.dumps({
        "execute": "guest-sync-delimited",
        "arguments": {"id": sync_id},
    }, separators=(",", ":")).encode() + b"\r\n")
    response = read_json_line(connection)
    if response.get("return") != sync_id:
        connection.close()
        raise RuntimeError(f"Unexpected sync response: {response}")
    return connection


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--qga-socket", required=True)
    parser.add_argument("--qmp-socket", required=True)
    parser.add_argument("--timeout", type=float, default=30)
    args = parser.parse_args()
    if args.timeout <= 0 or args.timeout > 30:
        parser.error("--timeout must be in (0, 30]")

    qmp, qmp_stream = qmp_connect(args.qmp_socket, args.timeout)
    qga = qga_sync(args.qga_socket, args.timeout, 8675309)
    if qga_call(qga, "guest-ping") != {}:
        raise RuntimeError("guest-ping returned an unexpected result")
    info = qga_call(qga, "guest-info")
    commands = {item["name"] for item in info["supported_commands"] if item["enabled"]}
    required = {"guest-ping", "guest-info", "guest-network-get-interfaces", "guest-shutdown"}
    if not required.issubset(commands):
        raise RuntimeError(f"Missing enabled QGA commands: {sorted(required - commands)}")
    interfaces = qga_call(qga, "guest-network-get-interfaces")
    if not interfaces:
        raise RuntimeError("guest-network-get-interfaces returned no interfaces")
    print(json.dumps({"guest-info": info, "interfaces": interfaces}, indent=2))

    qga.sendall(b'{"execute":"guest-shutdown","arguments":{"mode":"reboot"}}\r\n')
    qga.close()
    deadline = time.monotonic() + args.timeout
    while time.monotonic() < deadline:
        event = json.loads(qmp_stream.readline())
        if event.get("event") == "RESET" and event.get("data", {}).get("guest") is True:
            print(json.dumps({"guest-reset": event}, indent=2))
            break
    else:
        raise TimeoutError("No guest initiated QMP RESET event was observed")

    restarted = qga_sync(args.qga_socket, args.timeout, 8675310)
    if qga_call(restarted, "guest-ping") != {}:
        raise RuntimeError("guest-ping failed after reboot")
    restarted.close()
    status = qmp_call(qmp_stream, "query-status", 2).get("status")
    if status != "running":
        raise RuntimeError(f"VM is not running after reboot: {status}")
    print(json.dumps({"post-reboot-ping": "PASS", "qmp-status": status}))
    qmp.close()


if __name__ == "__main__":
    main()
