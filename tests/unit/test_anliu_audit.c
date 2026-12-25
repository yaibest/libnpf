/* Include the receive queue internals to construct a full window of broken
 * frame starts without depending on packet scheduling / retransmission. */
#include "../../third_party/anliu/anliu.c"
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "media.h"
#include "udpfwd.h"
#include "test.h"

typedef struct heap { int until_fail, live; } heap;
static void *alloc(void *arg, size_t n)
{
    heap *h = arg;
    void *p;
    if (h->until_fail == 0) return NULL;
    if (h->until_fail > 0) h->until_fail--;
    p = malloc(n);
    if (p) h->live++;
    return p;
}
static void release(void *arg, void *p) { ((heap *)arg)->live--; free(p); }

static int send_failure(int mode, int bytes)
{
    heap h = {-1, 0};
    anl_config cfg;
    anl_stream_opt opt;
    anl_t *w;
    anl_stream_t *s;
    anl_stream_stats before, after;
    uint32_t frame = 12345;
    char data[5000] = {0};
    int err, live, r;
    anl_config_default(&cfg, ANL_ROLE_CLIENT);
    cfg.malloc_fn = alloc; cfg.free_fn = release; cfg.alloc_user = &h;
    w = anl_create(123, &cfg, NULL);
    REQUIRE(w);
    anl_stream_opt_default(&opt, mode);
    opt.stream = bytes;
    opt.flush_on_send = 0;
    opt.fec = 0;
    s = anl_stream_open(w, &opt, &err);
    REQUIRE(s);
    if (bytes) REQUIRE(anl_stream_send(s, "prefix", 6) == ANL_OK);
    REQUIRE(anl_stream_get_stats(s, &before) == ANL_OK);
    live = h.live;
    h.until_fail = 1;   /* first segment / byte-stream replacement succeeds */
    r = mode == ANL_SEMI ? anl_stream_send_frame(s, ANL_FRAME_KEY, data, sizeof data, &frame)
                        : anl_stream_send(s, data, sizeof data);
    REQUIRE(r == ANL_ENOMEM);
    REQUIRE(anl_stream_get_stats(s, &after) == ANL_OK);
    REQUIRE(after.wait_snd == before.wait_snd && after.backlog_bytes == before.backlog_bytes && h.live == live);
    if (mode == ANL_SEMI) REQUIRE(frame == 12345);
    h.until_fail = -1;
    r = mode == ANL_SEMI ? anl_stream_send_frame(s, ANL_FRAME_KEY, data, sizeof data, &frame)
                        : anl_stream_send(s, data, sizeof data);
    REQUIRE(r == ANL_OK);
    if (mode == ANL_SEMI) REQUIRE(frame == 0);
    anl_release(w);
    REQUIRE(h.live == 0);
    return 0;
}
/* sizes are int since AnLiu 39fa5f1: a negative one, or one above
 * mtu_max, is refused before anything is read */
