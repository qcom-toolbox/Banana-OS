# Networking, servers and remote desktop

Network cards, Wi-Fi, the SSH and web servers, RDP. Back to the [README](../README.md).

## Networking

IPv6 is optional and **off by default**. Settings > Network and `toggle6`
share the same saved switch; `toggle6 on` / `toggle6 off` set it explicitly.
With no argument, `toggle6` flips it. `ipv6` displays the current addresses,
router and DNS. Disabling IPv6 drops its queued packets and ends IPv6 TCP
sessions while IPv4 continues operating.

After rebuilding, test directly inside Banana OS:

```sh
selftest ipv6                  # no router/Internet needed; restores the toggle
ipv6                          # confirm its original on/off state
```

To test a real IPv6 network, enable it and wait for the router's SLAAC prefix:

```sh
toggle6 on
ipv6
nslookup -6 example.com
ping6 -c 2 example.com
curl -6 http://example.com/
selftest ipv6 example.com 80
```

HTTP/HTTPS clients (including Browser and SDK apps) accept bracketed IPv6
literals. By default they try IPv4, then IPv6 if enabled; `curl -4` / `-6`
and `wget -4` / `-6` force a family.

Programs have IPv6 sockets as on Linux (`kernel/usock.c`): TCP, UDP and
ICMPv6 echo (`ping -6`), `::ffff:a.b.c.d` for IPv4 over an IPv6 socket, and
`IPV6_V6ONLY`. A server that listens on `::` takes both families - `sshd` and
`httpd` do when IPv6 is on as they start; one that listens on `127.0.0.1` or
`::1` is only reached from this computer. With IPv6 off, `socket(AF_INET6)`
fails with `EAFNOSUPPORT`, which makes programs use IPv4. `getaddrinfo` asks
for IPv6 addresses only when the network gives this computer one that goes
further than its own link, and puts them first only when that is an Internet
address (2000::/3); name servers come from `/etc/resolv.conf`, else from the
network (`/proc/net/pnp`). `/proc/net/if_inet6` lists the addresses. The
firewall applies to both families.

Current limits: no IPv6 fragment reassembly, source fragmentation, or path-MTU
discovery. TCP uses a 1220-byte MSS and UDP allows 1232 data bytes so packets
fit the 1280-byte IPv6 minimum MTU. AAAA DNS uses an advertised IPv6 resolver
when available, or the configured IPv4 DNS server. The kernel's own resolver
does not ask again over TCP when a reply is cut short;
`getaddrinfo` does for IPv6 addresses. Local tests exercise packet validation,
checksums, transport data/close, and toggle restoration; optional host tests
require an actual IPv6 route.


Banana OS brings up the network card by itself at boot and configures it with **DHCP** in the background - by the time you're at the prompt, `ifconfig` usually already shows an address.

On the 64-bit system the DHCP client is a program, `dhcpc`, that `init` runs: `service dhcpc` shows it, `/var/log/dhcpc.log` says what it got and when, and `dhcpc=no` in `/etc/rc.conf` turns it off.

HTTP and TLS are a program too, `fetchd`: `curl`, `wget`, apps and the browser's tabs have what a server sends read by a process without rights, and so have DNS answers (`service fetchd`; `cryptotest` checks its ciphers). Without it (`doas service fetchd stop`) they say so.

```
ifconfig                              # interface, address, gateway, DNS, packet counters
ping -c 3 example.com                 # ICMP echo (Ctrl+C stops)
nslookup github.com                   # DNS lookup
curl http://example.com               # print a page
curl -L -o page.html https://github.com  # follow redirects, save to a file
curl -I https://example.com           # headers only
curl -v https://example.com           # show the connection, TLS cipher, request and response headers
wget https://raw.githubusercontent.com/nothings/stb/master/README.md   # download a file
netstat                               # TCP connections
arp                                   # ARP cache
dhcp                                  # back to DHCP / renew the lease
ifconfig eth0 192.168.1.50 netmask 255.255.255.0 gw 192.168.1.1 dns 1.1.1.1   # static setup
ifconfig reset                        # forget the saved settings
```

**The configuration is permanent:** `ifconfig <if> <ip> ...` (static), `ifconfig <if> up` (choose the interface) and `dhcp` save it in `/etc/network.conf`, and it is applied again at every boot - also when the saved interface is a USB adapter plugged in later. On an installed system (`install`, below) the file is written to the disk immediately; on the live CD it only lasts until you power off.

