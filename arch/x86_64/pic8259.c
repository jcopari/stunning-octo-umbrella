#include "arch_halt.h"
#include "arch_init.h"
#include "hal_apic.h"

#include <stdbool.h>
#include <stdint.h>

#define PIC1_CMD UINT16_C(0x20)
#define PIC1_DATA UINT16_C(0x21)
#define PIC2_CMD UINT16_C(0xA0)
#define PIC2_DATA UINT16_C(0xA1)
#define PIC_IO_WAIT_PORT UINT16_C(0x80)

#define PIC_ICW1_INIT_ICW4 UINT8_C(0x11)
#define PIC_ICW2_MASTER_VEC UINT8_C(0x20)
#define PIC_ICW2_SLAVE_VEC UINT8_C(0x28)
#define PIC_ICW3_MASTER_IRQ2 UINT8_C(0x04)
#define PIC_ICW3_SLAVE_ID UINT8_C(0x02)
#define PIC_ICW4_8086 UINT8_C(0x01)
#define PIC_MASK_ALL UINT8_C(0xFF)

static void pic_io_wait(void) {
    arch_outb(PIC_IO_WAIT_PORT, 0U);
}

void hal_pic_mask_all(void) {
    arch_outb(PIC1_CMD, PIC_ICW1_INIT_ICW4);
    pic_io_wait();
    arch_outb(PIC2_CMD, PIC_ICW1_INIT_ICW4);
    pic_io_wait();

    arch_outb(PIC1_DATA, PIC_ICW2_MASTER_VEC);
    pic_io_wait();
    arch_outb(PIC2_DATA, PIC_ICW2_SLAVE_VEC);
    pic_io_wait();

    arch_outb(PIC1_DATA, PIC_ICW3_MASTER_IRQ2);
    pic_io_wait();
    arch_outb(PIC2_DATA, PIC_ICW3_SLAVE_ID);
    pic_io_wait();

    arch_outb(PIC1_DATA, PIC_ICW4_8086);
    pic_io_wait();
    arch_outb(PIC2_DATA, PIC_ICW4_8086);
    pic_io_wait();

    arch_outb(PIC1_DATA, PIC_MASK_ALL);
    pic_io_wait();
    arch_outb(PIC2_DATA, PIC_MASK_ALL);
    pic_io_wait();
}

bool arch_pic_is_masked(void) {
    return ((arch_inb(PIC1_DATA) == PIC_MASK_ALL) && (arch_inb(PIC2_DATA) == PIC_MASK_ALL)) != 0;
}
