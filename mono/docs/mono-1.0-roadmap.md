# Mono 1.0 开发与验收路线

基于 PR #6，不重写宏内核，不改 micro。每个 Goal 必须有工作代码、双架构回归、设计说明和独立提交；不能拿接口或 QEMU 代替功能或真机验证。

| Goal | 交付物 | 验收重点 |
|---|---|---|
| G15 | 公共构建、模式、诊断与基准 | Debug 双架构构建；Release 不跑自检；Verify 串口回归 |
| G16 | 系统调用用户内存权限 | 拒绝越权、跨页与溢出安全；换出页可用 |
| G17 | 页元数据与内核堆 | 引用、对齐、耗尽、泄漏、重复释放 |
| G18 | VMA/地址空间、ARM 4 KiB 页 | 权限、Guard Page、页表回收 |
| G19 | COW、两架构缺页与页面回收 | 父子隔离、低内存恢复、换页策略 |
| G20 | wait/waitpid、孤儿接管、PID | 退出状态只被合法父进程回收 |
| G21 | 运行队列、策略接口与调度统计 | 默认 RR；其他策略以实验方式验证 |
| G22 | ARM 抢占、临界区与同步 | 两个不主动 yield 的用户程序交替运行 |
| G23 | 通用块设备、RAM Disk 与 VirtIO | 容量、I/O 错误与回归；SD/MMC 随实板验证 |
| G24 | VFS 和路径/文件操作 | 文件、描述符、目录、挂载的生命周期 |
| G25 | 持久化与一致性 | 重启保留数据、失败恢复、不隐式格式化 |
| G26 | ELF32/64 与 W^X | 按段加载、拒绝坏镜像、argv、文件执行 |
| G27 | IPC 与 Shell | 阻塞管道、重定向与前后台控制 |
| G28 | HAL 与 ARM Cache | IRQ/时钟/MMIO 契约；缓存维护与一致性 |
| G29 | Z7-Lite 与 FPGA PL 驱动 | 实板串口、PL IRQ、/dev/fpga0、DMA |
| G30 | 性能与压力 | trace、延迟/吞吐、长时间资源回归 |

G17 → G18 → G19/G26；G20 → G21/G22/G27；G23 → G24 → G25，G24/G26 支持文件执行；G28 是 G29 的硬件前置依赖。G29 实板验收必须使用实际设备；此前串口样本不能证明新镜像通过。Release 1.0 在核心目标和实板均达标后再交付。

## G15：构建、诊断与冷启动基线

`make ARCH=riscv|arm MODE=release|debug|verify`：Release 保留既有产物路径；Debug 和 Verify 各自使用独立构建目录。Release 与 Debug 仅启动正常 init；Verify 在独立测试模块运行测试、调度演示和故障注入。正常启动 smoke 覆盖 Shell、文件读写和 fork，同时拒绝 Verify 日志标记。

`KASSERT` 面向必须成立的内核不变量，在所有模式中生效。故障诊断保留 ARM 的 LR/SPSR/相关故障寄存器，RISC-V 带整数寄存器与状态；致命错误统一走 `panic`。两架构 CI 用 `STRICT=1` 使编译警告失败，并运行 Clang 静态分析作为诊断。真实板卡上的异常表现不由 QEMU 认证。

`make ARCH=<arch> MODE=release release-smoke` 输出 QEMU 进程启动至第一个 `sh> ` 可见的毫秒数。CI 对每架构独立取三次，记录每次读数、中位数、编译器/QEMU 版本与主机架构。该指标包含模拟器启动和串口输出，只适合在相同工具链、相近负载与同一架构下对照；不作为固定延迟门槛，不等于真机延迟。

## G16：用户内存访问边界

系统调用只对用户范围内的叶映射复制：Sv39 解析 U/R/W/X；ARM short descriptor 同时解码 1 MiB section 与 4 KiB small page 的 AP/XN。用减法验证长度，拒绝溢出；短缓冲按页预检并分段复制；字符串遇到 NUL 即停止，不读未用的下一页。只对当前用户页表中的未映射页尝试懒分配或换入，拒绝向只读页写入，不把权限错误当缺页。无效缓冲返回 `OS_EFAULT`；已经写入的文件或终端字节数按短写返回。文件读仅在复制成功后更新偏移。

