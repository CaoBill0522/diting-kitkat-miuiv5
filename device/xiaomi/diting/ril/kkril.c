/*
 * libkkril: KitKat vendor RIL for the Xiaomi 12T Pro modem, over QMI.
 *
 * rild (rild.libpath) loads this; RIL_Init returns the request handler.
 * The modem's QMI services are QRTR servers (qmi.c); no stock RIL code.
 * libril calls onRequest and timed callbacks on one event thread, so every
 * QMI request is made from that thread on one socket per service; state
 * changes (SIM, registration, signal) are found by polling every POLL_S
 * seconds on the same thread and reported as unsolicited responses.
 *
 * Done: SIM card status, SIM_IO reads (READ BINARY / READ RECORD /
 * GET RESPONSE, the latter converted to the 2G format IccFileHandler
 * parses), IMSI, IMEI/IMEISV, baseband version, radio power (DMS operating
 * mode), operator, voice/data registration, signal strength, data calls
 * (IPv4; WDS on the IPA mux the stock netmgrd set up, see "data calls"),
 * voice calls (QMI VOICE: dial, answer, hang up, hold/swap, DTMF; the
 * modem's indications are read on the event thread, see "voice calls").
 * Not yet: SMS, IPv6, PIN entry, SIM writes, network selection, USSD,
 * call forwarding/waiting settings.
 */
#define LOG_TAG "kkril"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cutils/log.h>
#include <telephony/ril.h>

#include "qmi.h"

#define POLL_S 5
#define TIMEOUT_MS 5000

/* QMI messages */
#define DMS_GET_REV_ID        0x0023
#define DMS_GET_SERIALS       0x0025
#define DMS_GET_OPER_MODE     0x002d
#define DMS_SET_OPER_MODE     0x002e
#define NAS_GET_SERVING_SYS   0x0024
#define NAS_GET_SIG_INFO      0x004f
#define UIM_READ_TRANSPARENT  0x0020
#define UIM_READ_RECORD       0x0021
#define UIM_GET_FILE_ATTR     0x0024
#define UIM_GET_CARD_STATUS   0x002f
#define WDS_START_NETWORK     0x0020
#define WDS_STOP_NETWORK      0x0021
#define WDS_PKT_STATUS_IND    0x0022
#define WDS_GET_RUNTIME       0x002d
#define WDS_BIND_MUX          0x00a2

static const struct RIL_Env *s_env;
#define RIL_onRequestComplete(t, e, r, l) s_env->OnRequestComplete(t, e, r, l)
#define RIL_onUnsolicitedResponse(u, d, l) s_env->OnUnsolicitedResponse(u, d, l)
#define RIL_requestTimedCallback(cb, p, tv) s_env->RequestTimedCallback(cb, p, tv)

static struct qmi_svc s_dms = { .fd = -1 }, s_nas = { .fd = -1 }, s_uim = { .fd = -1 };
static RIL_RadioState s_radio = RADIO_STATE_UNAVAILABLE;
static int s_want_on = -1;       /* last RADIO_POWER from the framework */

/* last reported state, to send unsolicited responses only on changes */
static uint8_t s_card_sig[64];
static size_t s_card_sig_len;
static char s_reg_sig[64];

/* ---- helpers ------------------------------------------------------------ */

static void set_radio(RIL_RadioState st)
{
    if (st == s_radio) return;
    s_radio = st;
    ALOGI("radio state %d", st);
    RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED, NULL, 0);
}

static int s_reset;              /* a QMI socket failed: reconnect everything */

static int call_t(struct qmi_svc *s, struct qmi_msg *req, struct qmi_msg *resp, int ms)
{
    if (s->fd < 0) return -ENOTCONN;
    int e = qmi_call(s, req, resp, ms, NULL, NULL);
    if (e) {
        ALOGE("QMI svc %u msg 0x%04x: %s", s->service, req->id, strerror(-e));
        /* after a modem restart the servers come back on new ports: the old
         * sockets get ECONNRESET, then time out */
        s_reset = 1;
        return e;
    }
    int r = qmi_result(resp);
    if (r) {
        ALOGW("QMI svc %u msg 0x%04x: error %d", s->service, req->id, r);
        return -EIO;
    }
    return 0;
}

static int call(struct qmi_svc *s, struct qmi_msg *req, struct qmi_msg *resp)
{
    return call_t(s, req, resp, TIMEOUT_MS);
}

static char *hexstr(const uint8_t *p, size_t n)
{
    char *s = malloc(n * 2 + 1);
    if (!s) return NULL;
    for (size_t i = 0; i < n; i++) sprintf(s + i * 2, "%02X", p[i]);
    s[n * 2] = 0;
    return s;
}

static int unhex(const char *s, uint8_t *out, size_t max)
{
    size_t n = 0;
    if (!s) return 0;
    while (s[0] && s[1] && n < max) {
        unsigned v;
        if (sscanf(s, "%2x", &v) != 1) return -1;
        out[n++] = v;
        s += 2;
    }
    return n;
}

static char *tlv_str(const struct qmi_msg *m, uint8_t t)
{
    uint16_t l;
    const uint8_t *v = qmi_tlv(m, t, &l);
    if (!v) return NULL;
    char *s = malloc(l + 1);
    if (!s) return NULL;
    memcpy(s, v, l);
    s[l] = 0;
    return s;
}

/* ---- SIM ------------------------------------------------------------------ */

struct card {
    int present;                    /* RIL_CardState */
    int upin;                       /* RIL_PinState */
    int napps, gw_app;
    struct {
        int type, state, perso, univ_pin, pin1, pin2;
        uint8_t aid[32];
        int aid_len;
    } app[RIL_CARD_MAX_APPS];
};

/* QMI app/pin enums -> RIL */
static int map_app_state(int q)
{
    switch (q) {
    case 1: return RIL_APPSTATE_DETECTED;
    case 2: return RIL_APPSTATE_PIN;
    case 3: case 5: return RIL_APPSTATE_PUK;
    case 4: return RIL_APPSTATE_SUBSCRIPTION_PERSO;
    case 7: return RIL_APPSTATE_READY;
    default: return RIL_APPSTATE_UNKNOWN;
    }
}

/* UIM GET_CARD_STATUS, legacy TLV 0x10; fills c for the slot of the
 * primary GW subscription (or the first slot with a card) */
static int read_card(struct card *c, uint8_t *sig, size_t *siglen)
{
    struct qmi_msg req, resp;
    memset(c, 0, sizeof(*c));
    c->present = RIL_CARDSTATE_ABSENT;
    c->gw_app = -1;
    qmi_init(&req, UIM_GET_CARD_STATUS);
    if (call(&s_uim, &req, &resp)) return -1;
    uint16_t l;
    const uint8_t *p = qmi_tlv(&resp, 0x10, &l), *e = p + l;
    if (!p || l < 9) return -1;
    if (sig) {
        *siglen = l < 64 ? l : 64;
        memcpy(sig, p, *siglen);
    }
    unsigned gw = p[0] | p[1] << 8;
    int want_slot = gw == 0xffff ? -1 : gw >> 8, want_app = gw == 0xffff ? -1 : gw & 0xff;
    int slots = p[8];
    p += 9;
    for (int s = 0; s < slots && p + 6 <= e; s++) {
        int state = p[0], upin = p[1], napps = p[5];
        p += 6;
        struct card t;
        memset(&t, 0, sizeof(t));
        t.present = state == 1 ? RIL_CARDSTATE_PRESENT : state == 2 ? RIL_CARDSTATE_ERROR
                                                                     : RIL_CARDSTATE_ABSENT;
        t.upin = upin;
        t.gw_app = -1;
        for (int a = 0; a < napps; a++) {
            if (p + 7 > e) return -1;
            int aidl = p[6];
            if (p + 7 + aidl + 7 > e) return -1;
            if (a < RIL_CARD_MAX_APPS) {
                t.app[a].type = p[0];       /* same numbering as RIL_AppType */
                t.app[a].state = map_app_state(p[1]);
                t.app[a].perso = p[2] == 2 ? RIL_PERSOSUBSTATE_READY : RIL_PERSOSUBSTATE_UNKNOWN;
                t.app[a].aid_len = aidl < 32 ? aidl : 32;
                memcpy(t.app[a].aid, p + 7, t.app[a].aid_len);
                const uint8_t *q = p + 7 + aidl;
                t.app[a].univ_pin = q[0];
                t.app[a].pin1 = q[1];       /* same numbering as RIL_PinState */
                t.app[a].pin2 = q[4];
                if (t.gw_app < 0 && (p[0] == RIL_APPTYPE_SIM || p[0] == RIL_APPTYPE_USIM))
                    t.gw_app = a;
                t.napps = a + 1;
            }
            p += 7 + aidl + 7;
        }
        if (s == want_slot) {
            if (want_app >= 0 && want_app < t.napps) t.gw_app = want_app;
            *c = t;
            return 0;
        }
        if (want_slot < 0 && c->present != RIL_CARDSTATE_PRESENT && t.present == RIL_CARDSTATE_PRESENT)
            *c = t;
    }
    return 0;
}

