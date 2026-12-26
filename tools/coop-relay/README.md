# coop-relay

Relay server for the JA2 1.13 campaign co-op. Host and players connect *out* to the relay, so nobody has to open
or forward a port at home. The relay forwards the game's datagrams between them without reading them; by default
it also helps them connect directly and then only stays as the fallback.

Small on purpose: one UDP port, one thread, no files written, about 800 lines of Rust plus tests. Wire format and
limits: [PROTOCOL.md](PROTOCOL.md).

## Build

```
cargo build --release        # -> target/release/coop-relay
cargo test
```

Dependencies (pinned in `Cargo.lock`): `hmac` and `sha2` (RustCrypto) for cookies and the access key, `getrandom`
for the secret and room codes. `cargo tree` lists them all.

## Run

```
coop-relay                                   # 0.0.0.0:60014, no access key
coop-relay --bind [::]:60014                 # IPv6 too
coop-relay --key-file /etc/coop-relay.key    # only players with the key
coop-relay --help
```

Open UDP port 60014 in the firewall. Log lines go to stderr: rooms opened and closed, players joining and leaving
(with their addresses), and once a minute a traffic summary. Game data is never logged.

**Access key:** a file with the key on its first line, at least 16 characters (e.g. `openssl rand -base64 24`).
Give it to your players; they put it in `COOP_RELAY_KEY`. Without a key, anyone who finds the relay can use it
(they still need a room code to join a game).

### As a systemd service

```
# /etc/systemd/system/coop-relay.service
[Unit]
Description=JA2 co-op relay
After=network-online.target
Wants=network-online.target

[Service]
ExecStart=/usr/local/bin/coop-relay --key-file ${CREDENTIALS_DIRECTORY}/key
LoadCredential=key:/etc/coop-relay.key
DynamicUser=yes
Restart=on-failure
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=yes
PrivateTmp=yes
PrivateDevices=yes
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectControlGroups=yes
RestrictAddressFamilies=AF_INET AF_INET6
RestrictNamespaces=yes
LockPersonality=yes
MemoryDenyWriteExecute=yes
SystemCallFilter=@system-service
CapabilityBoundingSet=
MemoryMax=64M

[Install]
WantedBy=multi-user.target
```

`systemctl enable --now coop-relay`, logs with `journalctl -u coop-relay`.

## Players

In `Coop.ini` (or on the command line, e.g. `-COOP_RELAY=relay.example.org`):

- Host: `COOP_MODE = host`, `COOP_RELAY = relay.example.org` (`:port` if not 60014). The room code appears in the
  game's message log; tell it to the others.
- Others: `COOP_MODE = client`, the same `COOP_RELAY`, `COOP_ROOM = <code>`.
- Everyone: `COOP_RELAY_KEY = <key>` if the relay has one.
- `COOP_DIRECT` (on by default): once joined, players try to connect directly (UDP hole punching) and the relay
  only stays as the fallback. They then learn each other's internet address; set it to `FALSE` to always go
  through the relay. Direct is used only between two players who both allow it.

## Test aid

`--first-room-code TEST22` gives the first room a fixed code, so test scripts can start host and client together.
