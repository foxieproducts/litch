#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define BLE_HS_ENOMEM 7
#define BLE_HS_ETIMEOUT_HCI 19
#define OP_REQUEST 0x12
#define OP_RESPONSE 0x13

struct os_mbuf;
struct os_mbuf_pkthdr { struct os_mbuf *mbuf; struct os_mbuf_pkthdr *omp_next; };
struct os_mbuf { uint8_t *om_data; uint16_t om_len; struct os_mbuf_pkthdr *header; bool consumed; };
struct os_mbuf_queue { struct os_mbuf_pkthdr *head; struct os_mbuf_pkthdr *tail; };
struct ble_hs_conn { bool client_att_busy; struct os_mbuf_queue att_tx_q; };
struct ble_l2cap_chan { int unused; };
#define STAILQ_FIRST(q) ((q)->head)
#define STAILQ_REMOVE_HEAD(q, field) do { (q)->head=(q)->head->field; if (!(q)->head) (q)->tail=NULL; } while (0)
#define STAILQ_INSERT_TAIL(q, item, field) do { (item)->field=NULL; if ((q)->tail) (q)->tail->field=(item); else (q)->head=(item); (q)->tail=(item); } while (0)
#define OS_MBUF_PKTHDR_TO_MBUF(h) ((h)->mbuf)
#define OS_MBUF_PKTHDR(m) ((m)->header)
#define BLE_HS_DBG_ASSERT_EVAL(expr) ((void)(expr))
#define BLE_EATT_LOG_DEBUG(...) ((void)0)
#define OS_MBUF_PKTLEN(m) ((m)->om_len)

static int tx_result, tx_calls, tx_consumed;
static int ble_att_is_request_op(uint8_t op) { return op == OP_REQUEST; }
static void ble_att_inc_tx_stat(uint8_t op) { (void)op; }
static void ble_att_truncate_to_mtu(struct ble_l2cap_chan *chan, struct os_mbuf *om) { (void)chan; (void)om; }
static int ble_l2cap_tx(struct ble_hs_conn *conn, struct ble_l2cap_chan *chan, struct os_mbuf *om) {
    (void)conn; (void)chan; ++tx_calls; assert(!om->consumed); om->consumed=true; ++tx_consumed; return tx_result;
}

static int
/* PINNED_SOURCE_BEGIN */
ble_att_tx_with_conn(struct ble_hs_conn *conn, struct ble_l2cap_chan *chan, struct os_mbuf *txom)
{
    int rc;
    struct os_mbuf_pkthdr *omp;

    if (!txom) {
        if (conn->client_att_busy) {
            return 0;
        }
        omp = STAILQ_FIRST(&conn->att_tx_q);
        if (omp == NULL) {
            return 0;
        }
        STAILQ_REMOVE_HEAD(&conn->att_tx_q, omp_next);
        txom = OS_MBUF_PKTHDR_TO_MBUF(omp);
        BLE_EATT_LOG_DEBUG("%s: wakeup will send %p\n", __func__, txom);
    }

    BLE_HS_DBG_ASSERT_EVAL(txom->om_len >= 1);

    if (ble_att_is_request_op(txom->om_data[0])) {
        if (conn->client_att_busy) {
            BLE_EATT_LOG_DEBUG("ATT Queue %p, client busy %d\n", txom, conn->client_att_busy);
            STAILQ_INSERT_TAIL(&conn->att_tx_q, OS_MBUF_PKTHDR(txom), omp_next);
            return 0;
        }
        conn->client_att_busy = true;
    }

    ble_att_inc_tx_stat(txom->om_data[0]);

    ble_att_truncate_to_mtu(chan, txom);
    rc = ble_l2cap_tx(conn, chan, txom);
    assert(rc == 0);
    return rc;
}
/* PINNED_SOURCE_END */

static void reset(struct ble_hs_conn *conn, struct os_mbuf *om, struct os_mbuf_pkthdr *header,
                  uint8_t *data) {
    memset(conn, 0, sizeof(*conn)); memset(om, 0, sizeof(*om)); memset(header, 0, sizeof(*header));
    data[0]=OP_REQUEST; om->om_data=data; om->om_len=1; om->header=header; header->mbuf=om;
    tx_result=0; tx_calls=0; tx_consumed=0;
}

int main(void) {
    struct ble_hs_conn conn; struct ble_l2cap_chan chan={0};
    struct os_mbuf om, om2; struct os_mbuf_pkthdr hdr, hdr2;
    uint8_t data[1], data2[1]; int rc;

    reset(&conn,&om,&hdr,data); tx_result=BLE_HS_ENOMEM;
    rc=ble_att_tx_with_conn(&conn,&chan,&om);
    assert(rc==BLE_HS_ENOMEM && !conn.client_att_busy && tx_calls==1 && tx_consumed==1 && om.consumed);
    puts("direct hard error rolls back its new request busy flag");

    tx_result=0; reset(&conn,&om,&hdr,data);
    rc=ble_att_tx_with_conn(&conn,&chan,&om);
    assert(rc==0 && conn.client_att_busy && tx_calls==1 && tx_consumed==1);
    puts("successful request retains busy flag");

    reset(&conn,&om,&hdr,data); conn.client_att_busy=true;
    rc=ble_att_tx_with_conn(&conn,&chan,&om);
    assert(rc==0 && conn.client_att_busy && tx_calls==0 && !om.consumed && conn.att_tx_q.head==&hdr);
    puts("request while busy remains queued without changing in-flight state");

    reset(&conn,&om,&hdr,data); conn.client_att_busy=true; data[0]=OP_RESPONSE; tx_result=BLE_HS_ETIMEOUT_HCI;
    rc=ble_att_tx_with_conn(&conn,&chan,&om);
    assert(rc==BLE_HS_ETIMEOUT_HCI && conn.client_att_busy && tx_calls==1 && tx_consumed==1);
    puts("response hard error preserves unrelated in-flight request state");

    reset(&conn,&om,&hdr,data); memset(&om2,0,sizeof(om2)); memset(&hdr2,0,sizeof(hdr2));
    data2[0]=OP_REQUEST; om2.om_data=data2; om2.om_len=1; om2.header=&hdr2; hdr2.mbuf=&om2;
    STAILQ_INSERT_TAIL(&conn.att_tx_q,&hdr,omp_next);
    STAILQ_INSERT_TAIL(&conn.att_tx_q,&hdr2,omp_next); tx_result=BLE_HS_ETIMEOUT_HCI;
    rc=ble_att_tx_with_conn(&conn,&chan,NULL);
    assert(rc==BLE_HS_ETIMEOUT_HCI && !conn.client_att_busy && conn.att_tx_q.head==&hdr2 &&
           conn.att_tx_q.tail==&hdr2 && om.consumed && !om2.consumed && tx_calls==1 && tx_consumed==1);
    puts("queued HCI timeout consumes only failed item, leaves next queued, clears its busy flag");

    tx_result=0;
    rc=ble_att_tx_with_conn(&conn,&chan,NULL);
    assert(rc==0 && conn.client_att_busy && !conn.att_tx_q.head && om.consumed && om2.consumed &&
           tx_calls==2 && tx_consumed==2);
    puts("later response-driven wake sends next item without resetting the connection");
    return 0;
}