What's implemented, all from scratch:

| Layer | |
|---|---|
| NIC drivers | Intel 8254x "e1000" (DMA descriptor rings, IRQ wakeups), AMD PCnet (32-bit descriptor rings), virtio-net (legacy virtqueues), Realtek RTL8139, Realtek RTL8111/8168 (C+ descriptor rings), USB: Realtek RTL8152/8152B, CDC-ECM |
| Link | Ethernet II, ARP (cache, request queueing), loopback |
| Network | IPv4 (routing via default gateway, DF, no fragmentation), ICMP echo request/reply |
| Transport | UDP, TCP (client and server: 3-way handshake both ways with a listen backlog, sliding window, RTT-estimated retransmission timeout with backoff, fast retransmit, slow start/congestion avoidance, out-of-order reassembly, delayed ACKs, zero-window probing, orderly close) |
| Services | DHCP client (with lease renewal), DNS resolver (with CNAMEs + cache) |
| Security | TLS 1.3 client: X25519, TLS_AES_128_GCM_SHA256, TLS_CHACHA20_POLY1305_SHA256; X.509 certificates: RSA 2048-4096 (PKCS #1, PSS), ECDSA P-256, P-384 and P-521 |
| Application | HTTP/1.1 client: Content-Length, chunked encoding, redirects; HTTP server; SSH-2 server (Ed25519, curve25519, ChaCha20-Poly1305, AES-128-GCM) |

**Who an HTTPS server is** is checked: its certificates have to lead to an authority of Mozilla's list (`net/roots.c`), be of today, carry the server's name, and the server has to prove that it has their key. If one of these fails, nothing is sent, and the error says which. This is for the requests apps and the built-in browser make (`net/x509.c`); `curl`, `git`, Python and Ladybird check with OpenSSL and the same list. Whether a certificate was withdrawn since (CRL, OCSP) is not looked at.

- **A server of your own**: put its certificate, or your own authority's, in `/etc/trusted-certificates.pem` (PEM, one after the other): apps and the built-in browser then accept it. For `curl`, use `--cacert FILE`.
- **"today is ... to this computer: set its clock"**: a clock that is years behind makes every certificate look wrong; `ntp`, or `date -s`, sets it.

### QEMU

```bash
make run            # e1000 NIC on QEMU user-mode (NAT) networking, serial console on this terminal
make run-rtl8139    # same, with the RTL8139 card
# other cards: -nic user,model=pcnet  or  -nic user,model=virtio-net-pci
make run-headless   # no window: use Banana OS entirely through the serial console
```

or by hand:

```bash
qemu-system-i386 -cdrom Banana_OS.iso -m 256 -nic user,model=e1000
```

QEMU's user-mode networking gives the guest `10.0.2.15`, a gateway at `10.0.2.2` and DNS at `10.0.2.3` via DHCP, and NATs TCP/UDP to the real Internet. For **ping** to reach Internet hosts, QEMU forwards ICMP with unprivileged "ping sockets", which a Linux host has to allow (pinging `10.0.2.2` always works):

```bash
sudo sysctl -w net.ipv4.ping_group_range="0 2147483647"
# in an unprivileged LXC container the range must fit the container's ID map:  "0 65535"
```

For the guest to sit directly on your LAN instead of behind NAT, bridge it with a tap device (`make run-tap` expects `tap0` to exist and be part of a bridge).

### VirtualBox

Use the default network adapter: **Settings → Network → Adapter 1 → Attached to: NAT** (or *Bridged Adapter* to join your LAN), adapter type **Intel PRO/1000 MT Desktop (82540EM)**. The *Intel PRO/1000 T Server* and *MT Server* types work too; the PCnet and virtio adapters are not supported.

## The firewall

Off by default: *Settings > Firewall*, or `firewall on`. Turned on, nobody can connect to this computer or ping it, and what it starts itself works as before. Rules change that; **the first one that fits decides**, and what fits none goes by the defaults (in refused, out allowed).

```
firewall                                      # on or off, the rules with how often each was used, what was refused last
firewall allow tcp 22 from 192.168.1.0/24     # SSH, for the local network only
firewall limit tcp 22                         # SSH for everybody, six connections in 30 seconds from one address
firewall allow udp 5000-5010
firewall deny out to 203.0.113.7              # an address this computer may not reach
firewall deny out app java                    # a program that may not use the network
firewall insert 1 deny in from 192.168.1.66   # before the others
firewall delete 2                             # by its number, or by its words: firewall delete limit tcp 22
firewall default out deny                     # only what a rule allows may go out
firewall ping on                              # answer pings
firewall log                                  # everything it remembers refusing (the last 32, with counts)
firewall reset                                # off, without rules
```

A rule is `allow|deny|limit [in|out] [tcp|udp|ping] [PORT[-PORT]] [from|to ADDRESS[/BITS]] [app NAME|PATH]`, `in` when it does not say; addresses are IPv4 or IPv6. At most 64.

- **Connections, not packets.** A connection that was let in or started here goes on, whatever the rules become. Over UDP, whoever was asked may answer for three minutes.
- **Refused from outside** means no answer at all: a scan sees neither open nor closed ports. **Refused going out**, the program is told at once ("Permission denied").
- **Programs** are known by the file that runs, not by the name they give themselves. An `allow` by name fits only installed programs, so a copy elsewhere under the same name does not pass.
- DHCP always passes, or there would be no address.
- The rules are in `/etc/firewall.conf`, one order a line, read at start and by `firewall reload`. Changing them takes an administrator.
- Turned on over SSH, it warns if no new session could come in.

The 32-bit system has the same rules and `firewall` command.

## Servers: SSH and web

### SSH (`sshd`, `ssh`)

On the 64-bit system the SSH server and client are **OpenSSH 10.6p2** (`ports/openssh`, package `openssh`), running in ring 3:

```
passwd                 # choose the password of `banana` - it is the SSH login
sshd start             # listen on port 22 (sshd start 2222 for another port)
sshd enable            # ...and start it at every boot
sshd                   # status: port, host key fingerprint, log
sshd stop
```

Then, from another computer: `ssh banana@<address shown by ifconfig>`. You get a normal Banana OS shell; `ssh banana@10.0.2.15 "ls /etc; uname"` runs one command. `scp` and `sftp` work, and so do keys: put your public key in `~/.ssh/authorized_keys`.

- `sshd` is OpenSSH's own daemon, started by the kernel as root and supervised (`kernel/svc.c`); each connection runs in `sshd-session` and its unprivileged half in `sshd-auth` as user `sshd`. Settings: `/etc/ssh/sshd_config` (made from `/apps/openssh/sshd_config` on first start: password and key logins, root only with a key), log: `/var/log/sshd.log`.
- Ed25519, RSA and ECDSA keys, with OpenSSL's libcrypto (`ports/openssl`, `/lib/libcrypto.so.3`, one copy for all programs). The server's own key is Ed25519 (`/etc/ssh/ssh_host_ed25519_key`); add others with `ssh-keygen` and a `HostKey` line in `/etc/ssh/sshd_config`.
- The host key is `/etc/ssh/ssh_host_ed25519_key`, made on first start. The old kernel server's key is converted to it, so its fingerprint stays the same.
- Passwords are checked against Banana OS's `/etc/shadow` (OpenSSH asks the kernel). `passwd -d` removes a password (password logins refused).
- The client side: `ssh`, `scp`, `sftp`, `ssh-keygen`, `ssh-keyscan`, `ssh-agent`, `ssh-add` in `/bin`.

The 32-bit system keeps the kernel's own SSH server (password login, no scp/sftp).

### Web server (`httpd`)

On the 64-bit system the web server is **Apache httpd 2.4.72** (`ports/apache2`, package `apache2`), running in ring 3 as user `www-data`:

```
httpd start            # port 80 (httpd start 8080 for another port)
httpd enable           # ...and at every boot
httpd                  # status and the last requests
httpd stop
echo "<h1>Hello</h1>" > /var/www/index.html
```

Open `http://<address>/`. Files under `/var/www` are served with their content type, a folder without `index.html` gets a listing, and the usual Apache directives work in `/etc/apache2/httpd.conf` (made from `/apps/apache2/httpd.conf` on first start; `.htaccess` files are off; most modules are compiled in - virtual hosts, `mod_rewrite`, `mod_proxy`, WebDAV... - though only static files are tested so far). Logs: `/var/log/apache2/access.log` and `error.log`. A new, empty `/var/www` gets a welcome page.

Built with the prefork MPM and modules compiled in (no `LoadModule`); no TLS (`mod_ssl`) or PHP yet: `.php` files are refused rather than sent as text.

The 32-bit system keeps the kernel's own web server, with its small PHP interpreter.

**On the internet**: `httpd expose [port]` asks your router, over UPnP, to forward a public port (80 by default) to the web server, and prints the public address (`http://<public ip>:<port>/`); `httpd unexpose` removes the forwarding. It needs a router with UPnP turned on and Banana OS on that router's LAN (bridged networking in a VM); behind QEMU's NAT or a carrier-grade NAT it says so. Anything in `/var/www` is then readable by anyone.

In **QEMU's user-mode network** (the default `make run`), the guest is behind QEMU's NAT, so forward ports to reach the servers from your computer:

```bash
qemu-system-i386 -cdrom Banana_OS.iso -m 256 -nic user,model=e1000,hostfwd=tcp::2222-:22,hostfwd=tcp::8080-:80
ssh -p 2222 banana@localhost        # and http://localhost:8080/
```

With a bridged network (VirtualBox "Bridged Adapter", QEMU tap) the machine has its own address on your LAN - no forwarding needed.

## Remote Desktop (RDP)

Banana OS speaks the Remote Desktop Protocol both ways. Both halves are off by default and are turned on from *Settings > Startup* or the shell, like `sshd`. On the 64-bit system both are **FreeRDP** 3 (`ports/freerdp`, on OpenSSL 3.5), running in ring 3; the 32-bit system keeps its own smaller implementation, built into the kernel (TLS 1.2 only, uncompressed bitmaps).

### Server (`rdpd`) - connect *to* Banana OS

```
rdpd start             # listen on port 3389 (rdpd start 4000 for another port)
rdpd enable            # ...and start it at every boot
rdpd                   # status, certificate fingerprint
rdpd stop
```

Then from another machine open a Remote Desktop client and connect to Banana OS's address - Windows' **Remote Desktop Connection** (`mstsc`), the **Microsoft Remote Desktop** apps (Mac, iOS, Android), or **FreeRDP** (`xfreerdp /v:<address> /u:banana`). You see the Banana OS desktop; your keyboard and mouse drive it.

- **Log in** as the user logged in on the desktop, with that user's password (the one `passwd` sets, the same one SSH uses). Any other user is turned away. A user with no password gets in with an empty one, as at the desktop's own login.
- **Transport is TLS.** On the first start FreeRDP makes an RSA key and a self-signed certificate (it takes a moment) and keeps them in `/etc/rdp/shadow/` (the key readable by root only). `mstsc` warns once about the self-signed certificate; its fingerprint is what `rdpd` prints.
- It is FreeRDP's **shadow server** with a Banana OS backend: it reads the screen about 16 times a second and sends what changed, compressed with whatever codec the client takes (RemoteFX, the graphics pipeline, planar...). It runs as root (reading the screen and putting in keys and mouse events are root's), its log is `/var/log/rdpd.log`.

### Client (`rdp`) - connect *from* Banana OS

```
rdp 192.168.1.50            # asks for the password (blank = none), opens a window
rdp -u admin server.lan     # a user name
rdp -u admin -d WORK host:3390
rdp /v:host /u:admin /gfx   # any FreeRDP option (rdp /help lists them)
rdp -F host                 # in front of the terminal: FreeRDP's own prompts
```

`rdp` is FreeRDP's client in a Banana OS window: it asks for the password without showing it, then goes on in the background while its window is open. While the window has the focus your keyboard (exact scancodes) and mouse go to it. It connects to Windows, **xrdp**, **FreeRDP** or another Banana OS, with NLA (CredSSP), TLS or RDP security, and every codec FreeRDP has. No user given: yours. A server's certificate is trusted the first time and remembered (`~/.config/freerdp/`); if it later changes, `rdp` refuses to connect (`rdp -F` asks instead), and `/cert:ignore` skips the check. Run it from the desktop (`startx`), since it opens a window.

Over QEMU's NAT, the host is `10.0.2.2` from inside Banana OS, so `rdp 10.0.2.2` reaches an RDP server on your computer.
