# libnpf for ycode and YRemote

This is the `yaibest` branch (named `ycode` until 2026-12-20; a ruleset now refuses pushes to `ycode`) of yaibest's fork of [wanghengwen/libnpf](https://github.com/wanghengwen/libnpf) (MIT, see
`LICENSE`). It starts at upstream `c24244416ee75168eee1c93e0325f2e2a6e43f8c` (0.9.28) and adds ycode's changes, one
commit each; `main` follows upstream. ycode (`third_party/libnpf`) and YRemote use it as a git submodule.

Pinned to 0.9.28: the platform (`ycode-platform`) speaks its protocol (`docs/protocol/`, `docs/design/` here are that
contract). Move to a newer upstream only after the platform supports it: rebase this branch on it, keep the commits.

How the projects build it: `add_subdirectory(third_party/libnpf EXCLUDE_FROM_ALL)` with `NPF_BUILD_LIB`,
`NPF_BUILD_TESTS`, `NPF_BUILD_EXAMPLES` off, a parent `monocypher` target (one copy in the program), and link
`npf_common`. `tests/path_tests.c` (`npf_path_tests`) is ycode's: the path manager's unit tests, run before the fuzzer.

## ycode's changes (the commits on this branch)

- 0001 (`embedded-build`): built inside another project (`add_subdirectory`), it defines `npf_target_options`
  itself and turns `NPF_PEERS` on by default, as a top-level build does (the two problems of embedding noted in plan 09
  step 2), and says its version; it uses the parent's `monocypher` target when there is one.

- 0002 (`sig-via-vpn-at-once`): with a VPN holding the default route libnpf binds its sockets around it; a server
  it then cannot reach at once (loopback, a LAN or Tailscale address, one reachable through the VPN only) made it retry
  the same way for ever, as only a failure *after* connecting flipped `sig_via_vpn`. Failing at once now flips it too
  (found by ycode-platform's end-to-end test on a machine with a VPN; worth sending upstream).

- 0003 (`udp-relay-unreliable-to-ws`): a UDP relay that answers its binds but loses the session's data (a proxy or
  a VPN passing a little UDP, an ISP dropping much of it) was never found DEAD, its binds kept bringing it back, and
  the session stalled on it. Its bad signs while it carries the session now add up (`path.h`'s `PU_*`: silent while
  relied on 1, the peer silent with data in flight 2 and 1 more when it is still silent 5 s after that was
  told, a 5 s loss window with more
  than 30 % sent again 3, but only while nothing is delivered (AnLiu's `bw_estimate_age_ms` past 5 s, or none and
  no round trip either: a relay's plan rate loses bursts too):
  congestion delivers on at 98 % sent again and WS meets it too; 3 within 60 s: one short stall of a busy peer is not
  enough; and at once when the
  session has been up 5 s with data in flight and not one round trip measured: the handshake's small packets
  passed, the data does not) and make the node's UDP relay unreliable for 10 minutes (doubled after, twice at most; another network clears
  it): its sessions ask for the WS relay (the NAT profile still says UDP: it decides punching too), the session moving with its connections. The
  time left is `npf_node_info.relay_udp_bad_ms`, handed to a new instance by `npf_relay_udp_bad_set` (ycode's window
  makes one per link); `npf_session_info.srtt_ms` is the transport's round trip (the status bar's). Found on a real
  deployment (a Mac behind a proxy's TUN to a relay in Hong Kong, 2026-12-15); worth sending upstream.
  Each bad sign is logged as a warning; the node keeps which signs made it (`npf_node_info.relay_udp_bad_why`,
  `NPF_UDPBAD_*`, and when: `relay_udp_bad_at`); a UDP relay that carried a session 10 minutes without a bad sign
  sets the doubling back (`PU_GOOD_MS`).
  The peer's silence with data in flight counts from the later of its last datagram and the data going in flight
  (`pm_peer_quiet`, as a path's busy silence in `pm_tick`), 2026-12-16: counted from the last datagram alone, a
  session idle a few seconds (the peer with nothing to say) that then sent a request was "the peer silent 7.5 s with
  data in flight" 25 ms after it went, twice, and a working UDP relay was given up (Windows to a Mac through the
  platform's relay; the platform's capture showed every datagram answered). Test: `tests/unit/test_path_health.c`
  `peer_quiet` (added to the patch).

- 0004 (`test-stats-log`): a test switch, `NPF_TEST_STATS_MS=<ms>` (`testhooks.h`): every so often a log line
  with the session's sending statistics (sent and received, sent again, srtt, cwnd, in flight, pacing, AnLiu's
  bandwidth estimate and its age, the congestion state), for ycode's relay benchmark (docs/testing.md "libnpf 的基准").