static int input_length(void)
{
    anl_config cfg;
    anl_t *w;
    char tiny[64] = {0};
    anl_config_default(&cfg, ANL_ROLE_CLIENT);
    w = anl_create(123, &cfg, NULL);
    REQUIRE(w);
    REQUIRE(anl_input(w, tiny, -1) == ANL_EFORMAT);
    REQUIRE(anl_input(w, tiny, INT_MAX) == ANL_EFORMAT);
    REQUIRE(anl_peek_conv(tiny, -1, &(uint32_t){0}) != ANL_OK);
    anl_release(w);
    return 0;
}
static int option_limits(void)
{
    anl_config cfg;
    anl_stream_opt opt;
    anl_t *w;
    anl_stream *s;
    int err;
    anl_config_default(&cfg, ANL_ROLE_CLIENT);
    w = anl_create(123, &cfg, NULL);
    REQUIRE(w);
    anl_stream_opt_default(&opt, ANL_SEMI);
    opt.max_age_ms = INT_MAX;
    s = anl_stream_open(w, &opt, &err);
    REQUIRE(s && s->sm->rcv_deadline_ms == (int)((int64_t)INT_MAX * RCV_WAIT_PCT / 100));
    anl_release(w);
    return 0;
}
static void *peek_thread(void *arg)
{
    int r = anl_stream_peeksize(arg);
    return (void *)(intptr_t)r;
}
static int broken_frames(void)
{
    anl_config cfg;
    anl_stream_opt opt;
    anl_t *w;
    anl_stream *s;
    pthread_attr_t attr;
    pthread_t thread;
    void *result;
    unsigned i;
    int err;
    anl_config_default(&cfg, ANL_ROLE_CLIENT);
    w = anl_create(123, &cfg, NULL);
    REQUIRE(w);
    anl_stream_opt_default(&opt, ANL_SEMI);
    opt.flush_on_send = 0;
    opt.fec = 0;
    opt.rcv_wnd = ANL_MAX_WND;
    s = anl_stream_open(w, &opt, &err);
    REQUIRE(s);
    for (i = 0; i < ANL_MAX_WND; i++) {
        anl_seg *seg = seg_new(w, 1);
        REQUIRE(seg);
        seg->sn = i;
        seg->frg = 1;                       /* the next frame starts where this tail should be */
        seg->frame_no = i;
        seg->flags = F_HAS_FRAME | F_KEY;
        qadd_tail(&seg->node, &s->rcv_queue);
        s->nrcv_que++;
        rcv_bytes_add(w, 1);
    }
    REQUIRE(pthread_attr_init(&attr) == 0);
    REQUIRE(pthread_attr_setstacksize(&attr, 1 << 20) == 0);
    REQUIRE(pthread_create(&thread, &attr, peek_thread, s) == 0);
    pthread_attr_destroy(&attr);
    REQUIRE(pthread_join(thread, &result) == 0);
    REQUIRE((intptr_t)result == ANL_EAGAIN && s->nrcv_que == 1 && s->frames_skipped == ANL_MAX_WND - 1);
    anl_release(w);
    return 0;
}

static int media_frames, media_closed;
static int take_media(void *arg, uint32_t id, int svc, int tag)
{
    (void)arg; (void)id; (void)svc; (void)tag;
    return 1;
}
static void got_media(void *arg, uint32_t id, const uint8_t *p, size_t n, uint32_t fno, int flags, uint32_t lost)
{
    (void)arg; (void)id; (void)p; (void)n; (void)fno; (void)flags; (void)lost;
    media_frames++;
}
static void closed_media(void *arg, uint32_t id) { (void)arg; (void)id; media_closed++; }

/* Build a completed frame directly, isolating the application's copy limit
 * from packet scheduling and the transport's receive-window limit. */
static int queue_frame(anl_stream *s, uint32_t len)
{
    anl_seg *seg = seg_new(s->w, len);
    if (!seg) return -1;
    memset(seg->data, 0, len);
    seg->flags = F_HAS_FRAME | F_KEY;
    qadd_tail(&seg->node, &s->rcv_queue);
    s->nrcv_que++;
    rcv_bytes_add(s->w, len);
    return 0;
}

static int receive_limits(void)
{
    anl_config cfg;
    anl_stream_opt opt;
    anl_t *w;
    anl_stream *s;
    npf_media *m;
    npf_udpf *u;
    npf_udpf_stats stats;
    npf_media_io mio = {0};
    npf_udpf_io uio = {0};
    int err;
    anl_config_default(&cfg, ANL_ROLE_SERVER);
    w = anl_create(123, &cfg, NULL);
    REQUIRE(w);
    anl_stream_opt_default(&opt, ANL_SEMI);
    opt.tag = NPF_TAG_MEDIA + 1;            /* service 0, the requester's slot of tag 1 */
    opt.rcv_wnd = NPF_ANL_MEDIA_WND;
    s = anl_stream_open(w, &opt, &err);
    REQUIRE(s);
    mio.on_open = take_media; mio.on_frame = got_media; mio.on_closed = closed_media;
    m = npf_media_new(w, 1, &mio, NULL);
    {
        npf_call_slot sl = {1, 1};
        REQUIRE(m && npf_media_svc_take(m, 0) == 0 && npf_media_svc_answer(m, 0, &sl, 1, &err));
    }
    REQUIRE(npf_media_accept(m, s, &opt) == 0 && npf_media_poll(m) == 0);
    REQUIRE(queue_frame(s, NPF_MEDIA_FRAME_MAX + 1) == 0);
    REQUIRE(npf_media_drain(m, s) == 0);
    REQUIRE(npf_media_count(m) == 1 && media_closed == 1 && media_frames == 0);   /* the main channel left */
    npf_media_free(m);

    opt.tag = NPF_TAG_UDP;
    s = anl_stream_open(w, &opt, &err);
    REQUIRE(s);
    u = npf_udpf_new(NULL, w, 0, NULL, &uio, NULL, 0);
    REQUIRE(u && npf_udpf_accept(u, s, &opt, 0) == 0);
    REQUIRE(queue_frame(s, 65536) == 0);
    npf_udpf_drain(u, s);
    npf_udpf_get_stats(u, &stats);
    REQUIRE(!npf_udpf_is_stream(u, s) && stats.dropped == 1 && stats.flows == 0);
    npf_udpf_free(u);
    anl_release(w);
    return 0;
}
/* a media stream's receiver waits for the repair of a hole or the sender's
 * FWD (AnLiu DESIGN 7.3: drop_until_key keeps key frames): no deadline of
 * its own, whatever the tag says */
