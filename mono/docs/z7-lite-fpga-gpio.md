# Z7-Lite FPGA GPIO 验收

默认 ARM 镜像不会访问 PL，也不会改变引脚状态。确认你用的是自己的 Z7-Lite 设计、PL bitstream 和正确的 PS 初始化配置后，再生成带 GPIO 的专用镜像：

```sh
make -C mono ARCH=arm MODE=verify FPGA_DEMO=zynq-gpio \
  FPGA_GPIO_BASE=0x41200000u FPGA_GPIO_IRQ=61 FPGA_GPIO_MASK=0u bin
```

示例地址与中断号是常见 Vivado 分配，不是这块实物的探测结果。应以 Address Editor 及实际 IRQ_F2P 连线为准。仅支持 Vivado AXI GPIO 单通道、启用中断；将 interrupt 连接到 PS GIC，确认 PL 时钟与复位。确保对应 AXI 地址无其他设备，禁止在未加载匹配 bitstream 时启动此专用镜像。默认 mask 为零，所有引脚输入；确认引脚方向、电平和外设后才可显式启用指定输出。不要用示例地址对未知 PL 做试探性写入。

参见 [Z7-Lite 基线验收](z7-lite-acceptance.md) 建立 U-Boot 与串口证据。先在 D-cache 关闭的默认配置验收，再另行验收缓存打开版本。物理验收至少包括：镜像 SHA256 与串口修订号；两轮冷启动；输入变化时设备返回 GPIO 值且 IRQ 计数增加；重复切换不产生中断风暴；不访问未配置输出。`/dev/fpga0` 读取两个 little-endian u32（GPIO 值、IRQ 计数），写入一个 u32（不得超出输出 mask）。仅支持寄存器 I/O；不把普通用户指针交给 DMA。SD/MMC 原生驱动和 PL DMA 需单独接入真实硬件及匹配的 PL 设计，当前没有通过实板验证。

软件自测：`make -C mono ARCH=arm FPGA_DEMO=mock verify` 模拟寄存器、输出 mask 与中断确认，再由真实用户 syscall 读设备。它不模拟 AXI 时序、GIC 的 PL 线路或物理引脚。

## 原生 SD 块设备

可选的 ARM `ROOTDEV=sd` 经 Zynq SD0 的 SDHCI 走 1-bit PIO；仅挂载已格式化的 OSFS v2。默认 `SD_ROOT_LBA=0u` 仅适合独立的 raw OSFS 测试镜像，**不要**用它替换装有 U-Boot/FAT 的物理整卡。实际板载部署应先核对 SD0 接线和专用 OSFS 区域，明确填写以 512 B 为单位的起始 LBA；内核不读取分区表，也不主动格式化。尚未验证同一实卡的启动与文件持久化；QEMU 用临时镜像测试。驱动为 SD 协议，不是 eMMC 驱动。
