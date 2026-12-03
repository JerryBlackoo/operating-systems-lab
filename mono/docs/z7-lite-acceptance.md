# Z7-Lite 本轮验收

这份文档只适用于本轮带 `[verify] revision=` 的 ARM 验证镜像。此前的板级实录是历史证据，不替代新构建的真机测试。CI 提供 **z7-lite-validation-image**（`kernel.bin` 和 SHA-256 校验文件），以及分开的 ARM、RISC-V QEMU 串口日志。

1. 从本 PR 成功的 Actions 下载镜像；在解压目录运行 `sha256sum -c kernel.bin.sha256`。也可用干净 checkout 自建：`make -C mono ARCH=arm VERIFY=1 bin`，产物在 `mono/build/arm-verify/`。保留 commit 和镜像 SHA-256。
2. 复用已有、可启动的 Z7-Lite FAT 分区及 `BOOT.BIN`，不重分区、不刷固件、不改 U-Boot 环境。先备份旧 `kernel.bin`。从 `mono/` 执行 `SRC="$PWD/build/arm-verify/kernel.bin" bash tools/deploy-kernel-sd.sh /挂载目录` 做 dry-run；确认挂载目标后才由操作者加 `--apply`。使用 CI 下载的文件时，把 `SRC` 指到解压得到的文件。
3. 串口 UART0 用 **115200、8N1、无流控**。从上电前开始保存完整输出，打断 U-Boot 倒计时后执行：

   ```text
   fatload mmc 0:1 0x00100000 kernel.bin
   dcache flush
   icache flush
   go 0x00100020
   ```

4. 进入 `sh>` 后依次输入 `help`、`cat /motd`、`mkdir /smoke-dir` 和 `fork_test`。等待 child 与 parent、两个 scheduler worker、生产消费与 FIFO 测试的输出，再结束日志。正常重启即可回到原本启动路径。
5. 运行 `python3 mono/tools/check-board-log.py serial.log --revision <12位提交>`。提交串口原件、板型、镜像 SHA-256 和程序输出。检查器只验证提供的日志内容，不证明日志来自物理设备；物理来源由上板操作者记录。没有新板载日志时，这一步状态为 **待上板**。

历史细节见 [Z7-Lite SD/U-Boot 实录](Z7-Lite-SD卡经U-Boot启动内核实录.md)。
