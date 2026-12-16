"""Find the ESP8266 flow clients (Wi-Fi) and WT32 gateways (Ethernet) on the LAN.

Broadcasts "BBPL_DISCOVER" to UDP 4211 on every local network and lists the
devices that answer.  Run:  python find_flow_clients.py
Then open each IP to set a static address: flow client "/" page, WT32 "/settings".
"""
import socket, time

PORT, ROUNDS, WAIT_S = 4211, 3, 1.5

def local_ips():
    ips = {a[4][0] for a in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)}
    return sorted(ip for ip in ips if not ip.startswith(("127.", "169.254.")))

found = {}
socks = []
for ip in local_ips():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    s.bind((ip, 0))              # send out of this network card
    s.settimeout(0.2)
    # ponytail: assumes /24 networks; 255.255.255.255 covers the others
    socks.append((s, [ip.rsplit(".", 1)[0] + ".255", "255.255.255.255"]))

for _ in range(ROUNDS):          # a sleeping ESP can miss one broadcast
    for s, targets in socks:
        for t in targets:
            try: s.sendto(b"BBPL_DISCOVER", (t, PORT))
            except OSError: pass
    end = time.time() + WAIT_S
    while time.time() < end:
        for s, _ in socks:
            try:
                data, (ip, _) = s.recvfrom(128)
                found[ip] = data.decode(errors="replace").split(",")
            except (socket.timeout, OSError):
                pass

if not found:
    print("No flow clients answered (same Wi-Fi? firewall allowing Python?)")
for ip, f in sorted(found.items(), key=lambda x: x[1][0]):
    name, mac, src = (f + ["?", "?"])[:3]
    print(f"{name:<14} http://{ip:<16} {mac}  {src}")