static int no_deadline(void)
{
    anl_config cfg;
    anl_stream_opt opt;
    anl_t *w;
    npf_media *m;
    npf_media_io mio = {0};
    npf_call_slot sl = {1, 2};
    int err, rdk;
    anl_config_default(&cfg, ANL_ROLE_SERVER);
    w = anl_create(123, &cfg, NULL);
    REQUIRE(w);
    mio.on_open = take_media; mio.on_frame = got_media; mio.on_closed = closed_media;
    m = npf_media_new(w, 1, &mio, NULL);
    REQUIRE(m && npf_media_svc_take(m, 0) == 0 && npf_media_svc_answer(m, 0, &sl, 1, &err));
    for (rdk = 0; rdk <= 1; rdk++) {
        anl_stream *s;
        anl_stream_opt_default(&opt, ANL_SEMI);
        opt.tag = NPF_TAG_MEDIA + 1 + (rdk ? NPF_MEDIA_TAG_RDK : 0);
        opt.rcv_wnd = NPF_ANL_MEDIA_WND;
        s = anl_stream_open(w, &opt, &err);
        REQUIRE(s);
        REQUIRE(npf_media_accept(m, s, &opt) == 0);
        REQUIRE(opt.rcv_deadline_ms == 0 && opt.rcv_drop_until_key == rdk);
    }
    npf_media_free(m);
    anl_release(w);
    return 0;
}
/* another path over the same carrier (ycode's patch 0014, anl_path_moved):
 * what was measured is the old one's - the model, the RTO, the target, the
 * capacity-short state its last seconds left (nothing delivered), the loss -
 * and what is unacknowledged goes out once more; the counters run on */