- 0005 (`natprobe-input-only-bind-resp`): while a NAT probe ran, every datagram from a probe server's address
  went to the probe, a valid `BIND_RESP` or not. The platform answers probes on its UDP relay's own port (E1 shares
  the relay's socket, docs/design/remote/platform.md PN1), so the relay's datagrams to the node were lost for the
  probe's duration (up to 2.2 s with the filtering test) at each login and network change. Now only an authenticated
  `BIND_RESP` is the probe's (found by ycode-platform's e2e, 2026-12-17; worth sending upstream).

- 0006 (`session-end`): `npf_session_end(n, session)`, a session ended here as its peer's going would (its channels
  and media first, then `session` down; the peer and the platform told; a peer kept connected tries again). The API had
  no way to: a host gone without a word (its helper or its machine ended) left the window's session up for AnLiu's
  idle limit, 120 s, and a service asked on it was never answered. ycode's window ends it once 3 pings went
  unanswered (`src/client/link_npf.c`, `NPF_DEAD`; docs/remote.md "重连"). Worth sending upstream.

- 0007 (`ws-at-once`): the UDP relay unreachable, `pm_decide` waited for a punching round (`PM_WAIT_PUNCH`, up
  to 15 s) and bound the relay once more (`PM_RETRY`) before asking for the WS relay, the session having no path all
  that time. Now a relay that never bound in this session (`npf_pm.udp_up_once`: UDP does not get through here, a
  proxy's TUN) goes to the WS relay at once; one that was up and is lost is bound once more (a NAT's new mapping), with
  no wait for a round; the ports' wait (`PM_WAIT_PORTS`: a hard-side punch holding them) is kept. A WS session has no
  rounds (`call_ws_setup`): the direct path waits for UDP again (`udp_again`). Measured on loopback with the platform's
  UDP relay unreachable (no round coming): connected over WS in 4.0-4.1 s, 6.5-6.8 s before; with a round coming the
  wait was 15 s more. `test_path_decide.c` follows it.