Verify 镜像检查用户只读页、内核页、未映射页、跨页读与跨页失败无写入、字符串长度及溢出；通过真实 shell syscall 验证无效指针不会吃掉文件数据，并在 RISC-V 实际对换出堆页写回。ARM 缺页和 flat 镜像改为独立 ELF 段（W^X）分别留在 G19 与 G26；尚未引入 COW。

## G17：页引用与内核堆

位图保留分配策略；每页新增独立的 16 位引用计数和用途状态。分配建立第一个引用，`pmm_page_get` 增加普通页引用，最后一次释放才归还位图。批量释放先验证每一页，再逐页减引用。元数据约为 128 KiB（RISC-V）/ 511 KiB（ARM）；固定 PMM 范围和单核关中断约束未变，没有引入 Buddy。

`kmalloc/kcalloc/kfree`：小对象使用 32–2048 B 的幂次大小类，每页有独立槽位状态；大对象使用连续物理页；结果按 16 B 对齐。空 slab 页立即归还 PMM。返回前验证大小溢出；释放拒绝未分配槽、内部指针、错误页用途及末尾 guard 损坏。guard 用于发现越界写，不代替内存隔离，也无法识别已经复用为同地址的新分配。首次动态使用方由后续 VMA 改造接入；不抢先改现有 PCB 布局。

主机测试覆盖页用途、引用和整段失败不释放；两架构 Verify 覆盖跨 slab 页分配、对齐、零填充、越界 guard、无效释放、分配失败和最终页计数还原。

## G18：统一 VMA 和地址空间

用户进程拥有一个内核堆分配的 `mm_struct`；当前维护三个 VMA：镜像、匿名堆、用户栈。VMA 定义有效范围和预期权限，物理权限仍由两架构各自的页表执行。镜像、fork 复制、切换与销毁共用同一实现，只保留各架构的上下文初始化。exec 先构造新地址空间再切换，失败不会修改旧地址空间。内核线程无 mm，只持内核页表。拆除时按 VMA 归还有效用户页，再释放所有中间页表和 mm 对象。

ARM 用户代码、栈和堆迁移到 4 KiB；不再为创建或 fork 分配两个连续 1 MiB 段。栈下方至少一页不映射，栈和堆不可执行。RISC-V 堆保留懒分配及 swap；ARM 的 sbrk 暂按页预分配，失败撤销新页；ARM 缺页留给 G19。flat 镜像仍为 RWX；ELF 分段 W^X 是 G26 的独立交付，不在这里声称已完成。

Verify 检查 guard、NX 栈、ARM 堆分配失败回滚；真实用户态验证 sbrk 扩展、缩小后再扩展零填充；原 fork/exec 分配失败逐点注入继续检查页表、进程槽和文件引用。

## G19：COW、双架构缺页与 Clock

fork 先构建子页表、为驻留用户页增加引用、为已换出堆页复制交换记录；所有分配成功后才把父页降为只读。写入依据 VMA 逻辑权限判断：合法写命中共享只读映射时复制，单一引用则原地恢复写权限。系统调用写缓冲走同一条 COW 路径；分配失败不篡改旧 PTE 或旧引用。零页的永久所有者保证任何进程都不能升级原页为可写。页表更新后刷新 TLB。

两架构匿名堆现在都懒分配。ARM data/prefetch abort 入口保存用户寄存器与重试地址，翻译、权限和访问标志异常由统一处理器分类；无效访问仍只终止对应用户进程。Clock 只回收堆 VMA：Sv39 用 A 位，ARM short descriptor 用 AFE 的 AF；最近访问先清位再给第二次机会。共享零页可直接丢弃，其余匿名页写入每进程有界的 RAM swap；镜像 VMA/栈不参与回收。文件映射尚未接入（ELF/VFS 在后续 Goal），RAM swap 不是持久交换设备；换出共享映射可能只减少一个引用，OOM 回收尝试有上界。

回归覆盖 COW 引用计数、低内存失败后重试、复制到用户页的隔离、共享零页、访问位复位、双架构 96 页用户程序、换入后数据、退出回收。实板 abort 和缓存一致性仍须 G28/G29 验收。