static int no_output(char *buf, int len, anl_t *w, void *user) { (void)buf; (void)w; (void)user; return len; }
static int path_moved(void)
{
    anl_config cfg;
    anl_stream_opt opt;
    anl_t *w;
    anl_stream *s;
    anl_node *pos;
    anl_stats st;
    uint64_t delivered;
    char data[4000] = {0};
    int err, n = 0;
    anl_config_default(&cfg, ANL_ROLE_CLIENT);
    w = anl_create(123, &cfg, NULL);
    REQUIRE(w);
    anl_setoutput(w, no_output);
    anl_stream_opt_default(&opt, ANL_SEMI);
    opt.flush_on_send = 0;
    opt.fec = 0;
    s = anl_stream_open(w, &opt, &err);
    REQUIRE(s);
    anl_update(w, 1000);
    REQUIRE(anl_stream_send_frame(s, ANL_FRAME_KEY, data, sizeof data, NULL) == ANL_OK);
    anl_flush(w);
    for (pos = s->snd_buf.next; pos != &s->snd_buf; pos = pos->next, n++)
        QENTRY(pos, anl_seg, node)->resendts = w->current + 9000;
    REQUIRE(n > 0);
    w->btl_bw = 3000000; w->min_rtt = 1; w->rx_srtt = 1; w->cwnd = 900;
    w->bbr_state = ANL_BBR_PROBE_BW;
    w->rate.target = 400000; w->rate.dlv_avg = 1000; w->rate.pay_avg = 90000; w->rate.steps = 100;
    w->rate.cs_ts = 5; w->rate.exp_last = 7; w->rate.exp_prev = 3;
    ST_SET(w->rate.f, CS_F_SHORT);
    w->fec_loss = 30000; w->fec_loss_valid = 3; w->fec_loss_ts = 9;
    w->rate.delivered_pay = delivered = 1234567; w->rate.share = 200;
    anl_path_moved(w);
    REQUIRE(anl_get_stats(w, &st) == ANL_OK);
    REQUIRE(st.target_rate == 0 && !st.capacity_short && w->btl_bw == 0 && w->min_rtt == 0 && w->cwnd == w->init_cwnd);
    REQUIRE(w->bbr_state == ANL_BBR_STARTUP && w->rate.steps == 0 && w->rate.exp_prev == 0);
    REQUIRE(w->fec_loss == 0 && w->fec_loss_valid == 0 && w->fec_loss_ts == 0);
    REQUIRE(w->rate.delivered_pay == delivered && w->rate.dpay0 == delivered && w->rate.share == 200);
    for (pos = s->snd_buf.next; pos != &s->snd_buf; pos = pos->next, n--)
        REQUIRE(QENTRY(pos, anl_seg, node)->resendts == w->current);
    REQUIRE(n == 0);
    anl_path_moved(NULL);
    anl_release(w);
    return 0;
}
/* ANL_FRAME_KEEP (ycode's patch 0015): a stream without drop_until_key whose
 * path takes longer than max_age for a large frame. Without the flag the
 * sender gives it up half sent, with it not before KEEP_MAX_MS; what waits
 * behind it still expires, each frame by itself, and nothing refuses the next */
static int frame_keep(void)
{
    int flags;
    for (flags = ANL_FRAME_KEY; flags <= (ANL_FRAME_KEY | ANL_FRAME_KEEP); flags += ANL_FRAME_KEEP) {
        anl_config cfg;
        anl_stream_opt opt;
        anl_stream *s;
        anl_stream_stats ss;
        anl_t *w;
        char data[60000] = {0};
        uint32_t now = 1000, end;
        int err, kept = (flags & ANL_FRAME_KEEP) != 0;
        anl_config_default(&cfg, ANL_ROLE_CLIENT);
        w = anl_create(123, &cfg, NULL);
        REQUIRE(w);
        anl_setoutput(w, no_output);
        anl_stream_opt_default(&opt, ANL_SEMI);
        opt.fec = 0;
        s = anl_stream_open(w, &opt, &err);
        REQUIRE(s && opt.max_age_ms == 500 && !opt.drop_until_key);
        anl_update(w, now);
        REQUIRE(anl_stream_send_frame(s, flags, data, sizeof data, NULL) == ANL_OK);
        anl_flush(w);
        REQUIRE(s->nsnd_buf && s->nsnd_que);        /* started: more than the first window */
        REQUIRE(anl_stream_send_frame(s, 0, data, 100, NULL) == ANL_OK);
        for (end = now + 400; now < end; now += 10) anl_update(w, now);
        REQUIRE(anl_stream_get_stats(s, &ss) == ANL_OK && ss.frames_dropped == 0);
        REQUIRE(anl_stream_send_frame(s, 0, data, 100, NULL) == ANL_OK);
        for (end = now + 300; now < end; now += 10) anl_update(w, now);
        REQUIRE(anl_stream_get_stats(s, &ss) == ANL_OK);
        REQUIRE(ss.frames_dropped == (kept ? 1u : 2u));     /* the first small one; the large one with it */
        REQUIRE((s->nsnd_buf + s->nsnd_que > 40) == kept);
        REQUIRE(anl_stream_send_frame(s, 0, data, 100, NULL) == ANL_OK);
        for (end = now + 9000; now < end; now += 10) anl_update(w, now);
        REQUIRE((s->nsnd_buf + s->nsnd_que > 40) == kept);
        for (end = now + 1000; now < end; now += 10) anl_update(w, now);
        REQUIRE(s->nsnd_buf + s->nsnd_que == 0);    /* the path stopped: not for ever */
        /* nor on another path: what was kept for the old one is too old there, a new one is not */
        REQUIRE(anl_stream_send_frame(s, flags, data, sizeof data, NULL) == ANL_OK);
        for (end = now + 600; now < end; now += 10) anl_update(w, now);
        REQUIRE((s->nsnd_buf + s->nsnd_que > 40) == kept);
        anl_path_moved(w);
        REQUIRE(anl_stream_send_frame(s, flags, data, 5000, NULL) == ANL_OK);
        for (end = now + 100; now < end; now += 10) anl_update(w, now);
        REQUIRE(s->nsnd_buf + s->nsnd_que > 0 && s->nsnd_buf + s->nsnd_que < 10);
        anl_release(w);
    }
    return 0;
}
/* NPF_MEDIA_SEND_MAX (ycode's patch 0016): the largest frame npf_media_send takes is one AnLiu takes on any media
 * stream - FEC on, still opening (a segment carries the stream's parameters too), an id of two bytes - and arrives;
 * one segment more than the peer's window it refuses, on any */
