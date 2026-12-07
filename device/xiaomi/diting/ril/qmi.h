#ifndef KK_QMI_H
#define KK_QMI_H
/*
 * QMI over QRTR (AF_QIPCRTR): the modem's QMI services (UIM, NAS, DMS, WMS,
 * VOICE, WDS) are QRTR servers; no QMUX/CTL client ids are involved.
 * A message is a 7-byte header (type, txn, msg id, length) + TLVs.
 */
#include <stddef.h>
#include <stdint.h>

#define QMI_SVC_WDS   0x01
#define QMI_SVC_DMS   0x02
#define QMI_SVC_NAS   0x03
#define QMI_SVC_WMS   0x05
#define QMI_SVC_VOICE 0x09
#define QMI_SVC_UIM   0x0b

#define QMI_REQ  0
#define QMI_RESP 2
#define QMI_IND  4

struct qmi_svc {
    int fd;
    uint32_t service, node, port;
    uint16_t txn;
};

/* one TLV list being built / parsed */
struct qmi_msg {
    uint8_t type;
    uint16_t txn, id;
    uint8_t buf[8192];
    size_t len;                     /* bytes of TLVs in buf */
};

/* find the server for `service` (first one; QRTR instance ignored) */
int qmi_open(struct qmi_svc *s, uint32_t service, int timeout_ms);
void qmi_close(struct qmi_svc *s);

void qmi_init(struct qmi_msg *m, uint16_t id);
int qmi_add(struct qmi_msg *m, uint8_t t, const void *v, uint16_t len);
int qmi_add_u8(struct qmi_msg *m, uint8_t t, uint8_t v);
int qmi_add_u16(struct qmi_msg *m, uint8_t t, uint16_t v);
int qmi_add_u32(struct qmi_msg *m, uint8_t t, uint32_t v);

/* send a request, wait for its response (indications that arrive meanwhile
 * go to ind_cb if set). Returns 0 and fills resp, or -errno. */
typedef void (*qmi_ind_cb)(void *ctx, struct qmi_svc *s, const struct qmi_msg *ind);
int qmi_call(struct qmi_svc *s, struct qmi_msg *req, struct qmi_msg *resp, int timeout_ms,
             qmi_ind_cb cb, void *ctx);
/* read one message (response or indication); -ETIMEDOUT if none */
int qmi_recv(struct qmi_svc *s, struct qmi_msg *m, int timeout_ms);

/* TLV lookup: pointer to the value, *len = its length, NULL if absent */
const uint8_t *qmi_tlv(const struct qmi_msg *m, uint8_t t, uint16_t *len);
/* result TLV 0x02: 0 = success, else QMI error code (>0), -1 = missing */
int qmi_result(const struct qmi_msg *m);

/* every QRTR server the name service knows: cb(service, version, instance,
 * node, port) */
int qrtr_list(void (*cb)(void *ctx, uint32_t svc, uint32_t ver, uint32_t inst, uint32_t node,
                         uint32_t port), void *ctx, int timeout_ms);
#endif