- 0008 (`udp-bad-confirmed-on-ws`): patch 0003's signs (silent while relied on, the peer silent with data in
  flight) come of a peer gone without a word too: its process ended, its machine asleep, a phone's app killed. Taken
  for the relay's, the node marked its UDP relay unreliable and every session to every peer went to the WS relay for
  10 minutes and more (102windev through ycc.yai.best, 2026-12-17: a window that ended made its host do so, and its
  next sessions bridged UDP and WS slowly). Now the session that saw the signs leaves for the WS relay alone
  (`path_udp.pend_since`, `path_udp_pending` in `pm_check`'s `bad`); the node is marked once the peer answers there
  (`path_udp_bad_seen` from `call_anl_feed`: the relay lost the data after all); a session that ends first drops the
  verdict (`path_udp_bad_drop` in `call_close`).

- 0009 (`login-calls-at-once`): a key, `login_nat_wait` (default 1, upstream's behaviour). At login
  `node_nat_login` held the hook that starts the calls until a first NAT profile was measured, the whole of a cold
  connect's wait on a phone through ycc.yai.best (1.6 s of 2.6 s, 2026-12-18). With 0 the calls go at once over the
  relay (UDP assumed, `npf_node_write_nat`) and get their candidates when the profile comes (`punch_update` "profile",
  `nat_settled`): the punch moves the session already up to the direct path. ycode's client link sets it
  (`src/client/link_npf.c`'s overrides; docs/mobile.md). Worth sending upstream.

- `tests/CMakeLists.txt` is ycode's own (upstream's builds its API tests, not vendored): `tests/fuzz`, for
  `tools/fuzz.sh npf` (`tests/fuzz/npf/CMakeLists.txt`: libnpf embedded as ycode does, its tests and sanitizers on, in `build-npf-fuzz`),
  and `npf_path_tests` (`tests/path_tests.c`, ycode's): the path manager's unit tests (`unit/test_path_health.c`,
  `unit/test_path_decide.c`, pure on a fake clock), which `tools/fuzz.sh`'s npf target runs first. The rest of
  `tests/unit` does not build here (it needs upstream's build).

- 0010 (`media-stats-capacity`): `npf_media_stats` (and `npf_call_media_stats`) carry AnLiu's `bw_estimate`,
  `bw_estimate_age_ms` and `bw_app_limited`, appended at the end (the struct is size-versioned: `npf_media_stats_get_size`
  copies what the caller's struct holds). `target_rate` follows what the sender sent while it is app-limited (at most
  1.25 x, growing 25 %/s, DESIGN 6.10), right for a camera's steady stream; a remote screen sends almost nothing while
  still and then a scroll's burst, which started at 0.4 Mbit/s and took 10-18 s to reach 20 Mbit/s on a LAN. With the
  path's measured bottleneck the application can start the burst at what the path carries (YRemote's host:
  `capacity_kbps`; measured 2026-12-20: the scroll's first 2 s at 61 fps, 24 Mbit/s, no losses). The Rust bindings'
  layout test is not updated (not built here). Worth sending upstream.

- 0011 (`media-rcv-skip-holes`): `npf_media_opt.rcv_skip_holes`, appended at the end (the struct is size-versioned):
  the peer, receiving, skips a hole that later frames reveal at once (AnLiu's `rcv_deadline_ms` 1) instead of waiting
  for the sender to repair it or give it up (`rcv_deadline_ms` 0, libnpf's choice for every media stream). Carried to
  the peer as a tag bit (`NPF_MEDIA_TAG_SKIP` 0x4000, next to `NPF_MEDIA_TAG_RDK`), so the receiver needs no option of
  its own; an older peer refuses such a stream (its tag reads as no service's), so an application opens it only when
  the peer said it takes it. For a stream where the newest frame wins: YRemote's pointer moves (its plan 09 S2:
  3 % loss, 40 ms each way, the moves sent -> injected p95 127 ms on a reliable channel, 69 ms on a media stream
  waiting for holes, 42 ms with this). Worth sending upstream.

- 0012 (`media-tx-bytes`): cumulative send counters on the session shared by the media streams. AnLiu counts
  datagrams before outer framing, first and repeated DATA payload, parity, window probes, headers and padding.
  The remainder is control (including ACKs). BBR probes with ordinary data. Appended to the size-versioned
  `npf_media_stats` for YRemote's plan 09 B1. No changes on the wire or to pacing.

- 0013 (`media-pace`): a key, `media_pace` (percent, 0..1000, default 0: upstream's), carried to AnLiu's new
  `anl_config.media_pace`. In PROBE_BW the pacing gain is 1.0, so a media frame left at the model's average rate
  and the next one waited behind it; the encoder, held to what the model allowed, sent no more, and on a path whose
  RTT is longer than the frame interval the rate samples (at least min_rtt long) span the gaps between frames and
  read what the encoder sent: the model never rose. A remote screen at 40 ms RTT on a 50 Mbit/s path (YRemote's
  lab) was modelled at 7-14 Mbit/s, frames acknowledged 100-350 ms after they were given, the picture blocky.
  With the key set, while a semi stream has data queued, the path shows no queue (`bbr_queue_signal`) and no
  policer (`LT_WATCH`), sending is paced at least `media_pace` % of the model (`compute_pace_rate`); the average
  stays what the encoder sends, a frame leaves in a fraction of its interval (a real-time pacer's multiple). A queue
  gives the model back. YRemote sets 250: the same path modelled at 42-44 Mbit/s, the encoder at 32-35 Mbit/s
  (was 13-17 scrolling, 6-8 after a still spell), capture -> decoded p95 53-55 ms scrolling (was 73-79), 73-75 ms
  for a new page after a still spell (was 195-213); a 10 Mbit/s path no worse (p95 75 / 187 ms, was 77 / 195). Direct nodes read it too (`node_up`). Worth sending upstream.

- 0014 (`path-moved`): the direct path lost, the data going by the UDP relay: AnLiu told (`anl_path_moved`, AnLiu patch
  0002), and the path named by what carries the data. The carrier is the same (datagrams), so AnLiu went on with what it
  had measured on the direct path: a 1 ms round trip that its expiry only renewed (`bbr_update_min_rtt`: a sample after
  300 ms without data counts as a wake-up, and with few pictures every one is), so a window of a few packets on an 80 ms
  relay; and the seconds in which nothing got through read as a bottleneck slower than the media (`capacity_short`), the
  target sinking with what was sent. `pm_moved` says when, once: the direct path given up, or in doubt for `PM_MOVED_MS`
  (500 ms: its checks unanswered) with the peer heard since; `anl_path_moved` then does what a switch to the WS carrier
  did (the round trip, RTO and bandwidth model start over, what is unacknowledged goes out once more) and starts the
  target, `capacity_short` and the loss estimate over too (at a carrier switch as well). `pm_code`, `pm_name` and
  `pm_label` (npf.h's `path`) say the relay from then on, not 10 s later when the direct path is given up: an
  application's own estimates are of the path it had. YRemote (its lab, a direct path cut, 40 ms round trip over the
  relay, three times each at once with the version before): relay of 4 Mbit/s, 20 fps again 6.6, 8.0 and 10.9 s after
  the silence was noticed, and never in 14 s two times of three on a busy machine, 0 to 4 fps until then; now 14 fps or
  more from 2 s on, the picture frozen 4.3-5.8 s in all (was 7.5-8.3; 3 s of it are the silence itself). Not
  limited: 4.0-4.4 s in all (was 4.3-5.2). Tests: `test_path_health.c` (`moved`), `test_anliu_audit.c` (`path_moved`).
  Worth sending upstream.

- 0015 (`frame-keep`): a flag of `npf_media_send`, `NPF_FRAME_KEEP` (AnLiu patch 0003, `ANL_FRAME_KEEP`): this frame is
  not given up for `max_age_ms`, for up to 10 s, nor what was sent behind it; what still waits behind it expires as
  before. Upstream keeps key frames only on a stream with `drop_until_key`. An application that sees to its recovery
  itself has that off (YRemote: its viewer skips to a frame it can decode by the frame's own header), and then on a path
  slower than a key frame per `max_age_ms` every key frame was given up half sent and asked for the next: over a relay
  of 1.5 Mbit/s YRemote's 75 KB key frames gave 0 to 1 fps for as long as the connection lasted, two times of three.
  Kept until the path moves (`anl_path_moved`): several of 200 KB, given while the direct path was dying, came over the
  relay first, 4 s old. With it such a relay shows 50 to 66 fps from 3 s after the login on. Nothing changes for frames
  without the flag, for `drop_until_key` streams, or on the wire (sending side only: an older peer takes them as they
  come). Test: `test_anliu_audit.c` (`frame_keep`). Worth sending upstream.

- 0016 (`media-frame-window`): `npf_media_send` refuses a frame the peer has no room for, at once (NPF_ETOOBIG), and
  says how much that is: `NPF_MEDIA_SEND_MAX`, 586 752 bytes. npf.h promised 4 MB (`NPF_MEDIA_FRAME_MAX`), but a media
  stream's window is 512 packets (`NPF_ANL_MEDIA_WND`, 1146 to 1164 bytes each) and AnLiu takes no frame of more
  (`anl_stream_send_frame`). Sent from a callback the call said so; queued from another thread the failure only dropped
  the frame, without a frame number, so neither side ever learned of it. YRemote's host sent a 596 KB key frame (a page
  of small text, 3298x1854) that way and waited for it: the viewer had the old page for 4.8 s, and asked for the next
  key frame, as large. Receiving is as before (up to `NPF_MEDIA_FRAME_MAX`; an older peer's stream without FEC may bring
  up to 596 KB). Tests: `test_anliu_audit.c` (`frame_window`: the number holds on every stream, FEC on, opening, an id
  of two bytes), `test_api.c` (refused from another thread; the largest one arrives; the send queue's budget is now
  tested with frames that can be sent). The Rust bindings are not updated (not built here). Worth sending upstream.