## G20：退出状态和父子关系

用户退出、用户异常、内核线程终止统一进入 `proc_terminate`。先清理 fd、swap 和用户地址空间，再发布退出状态；有父进程的僵尸不再被调度器抢先释放。退出者的孩子交给 init（exec 后仍是同一个 shell 进程）；init 不在时由内核清理不再可等待的孤儿。睡眠条件和退出唤醒在单核的关中断临界区内完成，避免丢唤醒，也不误唤醒正在等控制台输入的父进程。

`waitpid` 支持指定直接子进程、`-1` 任意子进程、`WNOHANG` 和可空退出状态指针。没有孩子返回 `OS_ECHILD`；坏状态指针返回 `OS_EFAULT`，保留僵尸供重试。PID 在正整数范围安全回绕、避开仍活着或尚未被回收的槽位。没有实现 POSIX 进程组、信号或编码后的 wait status。

Verify 覆盖 PID 回绕、失效退出状态地址后重试读取、shell 阻塞 waitpid、孤儿被 init 收养和回收。

## G21：运行队列、策略、定时睡眠

默认 RR 的 enqueue/dequeue/pick-next 都不扫 PCB；idle 不进入普通队列，已退出且无人等待的进程由延迟链表回收。每个进程维护自己的时间片、已运行 tick、分派次数、最大就绪等待；阻塞的定时任务按期限排队，时钟唤醒到期项。调度机制经 `sched_ops` 选择策略，`SCHED=fcfs|sjf|srtf|priority|mlfq|edf` 启用替代教学策略。后二者分别用多级反馈（3 级及周期提升）和绝对截止提示；需要估计或优先级的策略依赖内核提供的提示，并无自动运行时间预测或硬实时保证。ARM 的切换仍受安全点约束，IRQ 抢占属于 G22。

Verify 对每种构建策略分别检查队列次序、重复唤醒和两个真实定时睡眠，并跑正常 shell/文件/fork 路径。默认 RR 的产物路径不变；替代策略的路径追加策略名。

## G22：ARM 用户态 IRQ 抢占与同步

私有定时器完成 EOI 后才决定是否抢占。ARM IRQ 保存完整用户陷阱帧，先撤销共享 IRQ 栈帧，再切到进程的 SVC 栈调度；恢复用户 CPSR、PC、SP、LR 和通用寄存器。只在安全离开用户态时强制切换；内核保持安全点调度，持单核 IRQ spinlock 时禁止调度或睡眠。此模型不宣称支持 SMP 或任意内核态抢占。

Mutex 有所有者检查；Wait Queue 在 IRQ 排斥内完成登记、释放 mutex 和阻塞，唤醒后重新持锁。条件变量在谓词循环中使用、Completion 支持先完成后等待，RW Lock 让等待写者优先。原 FIFO 信号量保持直接移交。Verify 用 32 轮真实会合、读写锁互斥和完成通知检验同步，ARM RR 下两个 CPU-bound 用户进程在无 syscall 的循环内必须分别被定时器抢占。

## G23：块设备层与 RISC-V VirtIO Block

`block_device` 提供容量、注册、读写、flush；`bio_request` 在提交前验证区间和计数，后端返回完成状态与原始错误。缓存改为可绑定设备的写穿缓存，读取失败不发布缓存，写入失败将缓存项失效。当前根文件系统仍默认使用 RAM Disk；VirtIO 挂载、文件系统层错误传播和持久格式校验安排在 G24–G25。

RISC-V QEMU virt 增加 VirtIO 1.2 Modern MMIO 块设备驱动，握手并协商版本/只读/flush，建立一组描述符/avail/used 环，以有界轮询等待完成。当前单核一次服务一个请求，不宣称异步/中断驱动或多队列。Verify 仅使用临时 QEMU 测试盘并启动 snapshot，执行实际读、写、flush 及越界拒绝；不把用户磁盘当测试介质。SD/MMC 归入 Zynq 硬件交付，目前没有实板验收。

## G24：VFS、描述符与目录生命周期

