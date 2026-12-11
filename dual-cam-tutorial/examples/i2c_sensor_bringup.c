/*
 * i2c_sensor_bringup.c - Port-From-Scratch Sensor I2C Register Probing Tool
 *
 * Demonstrates Step-0 hardware bring-up when porting an unadapted camera sensor
 * to a new Linux board: uses standard Linux i2c-dev (/dev/i2c-X) + I2C_RDWR
 * combined repeated-START transactions to read 16-bit register addresses directly
 * from Sony IMX415 on i2c-3 (CAM0) and i2c-4 (CAM1) at 7-bit address 0x1a.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int i2c_read_reg16(int fd, uint16_t addr7, uint16_t reg, uint8_t *val)
{
    uint8_t wbuf[2] = { (uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF) };
    uint8_t rbuf[1] = { 0 };
    struct i2c_msg msgs[2] = {
        { .addr = addr7, .flags = 0,        .len = 2, .buf = wbuf },
        { .addr = addr7, .flags = I2C_M_RD, .len = 1, .buf = rbuf },
    };
    struct i2c_rdwr_ioctl_data pkt = { .msgs = msgs, .nmsgs = 2 };
    if (ioctl(fd, I2C_RDWR, &pkt) < 0)
        return -errno;
    *val = rbuf[0];
    return 0;
}

static void probe_imx415(const char *bus_dev, uint16_t addr7)
{
    int fd = open(bus_dev, O_RDWR);
    if (fd < 0) {
        fprintf(stderr, "[%s] open failed: %s\n", bus_dev, strerror(errno));
        return;
    }
    /* Use I2C_SLAVE_FORCE when inspecting a bus already bound to a kernel driver;
     * on a brand-new unadapted board without a driver, I2C_SLAVE succeeds directly. */
    if (ioctl(fd, I2C_SLAVE_FORCE, addr7) < 0) {
        fprintf(stderr, "[%s] I2C_SLAVE_FORCE 0x%02x failed: %s\n", bus_dev, addr7, strerror(errno));
        close(fd);
        return;
    }

    uint8_t id = 0, standby = 0;
    uint8_t vmax[3] = {0}, shr0[3] = {0}, gain[2] = {0};
    int r = i2c_read_reg16(fd, addr7, 0x311A, &id);
    if (r < 0) {
        printf("[%s addr=0x%02x] READ 0x311A FAILED: %s (check power/xvclk/reset/pullup!)\n",
               bus_dev, addr7, strerror(-r));
        close(fd);
        return;
    }
    i2c_read_reg16(fd, addr7, 0x3000, &standby);
    i2c_read_reg16(fd, addr7, 0x3024, &vmax[0]);
    i2c_read_reg16(fd, addr7, 0x3025, &vmax[1]);
    i2c_read_reg16(fd, addr7, 0x3026, &vmax[2]);
    i2c_read_reg16(fd, addr7, 0x3050, &shr0[0]);
    i2c_read_reg16(fd, addr7, 0x3051, &shr0[1]);
    i2c_read_reg16(fd, addr7, 0x3052, &shr0[2]);
    i2c_read_reg16(fd, addr7, 0x3090, &gain[0]);
    i2c_read_reg16(fd, addr7, 0x3091, &gain[1]);

    uint32_t vmax_val = vmax[0] | ((uint32_t)vmax[1] << 8) | ((uint32_t)(vmax[2] & 0x0F) << 16);
    uint32_t shr0_val = shr0[0] | ((uint32_t)shr0[1] << 8) | ((uint32_t)(shr0[2] & 0x0F) << 16);
    uint32_t gain_val = gain[0] | ((uint32_t)(gain[1] & 0x03) << 8);

    printf("[%s addr=0x%02x] ChipID(0x311A)=0x%02X (%s) | Standby(0x3000)=0x%02X | VMAX=%u SHR0=%u GAIN_REG=%u (%.1f dB)\n",
           bus_dev, addr7, id, (id == 0xE0 ? "IMX415 OK" : "MISMATCH"),
           standby, vmax_val, shr0_val, gain_val, gain_val * 0.3);
    close(fd);
}

int main(void)
{
    printf("=== Raw I2C Bring-Up Probe (No V4L2 Dependency) ===\n");
    probe_imx415("/dev/i2c-3", 0x1a);
    probe_imx415("/dev/i2c-4", 0x1a);
    return 0;
}
