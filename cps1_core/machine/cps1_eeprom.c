/*
 * CPS1 93C46 128-Byte Serial EEPROM (QSound boards: dino, punisher, wof)
 */

#include <string.h>
#include "cps1.h"

#define EEPROM_SIZE   128
#define SERIAL_BUFLEN 40

typedef struct {
    uint8_t data[EEPROM_SIZE];
    uint8_t serial_buf[SERIAL_BUFLEN];
    int32_t serial_count;
    int32_t data_bits;
    int32_t read_addr;
    int32_t clock_count;
    uint8_t latch;
    uint8_t reset_line;
    uint8_t clock_line;
    uint8_t sending;
    uint8_t locked;
    uint8_t pad[3];
} cps1_eeprom_t;

static cps1_eeprom_t ee;

void cps1_eeprom_init(void)
{
    memset(&ee, 0, sizeof(ee));
    memset(ee.data, 0xff, EEPROM_SIZE);
    ee.reset_line = 1;
    ee.clock_line = 1;
    ee.locked     = 0;
}

static int cmd_match(const uint8_t *buf, const char *cmd, int len)
{
    int i = 0;
    if (len != 4) return 0;
    for (i = 0; i < 4; i++) {
        if ((char)buf[i] != cmd[i]) return 0;
    }
    return 1;
}

static void eeprom_shift_in(int bit)
{
    if (ee.serial_count >= SERIAL_BUFLEN - 1) return;
    ee.serial_buf[ee.serial_count++] = bit ? '1' : '0';
    ee.serial_buf[ee.serial_count]   = 0;

    /* QSound 93C46: 4-bit cmd + 7-bit address (+ 8-bit data for write) */
    if (ee.serial_count == 11 && cmd_match(ee.serial_buf, "0110", 4)) {
        int addr = 0;
        for (int i = 4; i < 11; i++) addr = (addr << 1) | (ee.serial_buf[i] == '1');
        ee.data_bits   = ee.data[addr & 0x7f];
        ee.read_addr   = addr & 0x7f;
        ee.clock_count = 0;
        ee.sending     = 1;
        ee.serial_count = 0;
    } else if (ee.serial_count == 11 && cmd_match(ee.serial_buf, "0111", 4)) {
        int addr = 0;
        for (int i = 4; i < 11; i++) addr = (addr << 1) | (ee.serial_buf[i] == '1');
        if (!ee.locked) ee.data[addr & 0x7f] = 0x00;
        ee.serial_count = 0;
    } else if (ee.serial_count == 19 && cmd_match(ee.serial_buf, "0101", 4)) {
        int addr = 0, val = 0;
        for (int i = 4; i < 11; i++)  addr = (addr << 1) | (ee.serial_buf[i] == '1');
        for (int i = 11; i < 19; i++) val  = (val << 1)  | (ee.serial_buf[i] == '1');
        if (!ee.locked) ee.data[addr & 0x7f] = (uint8_t)val;
        ee.serial_count = 0;
    }
}

uint8_t cps1_eeprom_read_bit(void)
{
    if (ee.sending) {
        return (ee.data_bits & 0x80) ? 1u : 0u;
    }
    return 1u;
}

void cps1_eeprom_write_port(uint8_t data)
{
    uint8_t bit = data & 0x01u;
    uint8_t cs  = (data & 0x80u) ? 0u : 1u; /* active low CS in NJEMU: 0x80 -> CLEAR_LINE */
    uint8_t clk = (data & 0x40u) ? 1u : 0u;

    ee.latch = bit;

    if (cs && !ee.reset_line) {
        ee.serial_count = 0;
        ee.sending      = 0;
    }
    ee.reset_line = cs;

    if (clk && !ee.clock_line && !ee.reset_line) {
        if (ee.sending) {
            if (++ee.clock_count == 8) {
                ee.read_addr   = (ee.read_addr + 1) & 0x7f;
                ee.data_bits   = ee.data[ee.read_addr];
                ee.clock_count = 0;
            } else {
                ee.data_bits <<= 1;
            }
        } else {
            eeprom_shift_in(ee.latch);
        }
    }
    ee.clock_line = clk;
}

void cps1_eeprom_get(uint8_t out_data[128])
{
    memcpy(out_data, ee.data, EEPROM_SIZE);
}

void cps1_eeprom_set(const uint8_t in_data[128])
{
    memcpy(ee.data, in_data, EEPROM_SIZE);
}

int cps1_eeprom_save_state(const cps1_stream_io_t *io)
{
    return io->write(io->ctx, &ee, (uint32_t)sizeof(ee));
}

int cps1_eeprom_load_state(const cps1_stream_io_t *io)
{
    return io->read(io->ctx, &ee, (uint32_t)sizeof(ee));
}
