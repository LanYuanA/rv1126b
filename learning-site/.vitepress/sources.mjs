// 路径相对于 SDK，行号对应教材记录的内核基线。
const kernel = 'kernel-6.1/'
const isp = kernel + 'drivers/media/platform/rockchip/isp/'
const sensor = kernel + 'drivers/media/i2c/imx415.c'
export const sources = {
  'vfs-open': [kernel + 'fs/open.c', 863],
  'char-open': [kernel + 'fs/char_dev.c', 373],
  'misc-open': [kernel + 'drivers/char/misc.c', 100],
  'file-ops': [kernel + 'include/linux/fs.h', 2168],
  'sensor-video-ops': [sensor, 2862],
  'irq': [kernel + 'drivers/irqchip/irq-gic.c', 370],
  'vm': [kernel + 'mm/memory.c', 4138],
  'board-dts': [kernel + 'arch/arm64/boot/dts/rockchip/rv1126b-alientek.dtsi', 489],
  'power': [sensor, 2601],
  'i2c-controller': [kernel + 'drivers/i2c/busses/i2c-rk3x.c', 1965],

  'i2c-read': [sensor, 1408],
  'probe': [sensor, 3163],
  'mode': [sensor, 1487],
  'stream': [sensor, 2487],
  'notifier': [kernel + 'drivers/media/platform/rockchip/cif/dev.c', 2258],

  'video-open': [isp + 'capture.c', 1004],
  'done': [kernel + 'drivers/media/common/videobuf2/videobuf2-core.c', 1062],
  'hdr': [sensor, 2006],
  'vblank': [kernel + 'drivers/media/platform/rockchip/cif/capture.c', 13689],
  'rkaiq': ['external/camera_engine_rkaiq/rkaiq_3A_server/rkaiq_3A_server.cpp', 146],
  'bind': ['external/samples/simple_test/simple_vi_bind_vpss_bind_venc.c', 588],
}
