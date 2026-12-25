# LeonCode Usteer maintenance

`main` preserves two independently reviewable changes on the OpenWrt
history:

- `91a7369`: bound peer updates to MTU-safe UDP datagrams.
- `9479697`: initialize the socket before sending the first update.

The follow-ups from [openwrt/usteer#25](https://github.com/openwrt/usteer/pull/25)
through `2296de0` keep sending on open descriptors after receive watch
removal, pack consecutive nodes and skip unsplittable nodes. Hybrid mode
reports skipped nodes separately from per-peer delivery failures.

The matching message-size and IPv4/IPv6 socket regression tests are retained.
Original author information remains intact. Source changes are pinned by full
commit, not selected from a moving branch during a release build.

[LeonCode packages](https://github.com/leoncode-openwrt/packages) builds the
ARM64 and MIPS package variants with each supported OpenWrt release SDK.
Publishing a package never installs it on a device or changes steering settings.

## Experimental IPv4 hybrid transport

Enable `option hybrid_ipv4 '1'` only on a trusted IPv4 LAN. The default is
off. The daemon accepts the same boolean through ubus. The release packaging
repository has its own init script and source pin, which must be updated
separately before deploying this option. IPv6 keeps its multicast transport.
Local mode suppresses both announcements and updates.

Every five seconds each participating interface broadcasts exactly eight
bytes to 255.255.255.255 UDP 16720. The four ASCII bytes `UST1` identify the
protocol version, followed by the sender's 32-bit host ID in network byte
order. This cannot pass the legacy blob length check. No station or AP
metadata is included. Only the source address of a limited broadcast from
port 16720 is eligible. A valid legacy update containing a parseable node
also counts, so peers can be upgraded individually. Old senders continue
to broadcast until upgraded. Legacy peers must announce more often than
once every 15 seconds.

Discovery tracks up to 32 distinct peers on the primary IPv4 subnet of
each configured interface. An entry expires after 15 seconds without a
broadcast. A changed address or host ID replaces the previous mapping.
There is no authentication. Restrict the transport to trusted interfaces.
The sender does not learn from unicast traffic or fall back to broadcasting
state when peers are missing. Blocking discovery on the wired link will
therefore interrupt updates after expiry.

Status and station messages use the existing format and MTU limits. Each
chunk is sent once per known destination. This multiplies sender traffic
by the number of peers but reduces broadcast replication onto bridged
wireless interfaces. A wired backhaul and learned bridge forwarding entries
are assumed. Wireless backhaul and unknown unicast flooding can change
the outcome. Set the option to zero and reload the service to return to
broadcast transport.

## Optional zstd compression

The default transmit mode is `none`. To send compressed updates, set
`option remote_compression 'zstd'` in the Usteer section. The same string
option is available through ubus. Check `ubus call usteer get_config` on
**every receiver** before enabling any sender. Each receiver needs the
updated daemon and `remote_zstd_available` set to true. Discovery has no
codec negotiation. Older receivers will miss compressed updates.

The daemon loads `libzstd.so.1` on first use and caches the result for its
lifetime. If unavailable, a request to send zstd logs a warning and the
effective mode remains `none`. With the library present, the receiver
accepts both formats in either transmit mode. A partial `update_config`
preserves the current mode when the field is omitted. A full `set_config`
resets it to `none` when omitted.

For each interface the sender tries level 1 once on the complete update
before splitting or sending copies to peers. A smaller result that fits
the interface payload budget (at most 1,200 bytes) is sent as a single
standard zstd frame. Each frame carries its decoded size, at most 64 KiB.
All other updates use the existing plain MTU-bounded sender. Discovery
stays at eight bytes. No stream state or reassembly is required.

Release packaging has a separate source pin and init script. A release
using this feature must pass the string option through and provide
libzstd on all participants.