static int frame_window(void)
{
    static char data[(NPF_ANL_MEDIA_WND + 1) * 1200];
    anl_config cfg;
    anl_t *w;
    int err, i, two = 0;
    uint32_t least = UINT32_MAX;
    anl_config_default(&cfg, ANL_ROLE_CLIENT);
    cfg.mtu = 1200;                             /* call_transport.c's ANL_MTU */
    w = anl_create(123, &cfg, NULL);
    REQUIRE(w);
    anl_setoutput(w, no_output);
    for (i = 0; i < NPF_MEDIA_OUT_MAX; i++) {
        anl_stream_opt opt;
        anl_stream *s;
        uint32_t seg;
        anl_stream_opt_default(&opt, ANL_SEMI);
        opt.rcv_wnd = NPF_ANL_MEDIA_WND;
        opt.fec = 1;
        opt.flush_on_send = 0;
        s = anl_stream_open(w, &opt, &err);
        REQUIRE(s && s->state == ANL_STREAM_OPENING && s->fc != NULL && s->rcv_wnd == NPF_ANL_MEDIA_WND);
        two += sid_bytes(s->sid) == 2;
        seg = seg_limit(s);
        if (seg < least) least = seg;
        REQUIRE(anl_stream_send_frame(s, ANL_FRAME_KEY, data, (int)(NPF_ANL_MEDIA_WND * seg + 1), NULL) == ANL_ETOOBIG);
        REQUIRE(s->nsnd_que == 0);
        REQUIRE(anl_stream_send_frame(s, ANL_FRAME_KEY, data, (int)NPF_MEDIA_SEND_MAX, NULL) == ANL_OK);
        REQUIRE(s->nsnd_que <= NPF_ANL_MEDIA_WND);
    }
    REQUIRE(two && least * NPF_ANL_MEDIA_WND == NPF_MEDIA_SEND_MAX);
    anl_release(w);
    return 0;
}
int main(int argc, char **argv)
{
    int failures = 0;
    (void)argc;
    if (!argv[1] || strcmp(argv[1], "message") == 0) failures += send_failure(ANL_RELIABLE, 0);
    if (!argv[1] || strcmp(argv[1], "bytes") == 0) failures += send_failure(ANL_RELIABLE, 1);
    if (!argv[1] || strcmp(argv[1], "frame") == 0) failures += send_failure(ANL_SEMI, 0);
    if (!argv[1] || strcmp(argv[1], "length") == 0) failures += input_length();
    if (!argv[1] || strcmp(argv[1], "options") == 0) failures += option_limits();
    if (!argv[1] || strcmp(argv[1], "broken_frames") == 0) failures += broken_frames();
    if (!argv[1] || strcmp(argv[1], "receive_limits") == 0) failures += receive_limits();
    if (!argv[1] || strcmp(argv[1], "no_deadline") == 0) failures += no_deadline();
    if (!argv[1] || strcmp(argv[1], "path_moved") == 0) failures += path_moved();
    if (!argv[1] || strcmp(argv[1], "frame_keep") == 0) failures += frame_keep();
    if (!argv[1] || strcmp(argv[1], "frame_window") == 0) failures += frame_window();
    return failures != 0;
}
