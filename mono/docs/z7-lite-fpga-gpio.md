# Z7-Lite FPGA GPIO 验收

默认 ARM 镜像不会访问 PL，也不会改变引脚状态。确认你用的是自己的 Z7-Lite 设计、PL bitstream 和正确的 PS 初始化配置后，再生成带 GPIO 的专用镜像：

```sh
make -C mono ARCH=arm MODE=verify FPGA_DEMO=zynq-gpio \
  FPGA_GPIO_BASE=0x41200000u FPGA_GPIO_IRQ=61 FPGA_GPIO_MASK=0u bin
```

示例地址与中断号是常见 Vivado 分配，不是这块实物的探测结果。应以 Address Editor 及实际 IRQ_F2P 连线为准。仅支持 Vivado AXI GPIO 单通道、启用中断；将 interrupt 连接到 PS GIC，确认 PL 时钟与复位。确保对应 AXI 地址无其他设备，禁止在未加载匹配 bitstream 时启动此专用镜像。默认 mask 为零，所有引脚输入；确认引脚方向、电平和外设后才可显式启用指定输出。不要用示例地址对未知 PL 做试探性写入。

参见 [Z7-Lite 基线验收](z7-lite-acceptance.md) 建立 U-Boot 与串口证据。先在 D-cache 关闭的默认配置验收，再另行验收缓存打开版本。物理验收至少包括：镜像 SHA256 与串口修订号；两轮冷启动；输入变化时设备返回 GPIO 值且 IRQ 计数增加；重复切换不产生中断风暴；不访问未配置输出。`/dev/fpga0` 读取两个 little-endian u32（GPIO 值、IRQ 计数），写入一个 u32（不得超出输出 mask）。仅支持寄存器 I/O；不把普通用户指针交给 DMA。原生 SD 与 PL DMA 软件路径见下文；两者当前均没有通过实板验证。

软件自测：`make -C mono ARCH=arm FPGA_DEMO=mock verify` 模拟寄存器、输出 mask 与中断确认，再由真实用户 syscall 读设备。它不模拟 AXI 时序、GIC 的 PL 线路或物理引脚。

## 原生 SD 块设备

可选的 ARM `ROOTDEV=sd` 经 Zynq SD0 的 SDHCI 走 1-bit PIO；仅挂载已格式化的 OSFS v2。默认 `SD_ROOT_LBA=0u` 仅适合独立的 raw OSFS 测试镜像，**不要**用它替换装有 U-Boot/FAT 的物理整卡。实际板载部署应先核对 SD0 接线和专用 OSFS 区域，明确填写以 512 B 为单位的起始 LBA；内核不读取分区表，也不主动格式化。尚未验证同一实卡的启动与文件持久化；QEMU 用临时镜像测试。驱动为 SD 协议，不是 eMMC 驱动。

## 可选 AXI DMA 回环

`FPGA_DMA=zynq FPGA_DMA_BASE=<Vivado 实际地址>` 启用独立 `/dev/fpgadma0`，默认关闭。按 [AMD PG021 的 Direct Register Mode](https://docs.amd.com/r/en-US/pg021_axi_dma/Direct-Register-Mode-Simple-DMA) 配置 simple DMA（禁用 SG）、32 位 AXI 地址、MM2S 到 S2MM 的 AXI Stream loopback，连接能访问 PS DDR 的口；链路需传递 TLAST/TKEEP、时钟和复位。默认只做轮询完成，不使用 DMA IRQ，也不编造物理 DMA 结果。驱动拒绝已开启 PL310 的环境，以免仅维护 L1 却错误声称外层一致。使用两页内核独占的 bounce buffer，TX clean，RX 先 clean/invalidate、结束再 invalidate；用户不能提交物理地址。长度 4–128 B，必须是 4 的倍数。写入成功后同一个进程可一次性读回；错误或超时不公开部分结果，复位失败会禁用设备并保留 DMA 页。

CI 中 `FPGA_DMA=mock` 经真实系统调用验证缓冲、错误和回环逻辑；CI 交叉构建参考地址的实板镜像，但不能只凭镜像名烧写到另一套 PL。真机验收应先测 D-cache 关闭回环、再测 L1 D-cache 打开回环；用多组图案和边界长度重复比对，并记录 SD/U-Boot 启动、GPIO 外部中断、DMA 结果与修订号。

专用镜像进入 Shell 后，先执行 `gpio`，改变实际输入后再次执行，记录值与 IRQ 计数；再执行 `dma_test`，比对 4、8、16、32、64、128 B 图案。使用 `tools/check-board-log.py serial.log --revision <rev> --fpga` 检查串口证据；使用带 D-cache 的镜像时加 `--dcache`。原生 SD 另取启动、`sync` 和重启后的读回日志；`--sd` 只验证前两者，重启需两份实际串口记录。