static void req_sim_status(RIL_Token t)
{
    struct card c;
    if (read_card(&c, NULL, NULL)) {
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    RIL_CardStatus_v6 r;
    memset(&r, 0, sizeof(r));
    r.card_state = c.present;
    r.universal_pin_state = c.upin;
    r.gsm_umts_subscription_app_index = c.gw_app;
    r.cdma_subscription_app_index = -1;
    r.ims_subscription_app_index = -1;
    r.num_applications = c.napps;
    for (int a = 0; a < c.napps; a++) {
        RIL_AppStatus *x = &r.applications[a];
        x->app_type = c.app[a].type;
        x->app_state = c.app[a].state;
        x->perso_substate = c.app[a].perso;
        x->aid_ptr = hexstr(c.app[a].aid, c.app[a].aid_len);
        x->app_label_ptr = NULL;
        x->pin1_replaced = c.app[a].univ_pin;
        x->pin1 = c.app[a].pin1;
        x->pin2 = c.app[a].pin2;
        if (c.app[a].type == RIL_APPTYPE_ISIM) r.ims_subscription_app_index = a;
    }
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
    for (int a = 0; a < c.napps; a++) free(r.applications[a].aid_ptr);
}

/* session (primary GW provisioning) + file id/path TLVs */
static int add_file(struct qmi_msg *m, int fileid, const char *path)
{
    uint8_t sess[2] = { 0, 0 };     /* session type 0, no AID */
    qmi_add(m, 0x01, sess, 2);
    uint8_t p[16], f[3 + 16];
    int n = unhex(path, p, sizeof(p));
    if (n < 0 || n % 2) return -1;
    f[0] = fileid & 0xff;
    f[1] = fileid >> 8;
    f[2] = n;
    for (int i = 0; i < n; i += 2) {   /* path words, little endian */
        f[3 + i] = p[i + 1];
        f[4 + i] = p[i];
    }
    return qmi_add(m, 0x02, f, 3 + n);
}

/* card result TLV 0x10 (sw1, sw2) */
static void card_sw(const struct qmi_msg *m, int *sw1, int *sw2)
{
    uint16_t l;
    const uint8_t *v = qmi_tlv(m, 0x10, &l);
    if (v && l >= 2) { *sw1 = v[0]; *sw2 = v[1]; }
}

static int sim_read(int fileid, const char *path, int record, int offset, int len,
                    int *sw1, int *sw2, uint8_t *out, int max)
{
    struct qmi_msg req, resp;
    qmi_init(&req, record ? UIM_READ_RECORD : UIM_READ_TRANSPARENT);
    if (add_file(&req, fileid, path)) return -1;
    if (record) {
        uint16_t r[2] = { record, len };
        uint8_t b[4] = { r[0] & 0xff, r[0] >> 8, r[1] & 0xff, r[1] >> 8 };
        qmi_add(&req, 0x03, b, 4);
    } else {
        uint8_t b[4] = { offset & 0xff, offset >> 8, len & 0xff, len >> 8 };
        qmi_add(&req, 0x03, b, 4);
    }
    *sw1 = *sw2 = 0;
    if (s_uim.fd < 0 || qmi_call(&s_uim, &req, &resp, TIMEOUT_MS, NULL, NULL)) return -1;
    card_sw(&resp, sw1, sw2);
    if (qmi_result(&resp)) return *sw1 ? 0 : -1;    /* the card said no: report its SW */
    uint16_t l;
    const uint8_t *v = qmi_tlv(&resp, 0x11, &l);
    if (!v || l < 2) return 0;
    int n = v[0] | v[1] << 8;
    if (n > l - 2) n = l - 2;
    if (n > max) n = max;
    memcpy(out, v + 2, n);
    if (!*sw1) { *sw1 = 0x90; *sw2 = 0; }
    return n;
}

/* GET RESPONSE: QMI file attributes -> the 2G (GSM 11.11) response */
static int sim_get_response(int fileid, const char *path, int *sw1, int *sw2, uint8_t *out)
{
    struct qmi_msg req, resp;
    qmi_init(&req, UIM_GET_FILE_ATTR);
    if (add_file(&req, fileid, path)) return -1;
    *sw1 = *sw2 = 0;
    if (s_uim.fd < 0 || qmi_call(&s_uim, &req, &resp, TIMEOUT_MS, NULL, NULL)) return -1;
    card_sw(&resp, sw1, sw2);
    if (qmi_result(&resp)) return *sw1 ? 0 : -1;
    uint16_t l;
    const uint8_t *v = qmi_tlv(&resp, 0x11, &l);
    if (!v || l < 9) return -1;
    int size = v[0] | v[1] << 8, type = v[4], rec = v[5] | v[6] << 8;
    memset(out, 0, 15);
    out[2] = size >> 8;
    out[3] = size & 0xff;
    out[4] = fileid >> 8;
    out[5] = fileid & 0xff;
    out[6] = type >= 3 ? (type == 4 ? 1 : 2) : 4;   /* MF 1, DF 2, EF 4 */
    out[11] = 1;                                    /* not invalidated */
    out[12] = 2;
    /* QMI: 0 transparent, 1 cyclic, 2 linear fixed; 2G: 0, 3, 1 */
    out[13] = type == 1 ? 3 : type == 2 ? 1 : 0;
    out[14] = type == 1 || type == 2 ? rec : 0;
    if (!*sw1) { *sw1 = 0x90; *sw2 = 0; }
    return 15;
}

static void req_sim_io(RIL_Token t, const RIL_SIM_IO_v6 *io)
{
    uint8_t buf[512];
    int sw1 = 0, sw2 = 0, n;
    switch (io->command) {
    case 176:   /* READ BINARY */
        n = sim_read(io->fileid, io->path, 0, io->p1 << 8 | io->p2, io->p3, &sw1, &sw2, buf,
                     sizeof(buf));
        break;
    case 178:   /* READ RECORD (absolute) */
        n = sim_read(io->fileid, io->path, io->p1, 0, io->p3, &sw1, &sw2, buf, sizeof(buf));
        break;
    case 192:   /* GET RESPONSE */
        n = sim_get_response(io->fileid, io->path, &sw1, &sw2, buf);
        break;
    default:
        ALOGW("SIM_IO command %d not supported", io->command);
        RIL_onRequestComplete(t, RIL_E_REQUEST_NOT_SUPPORTED, NULL, 0);
        return;
    }
    if (n < 0) {
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    RIL_SIM_IO_Response r = { sw1, sw2, hexstr(buf, n) };
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
    free(r.simResponse);
}

static void req_imsi(RIL_Token t)
{
    uint8_t b[16];
    int sw1, sw2;
    int n = sim_read(0x6f07, "3F007FFF", 0, 0, 0, &sw1, &sw2, b, sizeof(b));
    if (n < 3 || sw1 != 0x90) {
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    char imsi[20];
    int k = 0, len = b[0];
    for (int i = 1; i <= len && i < n && k < 18; i++) {
        int lo = b[i] & 0xf, hi = b[i] >> 4;
        if (i > 1 && lo <= 9) imsi[k++] = '0' + lo;
        if (hi <= 9) imsi[k++] = '0' + hi;
    }
    imsi[k] = 0;
    RIL_onRequestComplete(t, RIL_E_SUCCESS, imsi, sizeof(char *));
}

/* ---- device ----------------------------------------------------------------- */

static void req_serial(RIL_Token t, int which)
{
    struct qmi_msg req, resp;
    qmi_init(&req, DMS_GET_SERIALS);
    if (call(&s_dms, &req, &resp)) {
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    char *imei = tlv_str(&resp, 0x11), *svn = tlv_str(&resp, 0x13), *esn = tlv_str(&resp, 0x10),
         *meid = tlv_str(&resp, 0x12);
    if (which == RIL_REQUEST_DEVICE_IDENTITY) {
        char *r[4] = { imei, svn, esn, meid };
        RIL_onRequestComplete(t, RIL_E_SUCCESS, r, sizeof(r));
    } else {
        char *v = which == RIL_REQUEST_GET_IMEISV ? svn : imei;
        RIL_onRequestComplete(t, v ? RIL_E_SUCCESS : RIL_E_GENERIC_FAILURE, v, sizeof(char *));
    }
    free(imei); free(svn); free(esn); free(meid);
}

static void req_baseband(RIL_Token t)
{
    struct qmi_msg req, resp;
    qmi_init(&req, DMS_GET_REV_ID);
    char *v = NULL;
    if (!call(&s_dms, &req, &resp)) v = tlv_str(&resp, 0x01);
    RIL_onRequestComplete(t, v ? RIL_E_SUCCESS : RIL_E_GENERIC_FAILURE, v, sizeof(char *));
    free(v);
}

static int get_oper_mode(void)
{
    struct qmi_msg req, resp;
    qmi_init(&req, DMS_GET_OPER_MODE);
    if (call(&s_dms, &req, &resp)) return -1;
    uint16_t l;
    const uint8_t *v = qmi_tlv(&resp, 0x01, &l);
    return v && l >= 1 ? v[0] : -1;
}

static void req_radio_power(RIL_Token t, int on)
{
    s_want_on = on;
    struct qmi_msg req, resp;
    qmi_init(&req, DMS_SET_OPER_MODE);
    qmi_add_u8(&req, 0x01, on ? 0 : 1);     /* online / low power */
    if (call(&s_dms, &req, &resp)) {
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
    set_radio(on ? RADIO_STATE_ON : RADIO_STATE_OFF);
}

/* ---- network ------------------------------------------------------------------- */

struct reg {
    int state;          /* RIL: 0 not, 1 home, 2 searching, 3 denied, 4 unknown, 5 roaming */
    int ps;             /* packet attached */
    int tech;           /* RIL_RadioTechnology */
    int mcc, mnc, mnc3;
    char name[64];
};

static int map_tech(const uint8_t *ifs, int n)
{
    int best = 0;
    for (int i = 0; i < n; i++) {
        int t = 0;
        switch (ifs[i]) {
        case 0x04: t = RADIO_TECH_GSM; break;
        case 0x05: t = RADIO_TECH_UMTS; break;
        case 0x09: t = RADIO_TECH_UMTS; break;      /* TD-SCDMA */
        case 0x08: case 0x0c: t = RADIO_TECH_LTE; break;   /* NR shown as LTE */
        }
        if (t == RADIO_TECH_LTE || (t && best != RADIO_TECH_LTE && t > best)) best = t;
    }
    return best;
}

static int read_reg(struct reg *r)
{
    struct qmi_msg req, resp;
    memset(r, 0, sizeof(*r));
    r->state = 4;
    qmi_init(&req, NAS_GET_SERVING_SYS);
    if (call(&s_nas, &req, &resp)) return -1;
    uint16_t l;
    const uint8_t *v = qmi_tlv(&resp, 0x01, &l);
    if (!v || l < 5) return -1;
    int nifs = l - 5 < v[4] ? l - 5 : v[4];       /* before l is reused */
    int roam = 1;
    const uint8_t *ro = qmi_tlv(&resp, 0x10, &l);
    if (ro && l >= 1) roam = ro[0] == 0;            /* 0 = roaming on */
    switch (v[0]) {
    case 1: r->state = roam ? 5 : 1; break;
    case 2: r->state = 2; break;
    case 3: r->state = 3; break;
    case 0: r->state = 0; break;
    default: r->state = 4;
    }
    r->ps = v[2] == 1;
    r->tech = map_tech(v + 5, nifs);
    const uint8_t *pl = qmi_tlv(&resp, 0x12, &l);
    if (pl && l >= 5) {
        r->mcc = pl[0] | pl[1] << 8;
        r->mnc = pl[2] | pl[3] << 8;
        int dl = pl[4] < l - 5 ? pl[4] : l - 5;
        if (dl > 63) dl = 63;
        memcpy(r->name, pl + 5, dl);
        r->name[dl] = 0;
        for (int i = 0; i < dl; i++)            /* not ASCII: use the numeric id */
            if ((unsigned char)r->name[i] < 0x20 || (unsigned char)r->name[i] > 0x7e) { r->name[0] = 0; break; }
    }
    const uint8_t *m3 = qmi_tlv(&resp, 0x1c, &l);
    if (m3 && l >= 5) r->mnc3 = m3[4];
    else r->mnc3 = r->mnc >= 100;
    return 0;
}

static void numeric(const struct reg *r, char *out)
{
    if (r->mnc3) sprintf(out, "%03d%03d", r->mcc, r->mnc);
    else sprintf(out, "%03d%02d", r->mcc, r->mnc);
}

static int registered(const struct reg *r) { return r->state == 1 || r->state == 5; }

static void req_operator(RIL_Token t)
{
    struct reg r;
    char num[8];
    char *resp[3] = { NULL, NULL, NULL };
    if (!read_reg(&r) && registered(&r) && r.mcc) {
        numeric(&r, num);
        resp[0] = resp[1] = r.name[0] ? r.name : num;
        resp[2] = num;
    }
    RIL_onRequestComplete(t, RIL_E_SUCCESS, resp, sizeof(resp));
}

static void req_reg_state(RIL_Token t, int data)
{
    struct reg r;
    char st[4], tech[4];
    if (read_reg(&r)) r.state = 4;
    int state = r.state;
    if (data && registered(&r) && !r.ps) state = 0;
    sprintf(st, "%d", state);
    sprintf(tech, "%d", r.tech);
    if (data) {
        char *resp[6] = { st, NULL, NULL, tech, NULL, "4" };   /* MAX_CALLS */
        RIL_onRequestComplete(t, RIL_E_SUCCESS, resp, sizeof(resp));
    } else {
        char *resp[15] = { st, NULL, NULL, tech };
        RIL_onRequestComplete(t, RIL_E_SUCCESS, resp, sizeof(resp));
    }
}

static void read_signal(RIL_SignalStrength_v6 *s)
{
    memset(s, 0, sizeof(*s));
    s->GW_SignalStrength.signalStrength = 99;
    s->GW_SignalStrength.bitErrorRate = -1;
    s->CDMA_SignalStrength.dbm = -1;
    s->CDMA_SignalStrength.ecio = -1;
    s->EVDO_SignalStrength.dbm = -1;
    s->EVDO_SignalStrength.ecio = -1;
    s->EVDO_SignalStrength.signalNoiseRatio = -1;
    s->LTE_SignalStrength.signalStrength = 99;
    s->LTE_SignalStrength.rsrp = 0x7fffffff;
    s->LTE_SignalStrength.rsrq = 0x7fffffff;
    s->LTE_SignalStrength.rssnr = 0x7fffffff;
    s->LTE_SignalStrength.cqi = 0x7fffffff;
    struct qmi_msg req, resp;
    qmi_init(&req, NAS_GET_SIG_INFO);
    if (call(&s_nas, &req, &resp)) return;
    uint16_t l;
    const uint8_t *v;
    int rssi = 0;
    if ((v = qmi_tlv(&resp, 0x12, &l)) && l >= 1) rssi = (int8_t)v[0];          /* GSM */
    if ((v = qmi_tlv(&resp, 0x13, &l)) && l >= 1) rssi = (int8_t)v[0];          /* WCDMA */
    if ((v = qmi_tlv(&resp, 0x14, &l)) && l >= 6) {                             /* LTE */
        rssi = (int8_t)v[0];
        s->LTE_SignalStrength.rsrq = -(int8_t)v[1];
        s->LTE_SignalStrength.rsrp = -(int16_t)(v[2] | v[3] << 8);
        s->LTE_SignalStrength.rssnr = (int16_t)(v[4] | v[5] << 8);
    } else if ((v = qmi_tlv(&resp, 0x17, &l)) && l >= 4) {                      /* NR5G */
        s->LTE_SignalStrength.rsrp = -(int16_t)(v[0] | v[1] << 8);
        s->LTE_SignalStrength.rssnr = (int16_t)(v[2] | v[3] << 8);
    }
    if (rssi) {
        int asu = (rssi + 113) / 2;
        if (asu < 0) asu = 0;
        if (asu > 31) asu = 31;
        s->GW_SignalStrength.signalStrength = asu;
        if (s->LTE_SignalStrength.rsrp != 0x7fffffff) s->LTE_SignalStrength.signalStrength = asu;
    }
}

/* ---- data calls ---------------------------------------------------------------- */
/*
 * The data path is the stock one: IPA (rmnet_ipa0) with the rmnet_dataN
 * links on it, which the stock netmgrd (kkdata.sh) creates, binding a WDS
 * client to each mux id (rmnet_dataN = mux N + 1, IPA endpoint: type 4
 * "embedded", interface 1) and setting the data format. When a call on that
 * mux comes up, netmgrd brings the link up and gives it the address. So a call
 * here is a WDS client of its own, bound to the call's mux, that starts the
 * network; the call lives as long as that client. IPv4 only for now.
 */
#define MAX_CALLS 4

struct dcall {
    struct qmi_svc wds;
    int active;
    uint32_t handle;
    char ifname[16], addr[24], dns[40], gw[16];
};
static struct dcall s_calls[MAX_CALLS] = { [0 ... MAX_CALLS - 1] = { .wds = { .fd = -1 } } };
static int s_last_fail = PDP_FAIL_NONE;

static void ipv4(const struct qmi_msg *m, uint8_t t, char *out, size_t n)
{
    uint16_t l;
    const uint8_t *v = qmi_tlv(m, t, &l);
    out[0] = 0;
    if (v && l == 4) snprintf(out, n, "%u.%u.%u.%u", v[3], v[2], v[1], v[0]);
}

static void call_close(struct dcall *c)
{
    qmi_close(&c->wds);
    c->wds.fd = -1;
    c->active = 0;
}

static void fill_resp(RIL_Data_Call_Response_v6 *r, int i)
{
    struct dcall *c = &s_calls[i];
    memset(r, 0, sizeof(*r));
    r->suggestedRetryTime = -1;
    r->cid = i + 1;
    r->active = 2;
    r->type = "IP";
    r->ifname = c->ifname;
    r->addresses = c->addr;
    r->dnses = c->dns;
    r->gateways = c->gw;
}

static void report_calls(RIL_Token t)
{
    RIL_Data_Call_Response_v6 r[MAX_CALLS];
    int n = 0;
    for (int i = 0; i < MAX_CALLS; i++)
        if (s_calls[i].active) fill_resp(&r[n++], i);
    if (t) RIL_onRequestComplete(t, RIL_E_SUCCESS, n ? r : NULL, n * sizeof(r[0]));
    else RIL_onUnsolicitedResponse(RIL_UNSOL_DATA_CALL_LIST_CHANGED, n ? r : NULL, n * sizeof(r[0]));
}

static void setup_fail(RIL_Token t, int cause)
{
    RIL_Data_Call_Response_v6 r;
    memset(&r, 0, sizeof(r));
    r.status = s_last_fail = cause;
    r.suggestedRetryTime = -1;
    r.type = r.ifname = r.addresses = r.dnses = r.gateways = "";
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
}

static void req_setup_data(RIL_Token t, char **d, size_t n)
{
    const char *apn = n > 2 * sizeof(char *) ? d[2] : NULL;
    const char *user = n > 3 * sizeof(char *) ? d[3] : NULL;
    const char *pass = n > 4 * sizeof(char *) ? d[4] : NULL;
    int auth = n > 5 * sizeof(char *) && d[5] ? atoi(d[5]) : 0;
    int i;
    for (i = 0; i < MAX_CALLS && (s_calls[i].active || s_calls[i].wds.fd >= 0); i++) ;
    if (i == MAX_CALLS) { setup_fail(t, PDP_FAIL_INSUFFICIENT_RESOURCES); return; }
    struct dcall *c = &s_calls[i];
    struct qmi_msg req, resp;
    if (qmi_open(&c->wds, QMI_SVC_WDS, 2000)) { c->wds.fd = -1; setup_fail(t, PDP_FAIL_ERROR_UNSPECIFIED); return; }
    static const uint32_t ep[2] = { 4, 1 };     /* IPA, embedded endpoint 1 */
    qmi_init(&req, WDS_BIND_MUX);
    qmi_add(&req, 0x10, ep, sizeof(ep));
    qmi_add_u8(&req, 0x11, i + 1);
    if (call(&c->wds, &req, &resp)) { call_close(c); setup_fail(t, PDP_FAIL_ERROR_UNSPECIFIED); return; }

    qmi_init(&req, WDS_START_NETWORK);
    if (apn && apn[0]) qmi_add(&req, 0x14, apn, strlen(apn));
    if (auth) qmi_add_u8(&req, 0x16, auth);             /* bit 0 PAP, bit 1 CHAP: same values */
    if (user && user[0]) qmi_add(&req, 0x17, user, strlen(user));
    if (pass && pass[0]) qmi_add(&req, 0x18, pass, strlen(pass));
    qmi_add_u8(&req, 0x19, 4);                          /* IPv4 */
    int e = call_t(&c->wds, &req, &resp, 60000);
    if (e) {
        int cause = PDP_FAIL_ERROR_UNSPECIFIED;
        uint16_t l;
        const uint8_t *v = qmi_tlv(&resp, 0x11, &l);  /* verbose end reason: type, reason */
        if (e == -EIO && v && l >= 4 && (v[0] | v[1] << 8) == 6)   /* 3GPP: the 24.008 cause */
            cause = v[2] | v[3] << 8;
        ALOGW("data call (mux %d) failed: %d, cause %d", i + 1, e, cause);
        call_close(c);
        setup_fail(t, cause);
        return;
    }
    uint16_t l;
    const uint8_t *h = qmi_tlv(&resp, 0x01, &l);
    c->handle = h && l == 4 ? h[0] | h[1] << 8 | h[2] << 16 | (uint32_t)h[3] << 24 : 0;

    qmi_init(&req, WDS_GET_RUNTIME);
    qmi_add_u32(&req, 0x10, 0xffff);
    char a[16] = "", d1[16], d2[16], gw[16];
    int prefix = 32;
    if (!call(&c->wds, &req, &resp)) {
        ipv4(&resp, 0x1e, a, sizeof(a));
        ipv4(&resp, 0x15, d1, sizeof(d1));
        ipv4(&resp, 0x16, d2, sizeof(d2));
        ipv4(&resp, 0x20, gw, sizeof(gw));
        const uint8_t *m = qmi_tlv(&resp, 0x21, &l);
        if (m && l == 4) {
            uint32_t v = m[0] | m[1] << 8 | m[2] << 16 | (uint32_t)m[3] << 24;
            for (prefix = 0; v & 0x80000000u; v <<= 1) prefix++;
        }
    }
    if (!a[0]) {
        ALOGE("data call (mux %d): no IPv4 address", i + 1);
        call_close(c);
        setup_fail(t, PDP_FAIL_ERROR_UNSPECIFIED);
        return;
    }
    snprintf(c->ifname, sizeof(c->ifname), "rmnet_data%d", i);
    snprintf(c->addr, sizeof(c->addr), "%s/%d", a, prefix);
    snprintf(c->dns, sizeof(c->dns), "%s%s%s", d1, d1[0] && d2[0] ? " " : "", d2);
    snprintf(c->gw, sizeof(c->gw), "%s", gw);
    c->active = 1;
    /* netmgrd brings the link up on the same packet service indication: give
     * it a moment, the framework configures routes on it right away */
    char path[64];
    snprintf(path, sizeof(path), "/sys/class/net/%s/flags", c->ifname);
    for (int k = 0; k < 50; k++) {
        FILE *f = fopen(path, "r");
        unsigned fl = 0;
        if (f) { if (fscanf(f, "%x", &fl) != 1) fl = 0; fclose(f); }
        if (fl & 1) break;
        usleep(100000);
    }
    ALOGI("data call up on %s (mux %d)", c->ifname, i + 1);
    RIL_Data_Call_Response_v6 r;
    fill_resp(&r, i);
    RIL_onRequestComplete(t, RIL_E_SUCCESS, &r, sizeof(r));
}

static void req_deactivate_data(RIL_Token t, char **d)
{
    int i = d && d[0] ? atoi(d[0]) - 1 : -1;
    if (i >= 0 && i < MAX_CALLS && s_calls[i].wds.fd >= 0) {
        struct qmi_msg req, resp;
        qmi_init(&req, WDS_STOP_NETWORK);
        qmi_add_u32(&req, 0x01, s_calls[i].handle);
        call(&s_calls[i].wds, &req, &resp);
        call_close(&s_calls[i]);
        ALOGI("data call %d down", i + 1);
    }
    RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
}

/* packet service status indications: a call the network or modem ended */
static void check_calls(void)
{
    int changed = 0;
    for (int i = 0; i < MAX_CALLS; i++) {
        struct dcall *c = &s_calls[i];
        if (!c->active) continue;
        struct qmi_msg m;
        while (!qmi_recv(&c->wds, &m, 0)) {
            uint16_t l;
            const uint8_t *v = qmi_tlv(&m, 0x01, &l);
            if (m.type == QMI_IND && m.id == WDS_PKT_STATUS_IND && v && l >= 1 && v[0] == 1) {   /* 1 = disconnected */
                ALOGI("data call %d ended by the network (status %d)", i + 1, v[0]);
                call_close(c);
                changed = 1;
                break;
            }
        }
    }
    if (changed) report_calls(NULL);
}

static void drop_calls(void)
{
    int had = 0;
    for (int i = 0; i < MAX_CALLS; i++) {
        had |= s_calls[i].active;
        if (s_calls[i].wds.fd >= 0) call_close(&s_calls[i]);
    }
    if (had) report_calls(NULL);
}

/* ---- voice calls -------------------------------------------------------------------------------
 * QMI VOICE (svc 9). The modem does the calls on its own (on LTE by CS
 * fallback; no IMS on this side): we dial, answer and end them, and report
 * the modem's call list. The modem sends ALL_CALL_STATUS indications on every
 * change; a thread waits on the VOICE socket and hands each wake-up to the
 * libril event thread (RIL_requestTimedCallback), which reads them there, so
 * every QMI request stays on that one thread.
 *
 * RIL call indexes (GsmCallTracker uses 1..7) are slots mapped to the QMI
 * call ids. */
#define VOICE_IND_REGISTER    0x0003
#define VOICE_DIAL            0x0020
#define VOICE_END             0x0021
#define VOICE_ANSWER          0x0022
#define VOICE_START_DTMF      0x0029
#define VOICE_STOP_DTMF       0x002a
#define VOICE_ALL_CALL_IND    0x002e
#define VOICE_GET_ALL_CALLS   0x002f
#define VOICE_MANAGE_CALLS    0x0031
#define VOICE_BIND_SUB        0x0044

/* QMI call states */
enum { QS_ORIG = 1, QS_INCOMING, QS_CONV, QS_CC_IN_PROG, QS_ALERTING, QS_HOLD, QS_WAITING,
       QS_DISCONNECTING, QS_END, QS_SETUP, QS_PRE_ALERTING };

#define MAX_VCALLS 7
struct vcall {
    int id;                          /* QMI call id, 0 = slot free */
    int state, dir, type, mpty, als;
    int pi;                          /* number presentation */
    char number[84];
};
static struct qmi_svc s_voice = { .fd = -1 };
static struct vcall s_vc[MAX_VCALLS];    /* slot i = RIL index i + 1 */
static int s_last_call_fail = CALL_FAIL_NORMAL;
static volatile int s_voice_pending;     /* a wake-up is queued on the event thread */
static int s_mute;                       /* RIL_REQUEST_SET_MUTE, see set_mute */

static int vslot(int id, int alloc)
{
    for (int i = 0; i < MAX_VCALLS; i++)
        if (s_vc[i].id == id) return i;
    if (!alloc) return -1;
    for (int i = 0; i < MAX_VCALLS; i++)
        if (!s_vc[i].id) { memset(&s_vc[i], 0, sizeof(s_vc[i])); s_vc[i].id = id; return i; }
    return -1;
}

static int map_end_reason(int r)
{
    switch (r) {
    case 146: return CALL_FAIL_BUSY;                     /* user busy */
    case 153: case 150: return CALL_FAIL_UNOBTAINABLE_NUMBER;  /* invalid format, changed */
    case 157: case 160: case 209: return CALL_FAIL_CONGESTION;
    case 115: return CALL_FAIL_CALL_BARRED;
    case 21: case 22: case 0: return CALL_FAIL_ERROR_UNSPECIFIED;  /* no service, fade, offline */
    default: return CALL_FAIL_NORMAL;
    }
}

/* Call list from ALL_CALL_STATUS (info 0x01, numbers 0x10, end reasons 0x14)
 * or GET_ALL_CALL_INFO (0x10, 0x11, 0x15): replaces the whole table. Returns
 * 1 if anything changed, *ring = a new incoming call appeared. */
static int parse_calls(const struct qmi_msg *m, uint8_t t_info, uint8_t t_num, uint8_t t_end,
                       int *ring)
{
    struct vcall old[MAX_VCALLS];
    memcpy(old, s_vc, sizeof(old));
    uint16_t l;
    const uint8_t *v = qmi_tlv(m, t_info, &l);
    int seen[MAX_VCALLS] = { 0 }, have_info = v != NULL;
    if (v && l >= 1) {
        int n = v[0];
        for (int k = 0; k < n && 1 + 7 * (k + 1) <= l; k++) {
            const uint8_t *c = v + 1 + 7 * k;
            if (c[1] == QS_END) {          /* gone: drop it below */
                ALOGI("call %d ended", c[0]);
                continue;
            }
            int i = vslot(c[0], 1);
            if (i < 0) continue;
            seen[i] = 1;
            if (s_vc[i].state != c[1])
                ALOGI("call %d: state %d dir %d type %d mode %d", c[0], c[1], c[3], c[2], c[4]);
            s_vc[i].state = c[1];
            s_vc[i].type = c[2];
            s_vc[i].dir = c[3];
            s_vc[i].mpty = c[5];
            s_vc[i].als = c[6];
        }
    }
    /* numbers: n x (id, presentation, len, digits) */
    if ((v = qmi_tlv(m, t_num, &l)) && l >= 1) {
        int n = v[0];
        size_t o = 1;
        for (int k = 0; k < n && o + 3 <= l; k++) {
            int id = v[o], pi = v[o + 1], len = v[o + 2];
            if (o + 3 + len > l) break;
            int i = vslot(id, 0);
            if (i >= 0) {
                s_vc[i].pi = pi;
                if (len >= (int)sizeof(s_vc[i].number)) len = sizeof(s_vc[i].number) - 1;
                memcpy(s_vc[i].number, v + o + 3, len);
                s_vc[i].number[len] = 0;
            }
            o += 3 + v[o + 2];
        }
    }
    /* end reasons: n x (id, u16 reason) */
    if ((v = qmi_tlv(m, t_end, &l)) && l >= 1 && l == 1 + 3 * v[0]) {
        for (int k = 0; k < v[0]; k++) {
            int r = v[2 + 3 * k] | v[3 + 3 * k] << 8;
            ALOGI("call %d end reason %d", v[1 + 3 * k], r);
            s_last_call_fail = map_end_reason(r);
        }
    }
    for (int i = 0; i < MAX_VCALLS; i++)
        if (s_vc[i].id && !seen[i] && have_info) memset(&s_vc[i], 0, sizeof(s_vc[i]));
    *ring = 0;
    for (int i = 0; i < MAX_VCALLS; i++)
        if (s_vc[i].id && s_vc[i].state == QS_INCOMING &&
            !(old[i].id == s_vc[i].id && old[i].state == QS_INCOMING))
            *ring = 1;
    return memcmp(old, s_vc, sizeof(old)) != 0;
}

static void set_mute(int on);
static void voice_changed(int ring)
{
    int any = 0;
    for (int i = 0; i < MAX_VCALLS; i++) any |= s_vc[i].id;
    if (!any && s_mute) set_mute(0);
    RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_CALL_STATE_CHANGED, NULL, 0);
    if (ring) RIL_onUnsolicitedResponse(RIL_UNSOL_CALL_RING, NULL, 0);
}

static void voice_ind(const struct qmi_msg *m)
{
    if (m->type != QMI_IND) return;
    if (m->id == VOICE_ALL_CALL_IND) {
        int ring;
        /* a call that ends leaves the info TLV with only its END entry */
        if (parse_calls(m, 0x01, 0x10, 0x14, &ring)) voice_changed(ring);
    } else {
        ALOGI("voice indication 0x%04x", m->id);
    }
}

static void voice_ind_cb(void *ctx, struct qmi_svc *s, const struct qmi_msg *ind)
{
    (void)ctx; (void)s;
    voice_ind(ind);
}

static int vcall_req(struct qmi_msg *req, struct qmi_msg *resp)
{
    if (s_voice.fd < 0) return -ENOTCONN;
    int e = qmi_call(&s_voice, req, resp, TIMEOUT_MS, voice_ind_cb, NULL);
    if (e) {
        ALOGE("QMI voice msg 0x%04x: %s", req->id, strerror(-e));
        s_reset = 1;
        return e;
    }
    int r = qmi_result(resp);
    if (r) {
        ALOGW("QMI voice msg 0x%04x: error %d", req->id, r);
        return -EIO;
    }
    return 0;
}

static void refresh_calls(void)
{
    struct qmi_msg req, resp;
    int ring;
    qmi_init(&req, VOICE_GET_ALL_CALLS);
    if (!vcall_req(&req, &resp) && parse_calls(&resp, 0x10, 0x11, 0x15, &ring)) voice_changed(ring);
}

/* on the event thread: everything the modem sent on the VOICE socket */
static void voice_event(void *param)
{
    (void)param;
    struct qmi_msg m;
    int e;
    while (s_voice.fd >= 0 && !(e = qmi_recv(&s_voice, &m, 0))) voice_ind(&m);
    if (s_voice.fd >= 0 && e != -ETIMEDOUT && e != -EAGAIN) {
        ALOGE("QMI voice socket: %s", strerror(-e));
        s_reset = 1;
    }
    s_voice_pending = 0;
}

static void *voice_watch(void *arg)
{
    (void)arg;
    static const struct timeval now = { 0, 0 };
    for (;;) {
        int fd = s_voice.fd;
        if (fd < 0 || s_voice_pending) {
            usleep(50000);
            continue;
        }
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, 1000) > 0 && p.revents) {
            s_voice_pending = 1;
            RIL_requestTimedCallback(voice_event, NULL, &now);
        }
    }
    return NULL;
}

static int voice_open(void)
{
    if (qmi_open(&s_voice, QMI_SVC_VOICE, 2000)) return -1;
    struct qmi_msg req, resp;
    /* primary subscription, as for NAS (DSDS modem config) */
    qmi_init(&req, VOICE_BIND_SUB);
    qmi_add_u8(&req, 0x01, 0);
    if (vcall_req(&req, &resp)) ALOGE("voice bind subscription failed");
    /* call events (ALL_CALL_STATUS), DTMF, supplementary notifications */
    qmi_init(&req, VOICE_IND_REGISTER);
    qmi_add_u8(&req, 0x10, 1);
    qmi_add_u8(&req, 0x12, 1);
    qmi_add_u8(&req, 0x13, 1);
    if (vcall_req(&req, &resp)) ALOGE("voice indication register failed");
    return 0;
}

static void drop_vcalls(void)
{
    int had = 0;
    for (int i = 0; i < MAX_VCALLS; i++) had |= s_vc[i].id;
    memset(s_vc, 0, sizeof(s_vc));
    if (had) voice_changed(0);
}

static int ril_state(const struct vcall *c)
{
    switch (c->state) {
    case QS_CONV: return RIL_CALL_ACTIVE;
    case QS_HOLD: return RIL_CALL_HOLDING;
    case QS_ALERTING: return RIL_CALL_ALERTING;
    case QS_INCOMING: return RIL_CALL_INCOMING;
    case QS_WAITING: return RIL_CALL_WAITING;
    case QS_SETUP: return c->dir == 2 ? RIL_CALL_INCOMING : RIL_CALL_DIALING;
    default: return RIL_CALL_DIALING;   /* origination, cc in progress, pre-alerting */
    }
}

static void req_current_calls(RIL_Token t)
{
    refresh_calls();
    RIL_Call calls[MAX_VCALLS], *p[MAX_VCALLS];
    int n = 0;
    for (int i = 0; i < MAX_VCALLS; i++) {
        struct vcall *c = &s_vc[i];
        if (!c->id || c->state == QS_DISCONNECTING) continue;
        RIL_Call *r = &calls[n];
        memset(r, 0, sizeof(*r));
        r->state = ril_state(c);
        r->index = i + 1;
        r->toa = c->number[0] == '+' ? 145 : 129;
        r->isMpty = c->mpty;
        r->isMT = c->dir == 2;
        r->als = c->als;
        r->isVoice = 1;
        r->number = c->number;
        r->numberPresentation = c->pi == 4 ? 3 : c->pi > 2 ? 2 : c->pi;
        r->namePresentation = 2;
        p[n] = r;
        n++;
    }
    RIL_onRequestComplete(t, RIL_E_SUCCESS, n ? p : NULL, n * sizeof(RIL_Call *));
}

static void req_dial(RIL_Token t, const RIL_Dial *d)
{
    struct qmi_msg req, resp;
    if (!d || !d->address || !d->address[0]) {
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    qmi_init(&req, VOICE_DIAL);
    qmi_add(&req, 0x01, d->address, strlen(d->address));
    qmi_add_u8(&req, 0x10, 0);                          /* voice */
    if (d->clir == 1 || d->clir == 2)                   /* RIL invocation/suppression */
        qmi_add_u8(&req, 0x11, d->clir == 1 ? 2 : 1);   /* QMI 1 suppression, 2 invocation */
    s_last_call_fail = CALL_FAIL_NORMAL;
    if (vcall_req(&req, &resp)) {
        s_last_call_fail = CALL_FAIL_ERROR_UNSPECIFIED;
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    uint16_t l;
    const uint8_t *v = qmi_tlv(&resp, 0x10, &l);
    if (v && l >= 1) {
        int i = vslot(v[0], 1);
        if (i >= 0 && !s_vc[i].state) {
            s_vc[i].state = QS_ORIG;
            s_vc[i].dir = 1;
            snprintf(s_vc[i].number, sizeof(s_vc[i].number), "%s", d->address);
        }
        ALOGI("dialing, call %d", v[0]);
    }
    RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
}

static int end_call(int id)
{
    struct qmi_msg req, resp;
    qmi_init(&req, VOICE_END);
    qmi_add_u8(&req, 0x01, id);
    return vcall_req(&req, &resp);
}

static int manage_calls(int type)
{
    struct qmi_msg req, resp;
    qmi_init(&req, VOICE_MANAGE_CALLS);
    qmi_add_u8(&req, 0x01, type);
    return vcall_req(&req, &resp);
}

static int find_state(int s1, int s2, int s3)
{
    for (int i = 0; i < MAX_VCALLS; i++)
        if (s_vc[i].id && (s_vc[i].state == s1 || s_vc[i].state == s2 || s_vc[i].state == s3))
            return i;
    return -1;
}

static void voice_done(RIL_Token t, int e)
{
    RIL_onRequestComplete(t, e ? RIL_E_GENERIC_FAILURE : RIL_E_SUCCESS, NULL, 0);
    refresh_calls();
}

static void req_hangup(RIL_Token t, int index)
{
    int i = index - 1;
    if (i < 0 || i >= MAX_VCALLS || !s_vc[i].id) {
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    voice_done(t, end_call(s_vc[i].id));
}

/* the ringing call, else the held/waiting ones (CHLD=0) */
static void req_hangup_waiting_or_background(RIL_Token t)
{
    int i = find_state(QS_INCOMING, QS_INCOMING, QS_INCOMING);
    if (i >= 0 && find_state(QS_CONV, QS_HOLD, QS_HOLD) < 0) {
        voice_done(t, end_call(s_vc[i].id));
        return;
    }
    voice_done(t, manage_calls(0x01));
}

/* the active/dialing call(s); the held one resumes (CHLD=1) */
static void req_hangup_foreground(RIL_Token t)
{
    if (find_state(QS_HOLD, QS_WAITING, QS_HOLD) >= 0) {
        voice_done(t, manage_calls(0x02));
        return;
    }
    int e = -1;
    for (int i = 0; i < MAX_VCALLS; i++)
        if (s_vc[i].id && s_vc[i].state != QS_INCOMING && s_vc[i].state != QS_DISCONNECTING)
        {
            int r = end_call(s_vc[i].id);
            if (e) e = r;            /* success if any call could be ended */
        }
    voice_done(t, e);
}

static void req_answer(RIL_Token t)
{
    int i = find_state(QS_INCOMING, QS_INCOMING, QS_INCOMING);
    if (i < 0) {
        /* a waiting call while another is active: hold that, take this */
        if (find_state(QS_WAITING, QS_WAITING, QS_WAITING) >= 0) {
            voice_done(t, manage_calls(0x03));
            return;
        }
        RIL_onRequestComplete(t, RIL_E_GENERIC_FAILURE, NULL, 0);
        return;
    }
    struct qmi_msg req, resp;
    qmi_init(&req, VOICE_ANSWER);
    qmi_add_u8(&req, 0x01, s_vc[i].id);
    voice_done(t, vcall_req(&req, &resp));
}

static int active_id(void)
{
    int i = find_state(QS_CONV, QS_CONV, QS_CONV);
    if (i < 0) i = find_state(QS_ALERTING, QS_ORIG, QS_CC_IN_PROG);
    return i < 0 ? -1 : s_vc[i].id;
}

/* RIL mute: the phone app's mute button. kkagmd (voice graph) reads the
 * file; rild is in the audio group, which owns the directory. */
#define RIL_MUTE_FILE "/data/kksd/kkaudio/ril_mute"

static void set_mute(int on)
{
    s_mute = on;
    FILE *f = fopen(RIL_MUTE_FILE, "w");
    if (!f) {
        ALOGE("%s: %s", RIL_MUTE_FILE, strerror(errno));
        return;
    }
    fputs(on ? "1" : "0", f);
    fclose(f);
}

static int dtmf(int start, char digit)
{
    int id = active_id();
    if (id < 0) return -1;
    struct qmi_msg req, resp;
    uint8_t v[2] = { id, (uint8_t)digit };
    qmi_init(&req, start ? VOICE_START_DTMF : VOICE_STOP_DTMF);
    qmi_add(&req, 0x01, v, start ? 2 : 1);
    return vcall_req(&req, &resp);
}

static void req_dtmf(RIL_Token t, int request, const char *s)
{
    int e;
    if (request == RIL_REQUEST_DTMF_STOP)
        e = dtmf(0, 0);
    else if (!s || !s[0])
        e = -1;
    else if (request == RIL_REQUEST_DTMF_START)
        e = dtmf(1, s[0]);
    else {                       /* one tone: the modem plays it while started */
        e = dtmf(1, s[0]);
        if (!e) {
            usleep(150000);
            e = dtmf(0, 0);
        }
    }
    RIL_onRequestComplete(t, e ? RIL_E_GENERIC_FAILURE : RIL_E_SUCCESS, NULL, 0);
}

/* ---- connection, polling -------------------------------------------------------------- */

static void poll_state(void *param);

static int connect_qmi(void)
{
    if (s_dms.fd < 0 && qmi_open(&s_dms, QMI_SVC_DMS, 2000)) return -1;
    if (s_nas.fd < 0) {
        if (qmi_open(&s_nas, QMI_SVC_NAS, 2000)) return -1;
        /* The modem is set up DSDS (stock HW MBN): bind this client to the
         * primary subscription (NAS 0x45, 0 = primary) as stock qcril does,
         * or what an unbound client sees is not guaranteed to be SIM 1's. */
        struct qmi_msg req, resp;
        qmi_init(&req, 0x0045);
        qmi_add_u8(&req, 0x01, 0);
        if (call(&s_nas, &req, &resp)) ALOGE("NAS bind subscription failed");
        /* Voice domain "CS only" (the modem's config says "PS preferred",
         * i.e. VoLTE): with no IMS on this side the UE must not tell the
         * network it does voice over IMS, or incoming calls are routed to
         * IMS and never arrive (outgoing still worked by CS fallback). For
         * this power cycle only (change duration 0), not written to NV. */
        qmi_init(&req, 0x0033);
        uint8_t cs_only[4] = { 0, 0, 0, 0 };
        qmi_add(&req, 0x23, cs_only, 4);
        qmi_add_u8(&req, 0x17, 0);
        if (call(&s_nas, &req, &resp)) ALOGE("NAS voice domain CS only failed");
    }
    if (s_uim.fd < 0 && qmi_open(&s_uim, QMI_SVC_UIM, 2000)) return -1;
    if (s_voice.fd < 0 && voice_open()) return -1;
    ALOGI("QMI: DMS %u:%u NAS %u:%u UIM %u:%u", s_dms.node, s_dms.port, s_nas.node, s_nas.port,
          s_uim.node, s_uim.port);
    return 0;
}

static void poll_state(void *param)
{
    (void)param;
    static const struct timeval tv = { POLL_S, 0 }, retry = { 2, 0 };
    if (s_reset) {
        ALOGW("QMI connection lost (modem restart?), reconnecting");
        s_reset = 0;
        qmi_close(&s_dms); qmi_close(&s_nas); qmi_close(&s_uim); qmi_close(&s_voice);
        s_dms.fd = s_nas.fd = s_uim.fd = s_voice.fd = -1;
        drop_calls();
        drop_vcalls();
    }
    if (s_dms.fd < 0 || s_nas.fd < 0 || s_uim.fd < 0 || s_voice.fd < 0) {
        if (connect_qmi()) {
            RIL_requestTimedCallback(poll_state, NULL, &retry);
            return;
        }
    }
    /* the modem comes back from a restart (subsystem restart, crash) in low
     * power: put it back online if the framework wants the radio on, and
     * report the real state otherwise */
    int mode = get_oper_mode();
    if (mode > 0 && mode != 4 && s_want_on == 1) {
        struct qmi_msg req, resp;
        ALOGI("modem in mode %d, back online", mode);
        qmi_init(&req, DMS_SET_OPER_MODE);
        qmi_add_u8(&req, 0x01, 0);
        if (!call(&s_dms, &req, &resp)) mode = 0;
    }
    if (mode >= 0) set_radio(mode == 0 ? RADIO_STATE_ON : RADIO_STATE_OFF);
    struct card c;
    uint8_t sig[64];
    size_t sl = 0;
    if (!read_card(&c, sig, &sl) && (sl != s_card_sig_len || memcmp(sig, s_card_sig, sl))) {
        memcpy(s_card_sig, sig, sl);
        s_card_sig_len = sl;
        ALOGI("SIM status changed: card %d, %d apps", c.present, c.napps);
        RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_SIM_STATUS_CHANGED, NULL, 0);
    }
    if (s_radio == RADIO_STATE_ON) {
        struct reg r;
        char rs[64];
        if (!read_reg(&r)) {
            snprintf(rs, sizeof(rs), "%d %d %d %d %d %s", r.state, r.ps, r.tech, r.mcc, r.mnc, r.name);
            if (strcmp(rs, s_reg_sig)) {
                strcpy(s_reg_sig, rs);
                ALOGI("registration: %s", rs);
                RIL_onUnsolicitedResponse(RIL_UNSOL_RESPONSE_VOICE_NETWORK_STATE_CHANGED, NULL, 0);
            }
        }
        RIL_SignalStrength_v6 ss;
        read_signal(&ss);
        RIL_onUnsolicitedResponse(RIL_UNSOL_SIGNAL_STRENGTH, &ss, sizeof(ss));
    }
    check_calls();
    RIL_requestTimedCallback(poll_state, NULL, &tv);
}

/* ---- RIL interface ---------------------------------------------------------------------------- */

static void onRequest(int request, void *data, size_t datalen, RIL_Token t)
{
    if (s_radio == RADIO_STATE_UNAVAILABLE && request != RIL_REQUEST_GET_SIM_STATUS) {
        RIL_onRequestComplete(t, RIL_E_RADIO_NOT_AVAILABLE, NULL, 0);
        return;
    }
    switch (request) {
    case RIL_REQUEST_GET_SIM_STATUS: req_sim_status(t); break;
    case RIL_REQUEST_SIM_IO: req_sim_io(t, data); break;
    case RIL_REQUEST_GET_IMSI: req_imsi(t); break;
    case RIL_REQUEST_GET_IMEI:
    case RIL_REQUEST_GET_IMEISV:
    case RIL_REQUEST_DEVICE_IDENTITY: req_serial(t, request); break;
    case RIL_REQUEST_BASEBAND_VERSION: req_baseband(t); break;
    case RIL_REQUEST_RADIO_POWER: req_radio_power(t, ((int *)data)[0]); break;
    case RIL_REQUEST_OPERATOR: req_operator(t); break;
    case RIL_REQUEST_VOICE_REGISTRATION_STATE: req_reg_state(t, 0); break;
    case RIL_REQUEST_DATA_REGISTRATION_STATE: req_reg_state(t, 1); break;
    case RIL_REQUEST_SIGNAL_STRENGTH: {
        RIL_SignalStrength_v6 ss;
        read_signal(&ss);
        RIL_onRequestComplete(t, RIL_E_SUCCESS, &ss, sizeof(ss));
        break;
    }
    case RIL_REQUEST_GET_MUTE:
        RIL_onRequestComplete(t, RIL_E_SUCCESS, &s_mute, sizeof(s_mute));
        break;
    case RIL_REQUEST_SET_MUTE:
        set_mute(data && ((int *)data)[0]);
        RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
        break;
    case RIL_REQUEST_QUERY_NETWORK_SELECTION_MODE:
    case RIL_REQUEST_QUERY_TTY_MODE: {
        int v = 0;
        RIL_onRequestComplete(t, RIL_E_SUCCESS, &v, sizeof(v));
        break;
    }
    case RIL_REQUEST_GET_PREFERRED_NETWORK_TYPE: {
        int v = 9;  /* LTE/GSM/WCDMA */
        RIL_onRequestComplete(t, RIL_E_SUCCESS, &v, sizeof(v));
        break;
    }
    case RIL_REQUEST_VOICE_RADIO_TECH: {
        int v = RADIO_TECH_UMTS;
        RIL_onRequestComplete(t, RIL_E_SUCCESS, &v, sizeof(v));
        break;
    }
    case RIL_REQUEST_SETUP_DATA_CALL: req_setup_data(t, data, datalen); break;
    case RIL_REQUEST_DEACTIVATE_DATA_CALL: req_deactivate_data(t, data); break;
    case RIL_REQUEST_DATA_CALL_LIST: report_calls(t); break;
    case RIL_REQUEST_LAST_DATA_CALL_FAIL_CAUSE:
        RIL_onRequestComplete(t, RIL_E_SUCCESS, &s_last_fail, sizeof(s_last_fail));
        break;
    case RIL_REQUEST_GET_CURRENT_CALLS: req_current_calls(t); break;
    case RIL_REQUEST_DIAL: req_dial(t, data); break;
    case RIL_REQUEST_HANGUP: req_hangup(t, ((int *)data)[0]); break;
    case RIL_REQUEST_HANGUP_WAITING_OR_BACKGROUND: req_hangup_waiting_or_background(t); break;
    case RIL_REQUEST_HANGUP_FOREGROUND_RESUME_BACKGROUND: req_hangup_foreground(t); break;
    case RIL_REQUEST_SWITCH_WAITING_OR_HOLDING_AND_ACTIVE: voice_done(t, manage_calls(0x03)); break;
    case RIL_REQUEST_CONFERENCE: voice_done(t, manage_calls(0x05)); break;
    case RIL_REQUEST_UDUB: req_hangup_waiting_or_background(t); break;
    case RIL_REQUEST_ANSWER: req_answer(t); break;
    case RIL_REQUEST_LAST_CALL_FAIL_CAUSE:
        RIL_onRequestComplete(t, RIL_E_SUCCESS, &s_last_call_fail, sizeof(s_last_call_fail));
        break;
    case RIL_REQUEST_DTMF:
    case RIL_REQUEST_DTMF_START:
    case RIL_REQUEST_DTMF_STOP: req_dtmf(t, request, data); break;
    case RIL_REQUEST_GET_CELL_INFO_LIST:
    case RIL_REQUEST_GET_NEIGHBORING_CELL_IDS:
        RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
        break;
    case RIL_REQUEST_SCREEN_STATE:
    case RIL_REQUEST_SET_SUPP_SVC_NOTIFICATION:
    case RIL_REQUEST_REPORT_STK_SERVICE_IS_RUNNING:
    case RIL_REQUEST_SET_PREFERRED_NETWORK_TYPE:
    case RIL_REQUEST_SET_NETWORK_SELECTION_AUTOMATIC:
    case RIL_REQUEST_SET_UNSOL_CELL_INFO_LIST_RATE:
    case RIL_REQUEST_SET_INITIAL_ATTACH_APN:
    case RIL_REQUEST_SET_LOCATION_UPDATES:
    case RIL_REQUEST_GSM_SMS_BROADCAST_ACTIVATION:
    case RIL_REQUEST_GSM_SET_BROADCAST_SMS_CONFIG:
    case RIL_REQUEST_SET_TTY_MODE:
    case RIL_REQUEST_REPORT_SMS_MEMORY_STATUS:
        RIL_onRequestComplete(t, RIL_E_SUCCESS, NULL, 0);
        break;
    default:
        RIL_onRequestComplete(t, RIL_E_REQUEST_NOT_SUPPORTED, NULL, 0);
    }
}

static RIL_RadioState currentState(void) { return s_radio; }
static int onSupports(int requestCode) { (void)requestCode; return 1; }
static void onCancel(RIL_Token t) { (void)t; }
static const char *getVersion(void) { return "kkril-qmi 0.1"; }

static const RIL_RadioFunctions s_callbacks = {
    RIL_VERSION, onRequest, currentState, onSupports, onCancel, getVersion
};

const RIL_RadioFunctions *RIL_Init(const struct RIL_Env *env, int argc, char **argv)
{
    (void)argc; (void)argv;
    s_env = env;
    static const struct timeval now = { 0, 0 };
    RIL_requestTimedCallback(poll_state, NULL, &now);
    pthread_t th;
    if (pthread_create(&th, NULL, voice_watch, NULL)) ALOGE("voice thread failed");
    return &s_callbacks;
}