VFS 从 cwd 逐级解析路径，支持相对路径及 `.`、`..`，跨过 root 与只读结构的 devfs 挂载点。文件对象和 fdtable 分离；dup 与 fork 共用打开文件位置，cwd 按 inode 而不是路径继承。实现 stat、unlink、rmdir、rename、lseek、dup、getdents、chdir 和 chmod。打开文件可在 unlink 后继续读写，最后一个打开引用释放后才回收 inode 和数据块。移除非空或正被进程当作 cwd 的目录失败；rename 不覆盖目标，拒绝目录循环；仅有单用户 mode 位权限，没有 UID/GID、硬链接和挂载命名空间。

OSFS v2 每 inode 有八个直接块和一个间接块，同时支持稀疏内容、边界短写、截断回收；镜像工具同步更新版本及布局。主机测试跨直接/间接边界和文件上限；QEMU 通过真实 syscall 覆盖跨目录改名、权限、删除后持有 fd、共享偏移、devfs 枚举。G25 才切换到已格式化设备并验证重启落盘。

## G25：持久根文件系统与重启恢复

默认 RAM 根按原方式显式初始化。RISC-V 可用 `make ROOTDEV=virtio` 构建持久根；只挂载现有 OSFS v2，缺盘、无效超级块或不一致的目录树拒绝启动，不会擅自格式化。明确创建新镜像需 `python3 tools/mkfs.py <new.img>`，已有文件不被覆盖。支持 `sync`/VirtIO FLUSH。挂载先验证几何布局、根目录和树结构，检查循环、重复名字、重复块、父关系与边界；从可达 inode 重建分配图，回收因断电留下的不可达 inode 和泄漏位图。不能归因的结构冲突拒绝挂载；还没有 redo journal，不承诺跨多块 rename 或掉电写入具有事务原子性。

`make verify-persist` 在独占临时盘上运行两次 QEMU：首启恢复不可达 inode 后写入并 flush，重启后实际读回；另验证损坏超级块的盘未被改写。主机测试还验证位图缺项可恢复；ARM 暂在 RAM 层复用同一 OSFS 逻辑，真机 SD/MMC 保留到硬件阶段。

## G26：ELF32/ELF64 装载，W^X 与 argv

两架构共享静态 ET_EXEC 解析器；按架构校验 ELF class/machine、表格范围、对齐、PT_LOAD 区间、入口与权限。拒绝动态链接、重叠页、可写且可执行的段与截断镜像。链接脚本独立生成 RX、R、RW 段，零填 BSS，用户栈 NX 并保持 16 字节对齐。exec 在旧地址空间内拷贝至多 8 个参数，再构造新页表与 argc/argv，成功后才切换；失败保留旧进程和文件描述符。原 init/sh 以内嵌 ELF 启动，RAM 根另外安装 /bin/hello、/bin/memtest 和 /bin/forktest 供文件执行；持久盘不自动改写 /bin。

Verify 覆盖无效 ELF 拒绝、指令页不可写、共享代码、栈 COW、argv、已初始化数据与 BSS；用真实文件执行 /bin/hello 并等待预期退出状态。不支持共享库、动态段、ASLR 或通用 POSIX exec 语义。

## G27：Pipe、重定向与前后台任务

pipe 两端各由一个独立文件对象持有，fork/dup 延长对应端生命周期；512 B 环形缓冲用条件变量阻塞空读/满写，最后写端关闭唤醒读者返回 EOF，最后读端关闭唤醒写者返回 EPIPE。用户指针通过 uaccess，失败的 pipe 创建释放两端。dup2 可把文件或管道接至标准输入/输出/错误；普通终端路径仍保留。

Shell 支持 `ls`、`cd`、单级管道、空格分隔的 `<`/`>`、末尾 `&`、`jobs` 和 `wait`。没有 POSIX job control/进程组、引号转义解释、管道级联或文件追加语义。Verify 通过真实指令 `echo one two > /tmp/piped`、`cat /tmp/piped | wc` 及后台任务，用户态还用超过容量的传输验证背压、EOF 和 EPIPE。

## G28：HAL 与 ARM cache

