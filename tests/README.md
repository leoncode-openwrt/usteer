# Testing bounded remote updates

With the regular Usteer build dependencies installed:

```sh
cmake -S . -B build-test -DBUILD_TESTING=ON
cmake --build build-test
ctest --test-dir build-test --output-on-failure
```

For ASan/UBSan, also pass these options when configuring:

```sh
-DCMAKE_C_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" \
-DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined"
```

The test uses the unchanged parser from `parse.c`. It checks byte-identical
forwarding of small messages, limits exactly at and just below the message
size, and 1,001 payload limits from 200 to 1,200 bytes with 300 stations
across two nodes plus a third, empty node. Station records must not be lost
or duplicated. Four equal nodes must fit in two datagrams at the exact
two-node boundary and require four datagrams one byte below it.
Metadata, unknown node fields and the input buffer must be
preserved. Further cases cover indivisible oversized metadata in each
node position, oversized station records, small MTUs, host-only updates
and send errors. Two tests send and receive messages through actual IPv4/IPv6
loopback UDP sockets. Only the IPv6 subtest is skipped if the address family
or the loopback address is unavailable. Use `ctest -V` to see skip messages.

`remote-socket` also exercises the actual send path with mocked system
calls: no MTU query without an open socket, continued sends after removal of
the receive watch, valid descriptor 0 and a controlled MTU query failure.
The initial periodic send is started only after socket initialization.

## Protocol and limitations

Consecutive nodes share a datagram while they fit. A node too large for
one datagram is split at station boundaries. Its last batch can share
space with the next node. Splitting uses only existing message fields.
Each chunk contains the same
host metadata and sequence number as the logical update. The existing
receiver does not use the sequence number to suppress duplicates and
updates station records individually; missing stations are not deleted
because an update contains only a subset. No new receive logic or
simultaneous upgrade of all peers is required. Parser and data tests
support this, but do not replace a multi-AP deployment test.

The UDP payload limit is at most 1,200 bytes and is reduced further for
smaller local interface MTUs, accounting for IPv4/IPv6 and UDP headers.
This is not general path-MTU discovery for tunnels or routed networks.
Each node is checked before any part of it is sent. If its metadata or an
individual station record cannot fit, that node is skipped and the sender
logs the first nonzero skipped count and changes to it per interface.
A successful full update with no skips silently clears the count. Single
station updates and failed sends cannot clear it. Send errors are still
reported independently. If the host metadata or every node is too large,
the sender reports `EMSGSIZE` once per interface until the result of a
full update changes. A station update cannot repeat an existing size
warning. Socket errors, including `EMSGSIZE`, are always logged.
No record is truncated.
A later socket send error can still leave a partially received update,
as with ordinary UDP loss; subsequent periodic updates continue normally.

The patch is intended to avoid IP fragmentation of Usteer updates on the
intended LAN interfaces. It does not establish a fix for unrelated radio
or client connectivity problems.

## IPv4 hybrid transport

The `remote-socket` executable also checks the ordering of 32-bit host IDs,
the original broadcast default, discovery without client data, recognition
of legacy broadcasts with nodes, expiry, address changes, bounded peer
capacity, subnet changes, local mode and IPv6. It drives the UDP send path
with a synthetic clock and mocked interface addresses. A two-chunk update
to two destinations verifies that delivery to the second continues if the
first fails. These checks do not require root or a running AP.
A separate test combines an oversized node with a failed send to one
peer. Both conditions must be reported and the other peer must still
receive the remaining node.

## Optional zstd transport

Run `remote-socket` with and without `libzstd.so.1` in the runtime library
path. The test prints which path it exercised. With the library present
it checks a byte-for-byte round trip, eight identical unicast payloads
including a failed destination, broadcast and IPv6 sends, unchanged
discovery, receive support with transmit compression off, frame length
checks and the 64 KiB decoded size boundary. A small MTU forces a return
to independently parseable plain batches. With the library absent,
all eight peers must receive the original two plain batches.
