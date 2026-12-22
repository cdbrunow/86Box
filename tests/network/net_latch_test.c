/*
 * Tests of automation's latch of a network card's activity: every timer
 * tick that moved a frame sets it, whatever the status bar's light does.
 * Runs network_rx_queue() on a fake card, with the real indicator.c.
 */
#include "../../src/network/network.c"

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                        \
        }                                                                   \
    } while (0)

#define LIGHT_ON 0x80000000u

int
thread_wait_mutex(mutex_t *mutex)
{
    return 0;
}

int
thread_release_mutex(mutex_t *mutex)
{
    return 0;
}

void
pclog(const char *fmt, ...)
{
}

void
ui_notify(int what)
{
}

void
timer_on_auto(pc_timer_t *timer, double period)
{
}

static int
receive_packet(void *priv, uint8_t *data, int len)
{
    return len;
}

static void
notify_backend(void *priv)
{
}

static void
put_frame(netcard_t *card, int queue)
{
    uint8_t packet[64] = { 0 };

    CHECK(network_queue_put(&card->queues[queue], packet, sizeof(packet)));
}

/* What automation's `panel` would report, clearing it. */
static uint32_t
take(int card_num)
{
    return indicator_take_automation(IND_NETWORK, card_num, IND_ACCESS);
}

int
main(void)
{
    netcard_t *card = calloc(1, sizeof(*card));

    CHECK(card);
    for (unsigned i = 0; i < NET_QUEUE_COUNT; i++)
        network_queue_init(&card->queues[i]);
    card->queued_pkt.data    = calloc(1, NET_MAX_FRAME);
    card->rx                 = receive_packet;
    card->host_drv.notify_in = notify_backend;
    card->byte_period        = NET_PERIOD_10M;
    card->card_num           = 1;

    /* The first frame lights the light and sets both the UI and the latch. */
    put_frame(card, NET_QUEUE_RX);
    network_rx_queue(card);
    CHECK(card->led_timer & LIGHT_ON);
    CHECK(indicator_get(IND_NETWORK, 1) == IND_READ);
    CHECK(take(1) == IND_READ);
    CHECK(take(1) == 0);

    /* Frames received while it is lit set the latch each time. */
    for (int i = 0; i < 5; i++) {
        put_frame(card, NET_QUEUE_RX);
        network_rx_queue(card);
        CHECK(card->led_timer & LIGHT_ON);
        CHECK(take(1) == IND_READ);
    }

    /* So does a sent one, and one of each in the same tick; the status
       bar's light still shows only what lit it. */
    put_frame(card, NET_QUEUE_TX_VM);
    network_rx_queue(card);
    CHECK(take(1) == IND_WRITE);
    put_frame(card, NET_QUEUE_RX);
    put_frame(card, NET_QUEUE_TX_VM);
    network_rx_queue(card);
    CHECK(take(1) == IND_ACCESS);
    CHECK(indicator_get(IND_NETWORK, 1) == IND_READ);

    /* A tick that moves nothing sets nothing, and no other card is touched. */
    network_rx_queue(card);
    CHECK(take(1) == 0);
    CHECK(take(0) == 0);

    /* The light goes out after its 150 ms, as before. */
    card->led_timer = LIGHT_ON | 150000;
    network_rx_queue(card);
    CHECK(!(card->led_timer & LIGHT_ON));
    CHECK(indicator_get(IND_NETWORK, 1) == 0);
    CHECK(take(1) == 0);

    /* Frames dropped by an unplugged cable set nothing. */
    net_cards_conf[1].link_state |= NET_LINK_DOWN;
    put_frame(card, NET_QUEUE_RX);
    put_frame(card, NET_QUEUE_TX_VM);
    network_rx_queue(card);
    CHECK(network_queue_empty(&card->queues[NET_QUEUE_RX]));
    CHECK(network_queue_empty(&card->queues[NET_QUEUE_TX_VM]));
    CHECK(take(1) == 0);
    net_cards_conf[1].link_state &= ~NET_LINK_DOWN;

    /* An internal modem's card has no light, and sets nothing. */
    card->internal_modem = 1;
    put_frame(card, NET_QUEUE_RX);
    network_rx_queue(card);
    CHECK(take(1) == 0);
    card->internal_modem = 0;

    /* The latch alone never changes the UI's state; it ignores other flags
       and cards out of range. */
    indicator_latch_automation(IND_NETWORK, 1, IND_ACCESS | IND_EMPTY);
    CHECK(indicator_get(IND_NETWORK, 1) == 0);
    CHECK(take(1) == IND_ACCESS);
    indicator_latch_automation(IND_NETWORK, NET_CONF_MAX, IND_ACCESS);
    indicator_latch_automation(IND_NETWORK, -1, IND_ACCESS);

    return 0;
}