内核用统一 IRQ 注册/派发、时钟驱动和有序 MMIO。启动顺序为登记表、架构异常/控制器、内存、设备、进程，再开时钟和全局 IRQ。ARM 的 GIC 负责注册路由、claim 与 EOI；RISC-V 暂接 SBI timer，不声称具备 PLIC 外设路由。UART 与 VirtIO 使用同一 MMIO 接口，设备探测按平台后端执行，不假设完整设备树枚举。

ARM 每次更新页表执行 cache clean 和所需 TLB/屏障；新 L1/L2 在交给硬件前刷写。可执行页在装载及复制时同步指令流。仅在 `ARCH=arm ARM_DCACHE=1` 启用数据缓存并单独产物，默认真机镜像仍保持 D-cache 关闭。CI 只验证 QEMU 中此配置能启动、缺页、调度并运行用户程序；真正的缓存与 DMA 一致性必须用 Z7-Lite 验收，不能以 QEMU 代替。

## G29：Z7-Lite PL 软件接入与上板验收（实板待完成）

ARM 实现可选 AXI GPIO 驱动、可配置 PL MMIO 和 GIC SPI 路由，以及受输出位掩码约束的 `/dev/fpga0`。默认 build 不触碰 PL。CI 另起 mock registers 镜像，经用户系统调用验证值和中断计数，并交叉构建真实 GPIO 版本。参考 [Z7-Lite FPGA GPIO 验收](z7-lite-fpga-gpio.md)。真机启动、PL 引脚与中断、SD/MMC 原生持久化及 DMA 一致性尚未走通，不能标记 G29 或 Release 1.0 完成。

## G30：Trace、指标和压力回归

Verify 默认采集固定 128 条内核 trace；普通镜像关闭，`TRACE=1` 可单独开启。采集只写内存，旧记录覆盖并计数；打开 Shell 输入 `trace dump` 导出聚合和末尾事件。记录 syscall（含阻塞时间）、调度选择和 VM 切换（不等于纯寄存器切换成本）、IRQ 处理（不等于外部信号到入口的延迟）、PMM 分配、映射和 TLB 刷新、fork 驻留共享页、缺页、换入换出、实际块 I/O 与缓存统计。另记录最大连续空闲页、当前页表占用和最大就绪等待。ARM 用 Global Timer，计数频率按时钟配置标作标称；QEMU 读数不能作为真实板卡频率、延迟或吞吐承诺。

Verify 会跑 32 次真实 fork/wait 并让退出路径回收打开文件，检查 UI 无关的空闲页数不变。独立块基准记录各 64 KiB 顺序/置换顺序读取的原始 tick，RISC-V 跑临时 VirtIO 盘、ARM 跑 RAM 盘，结果不能跨设备直接比较。G15 的三轮 Release 启动到 Shell 测量继续保留；串口日志随矩阵保留。

G29 软件补充：Zynq SD0 增加 SDHCI PIO 卡初始化、容量、单扇区传输和写完成检查。提供 `ROOTDEV=sd` 持久根，用与 VirtIO 相同的临时镜像重启验收；物理 SD 接线、卡兼容、PL 和 DMA 仍需单独验证。

G29 软件补充：可选 AXI DMA simple 回环设备、专用物理缓冲和 ARM cache 维护已接入。CI 验证 mock 的失效/地址隔离和真实 syscall，可交叉构建带 GPIO/DMA 的专用镜像。真实 bitstream、PL310 配置、板上互连与外设仍需要 Z7-Lite 验证。

G30 补充验收：生命周期压力扩大到 128 轮；记录预定 timer 到处理的延迟（ARM 以私有定时器重装后的剩余计数估算，跨多个周期不可精确还原，不代表外部 PL IRQ）。顺序/置换 I/O 增加写入测量，只写与文件系统分离的易失 RAM 测试盘，或由 QEMU harness 创建、有特定标记且启用 snapshot 的 VirtIO 临时镜像；持久根不跑破坏性写基准。首轮双架构 Release 启动到 Shell 三轮中位数约 RISC-V 70.8 ms、ARM 124.6 ms，均含模拟器与串口，不能据此比较物理 CPU。[当轮 CI](https://github.com/JerryBlackoo/operating-systems-lab/actions/runs/47042684994)
