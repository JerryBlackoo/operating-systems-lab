CLANG ?= clang
HOSTCC ?= cc
PYTHON ?= python3

.DELETE_ON_ERROR:
ARCH ?= riscv

# VERIFY=1 remains compatible with existing board/CI commands.
VERIFY ?= 0
MODE ?= $(if $(filter 1,$(VERIFY)),verify,release)
ifeq ($(filter $(MODE),release debug verify),)
$(error unsupported MODE=$(MODE); use release, debug or verify)
endif
ifneq ($(words $(MODE)),1)
$(error specify exactly one MODE)
endif
ifeq ($(VERIFY),1)
ifneq ($(MODE),verify)
$(error VERIFY=1 requires MODE=verify)
endif
endif
STRICT ?= 0
VERIFY_REV ?= $(shell git rev-parse --short=12 HEAD 2>/dev/null || printf unknown)
SCHED ?= rr
SCHED_rr := 0
SCHED_fcfs := 1
SCHED_sjf := 2
SCHED_srtf := 3
SCHED_priority := 4
SCHED_mlfq := 5
SCHED_edf := 6
ifeq ($(SCHED_$(SCHED)),)
$(error unsupported SCHED=$(SCHED))
endif
ROOTDEV ?= ram
SD_ROOT_LBA ?= 0u
ifeq ($(ROOTDEV),virtio)
ifneq ($(ARCH),riscv)
$(error ROOTDEV=virtio currently requires ARCH=riscv)
endif
ROOT_FLAGS := -DMONO_ROOT_VIRTIO=1
else ifeq ($(ROOTDEV),sd)
ifneq ($(ARCH),arm)
$(error ROOTDEV=sd requires ARCH=arm)
endif
ROOT_FLAGS := -DMONO_ROOT_SD=1 -DMONO_SD_ROOT_LBA=$(SD_ROOT_LBA)
ROOT_SUFFIX := -lba$(SD_ROOT_LBA)
else ifneq ($(ROOTDEV),ram)
$(error unsupported ROOTDEV=$(ROOTDEV))
endif
ARM_DCACHE ?= 0
ifeq ($(ARM_DCACHE),1)
ifneq ($(ARCH),arm)
$(error ARM_DCACHE=1 requires ARCH=arm)
endif
CACHE_FLAGS := -DMONO_ARM_DCACHE=1
CACHE_SUFFIX := -dcache
else ifneq ($(ARM_DCACHE),0)
$(error ARM_DCACHE must be 0 or 1)
endif
FPGA_DEMO ?= off
FPGA_GPIO_BASE ?= 0x41200000u
FPGA_GPIO_IRQ ?= 61
FPGA_GPIO_MASK ?= 0u
ifeq ($(FPGA_DEMO),mock)
FPGA_FLAGS := -DMONO_FPGA_MOCK=1
else ifeq ($(FPGA_DEMO),zynq-gpio)
ifneq ($(ARCH),arm)
$(error FPGA_DEMO=zynq-gpio requires ARCH=arm)
endif
FPGA_FLAGS := -DMONO_FPGA_ZYNQ=1 -DMONO_FPGA_GPIO_BASE=$(FPGA_GPIO_BASE) \
              -DMONO_FPGA_GPIO_IRQ=$(FPGA_GPIO_IRQ) -DMONO_FPGA_GPIO_MASK=$(FPGA_GPIO_MASK)
else ifneq ($(FPGA_DEMO),off)
$(error unsupported FPGA_DEMO=$(FPGA_DEMO))
endif
FPGA_DMA ?= off
ifeq ($(FPGA_DMA),mock)
FPGA_DMA_FLAGS := -DMONO_FPGA_DMA_MOCK=1
else ifeq ($(FPGA_DMA),zynq)
ifeq ($(FPGA_DMA_BASE),)
$(error specify FPGA_DMA_BASE for the matching Zynq PL design)
endif
FPGA_DMA_FLAGS := -DMONO_FPGA_DMA_ZYNQ=1 -DMONO_FPGA_DMA_BASE=$(FPGA_DMA_BASE)
else ifneq ($(FPGA_DMA),off)
$(error unsupported FPGA_DMA=$(FPGA_DMA))
endif
ifneq ($(FPGA_DMA),off)
ifneq ($(ARCH),arm)
$(error FPGA_DMA requires ARCH=arm)
endif
endif
TRACE ?= $(if $(filter verify,$(MODE)),1,0)
ifeq ($(TRACE),1)
TRACE_FLAGS := -DMONO_TRACE=1
TRACE_SUFFIX := $(if $(filter-out verify,$(MODE)),-trace)
else ifneq ($(TRACE),0)
$(error TRACE must be 0 or 1)
endif
BUILD_DIR := build/$(ARCH)$(if $(filter-out release,$(MODE)),-$(MODE))$(if $(filter-out rr,$(SCHED)),-$(SCHED))$(if $(filter-out ram,$(ROOTDEV)),-$(ROOTDEV))$(ROOT_SUFFIX)$(CACHE_SUFFIX)$(TRACE_SUFFIX)$(if $(filter-out off,$(FPGA_DMA)),-dma-$(FPGA_DMA))$(if $(filter zynq,$(FPGA_DMA)),-$(FPGA_DMA_BASE))$(if $(filter-out off,$(FPGA_DEMO)),-fpga-$(FPGA_DEMO))$(if $(filter zynq-gpio,$(FPGA_DEMO)),-$(FPGA_GPIO_BASE)-$(FPGA_GPIO_IRQ)-$(FPGA_GPIO_MASK))
KERNEL := $(BUILD_DIR)/kernel.elf
VERIFY_LOG ?= $(BUILD_DIR)/verify-boot.log
ifeq ($(MODE),verify)
VERIFY_STAMP := $(BUILD_DIR)/.verify-revision
endif

# 优先使用系统的 ld.lld，其次 rust-lld，最后 rustup 工具链自带的 rust-lld
# （系统 rustc 的 sysroot 可能不包含它）。
LLD ?= $(shell command -v ld.lld 2>/dev/null || \
          command -v rust-lld 2>/dev/null || \
          ls $$HOME/.rustup/toolchains/*/lib/rustlib/*/bin/rust-lld 2>/dev/null | head -n 1)

# clang 根据 argv[0] 选择 lld 驱动，因此用 ld.lld 这个名字暴露链接器。
TOOLCHAIN_DIR := build/toolchain
LD_LLD := $(TOOLCHAIN_DIR)/ld.lld

LLVM_OBJCOPY ?= llvm-objcopy
USER_DIR := $(BUILD_DIR)/userland
USER_PROGS := hello forktest faulttest init sh
USER_ELFS := $(addprefix $(USER_DIR)/,$(addsuffix .elf,$(USER_PROGS)))
USER_BINS := $(addprefix $(USER_DIR)/,$(addsuffix .exec,$(USER_PROGS)))

OPT_release := -O2 -g
OPT_debug := -Og -g3 -fno-omit-frame-pointer -DMONO_DEBUG=1
OPT_verify := -O2 -g -DMONO_VERIFY=1 -DMONO_VERIFY_REV=\"$(VERIFY_REV)\"
WARN_FLAGS := -Wall -Wextra $(if $(filter 1,$(STRICT)),-Werror)
COMMON_CFLAGS := -ffreestanding -fno-builtin -fno-stack-protector \
                 -fno-pie -fno-asynchronous-unwind-tables -fno-unwind-tables \
                 -nostdlib $(OPT_$(MODE)) $(WARN_FLAGS) $(ROOT_FLAGS) $(CACHE_FLAGS) $(FPGA_FLAGS) $(FPGA_DMA_FLAGS) $(TRACE_FLAGS) -DMONO_SCHED_POLICY=$(SCHED_$(SCHED)) -Ikernel -I.

COMMON_SRCS := kernel/boot/boot.c kernel/irq/irq.c kernel/clock/clock.c kernel/lib/string.c kernel/lib/kprintf.c \
               kernel/proc/proc.c kernel/proc/thread.c kernel/proc/sched.c kernel/proc/user.c \
               kernel/sync/sem.c kernel/sync/mutex.c kernel/sync/wait.c kernel/sync/banker.c \
               kernel/syscall/syscall.c kernel/ipc/pipe.c kernel/mm/vm.c kernel/mm/trap_vm.c kernel/mm/uaccess.c kernel/mm/address_space.c kernel/mm/elf.c \
               kernel/block/block.c kernel/block/ramdisk.c \
               kernel/fs/bio.c kernel/fs/fs.c kernel/fs/vfs.c kernel/fs/disk_sched.c \
               kernel/dev/device.c kernel/memory/pmm.c kernel/memory/heap.c
ifeq ($(TRACE),1)
COMMON_SRCS += kernel/trace/trace.c
endif
ifneq ($(FPGA_DMA),off)
COMMON_SRCS += kernel/drivers/fpga/axi_dma.c
endif
ifneq ($(FPGA_DEMO),off)
COMMON_SRCS += kernel/drivers/fpga/axi_gpio.c
endif
ifeq ($(MODE),verify)
COMMON_SRCS += kernel/tests/boot_selftest.c kernel/tests/sched_demo.c kernel/tests/prodcons.c
endif

ifeq ($(ARCH),riscv)
ARCH_CFLAGS := --target=riscv64-unknown-elf \
               -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany
LDSCRIPT := kernel/arch/riscv/linker.ld
LDFLAGS_EXTRA := -Wl,--no-relax
ARCH_SRCS := kernel/block/virtio_blk.c \
          kernel/arch/riscv/vm.c \
          kernel/arch/riscv/platform.c \
          kernel/arch/riscv/uart.c \
          kernel/arch/riscv/sbi.c \
          kernel/interrupt/trap.c \
          kernel/exception/exception.c \
          kernel/drivers/timer/riscv_sbi.c
ASM_SRCS := kernel/arch/riscv/boot.S kernel/arch/riscv/trap.S kernel/arch/riscv/switch.S
USER_ARCH_CFLAGS := --target=riscv64-unknown-elf \
                    -march=rv64imac_zicsr_zifencei -mabi=lp64 -mcmodel=medany
USER_START := userland/start_riscv.S
QEMU ?= qemu-system-riscv64
QEMUFLAGS ?= -machine virt -m 128M -nographic -bios default
else ifeq ($(ARCH),arm)
ARCH_CFLAGS := --target=arm-none-eabi -mcpu=cortex-a9 -march=armv7-a -marm \
               -mfloat-abi=soft -fno-vectorize -fno-slp-vectorize -DPLATFORM_ZYNQ=1
LDSCRIPT := kernel/arch/arm/linker.ld
LDFLAGS_EXTRA :=
ARCH_SRCS := kernel/arch/arm/vm.c \
          kernel/arch/arm/platform.c \
          kernel/arch/arm/uart.c \
          kernel/drivers/timer/zynq_timer.c \
          kernel/drivers/irq/gic.c \
          kernel/drivers/block/zynq_sdhci.c \
          kernel/arch/arm/irq.c \
          kernel/arch/arm/libgcc.c
ASM_SRCS := kernel/arch/arm/boot.S kernel/arch/arm/vectors.S kernel/arch/arm/switch.S \
            kernel/arch/arm/eabi.S
USER_ARCH_CFLAGS := --target=arm-none-eabi -mcpu=cortex-a9 -march=armv7-a -marm \
                    -mfloat-abi=soft -DPLATFORM_ZYNQ=1
USER_START := userland/start_arm.S
QEMU ?= qemu-system-arm
QEMUFLAGS ?= -M xilinx-zynq-a9 -m 512M -nographic
else
$(error unsupported ARCH=$(ARCH); use ARCH=riscv or ARCH=arm)
endif

C_SRCS := $(COMMON_SRCS) $(ARCH_SRCS)
CFLAGS := $(ARCH_CFLAGS) $(COMMON_CFLAGS)
DEPFLAGS := -MMD -MP
LDFLAGS := -nostdlib -Wl,-T,$(LDSCRIPT) -Wl,-Map,$(BUILD_DIR)/kernel.map $(LDFLAGS_EXTRA)

USER_CFLAGS := $(USER_ARCH_CFLAGS) -ffreestanding -fno-builtin -fno-pie \
               -fno-stack-protector -nostdlib $(OPT_$(MODE)) $(WARN_FLAGS) $(ROOT_FLAGS) $(CACHE_FLAGS) $(FPGA_FLAGS) $(FPGA_DMA_FLAGS) $(TRACE_FLAGS) -DMONO_SCHED_POLICY=$(SCHED_$(SCHED)) -I.

OBJS := $(patsubst %.c,$(BUILD_DIR)/%.o,$(C_SRCS)) \
        $(patsubst %.S,$(BUILD_DIR)/%.o,$(ASM_SRCS)) \
        $(BUILD_DIR)/userland_blob.o

all: $(KERNEL)

$(LD_LLD):
	@test -n "$(LLD)" || { echo "error: need ld.lld or rust-lld (or a Rust toolchain)"; exit 1; }
	@mkdir -p $(dir $@)
	@ln -sf $(LLD) $@

$(KERNEL): $(OBJS) $(LD_LLD) $(LDSCRIPT)
	@mkdir -p $(dir $@)
	$(CLANG) $(CFLAGS) $(LDFLAGS) --ld-path=$(LD_LLD) -fuse-ld=lld $(OBJS) -o $@
	@echo "built $@ (ARCH=$(ARCH))"

ifeq ($(MODE),verify)
.PHONY: FORCE
$(VERIFY_STAMP): FORCE
	@mkdir -p $(dir $@)
	@printf '%s\n' "$(VERIFY_REV)" > $@.tmp
	@cmp -s $@.tmp $@ && rm $@.tmp || mv $@.tmp $@
endif

$(BUILD_DIR)/%.o: %.c $(VERIFY_STAMP) Makefile
	@mkdir -p $(dir $@)
	$(CLANG) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.S Makefile
	@mkdir -p $(dir $@)
	$(CLANG) $(CFLAGS) $(DEPFLAGS) -c $< -o $@

# 头文件依赖：避免修改 struct/宏后只重编部分目标文件，导致结构体布局不一致。
-include $(OBJS:.o=.d)

define USER_PROG_RULES
$(USER_DIR)/$(1).elf: $(USER_START) userland/lib.c userland/lib.h \
                      shared/abi/syscall.h userland/$(1)/$(1).c userland/link.ld $(LD_LLD) Makefile
	@mkdir -p $$(dir $$@)
	$(CLANG) $(USER_CFLAGS) -Wl,-T,userland/link.ld,-z,max-page-size=4096 $(LDFLAGS_EXTRA) \
	    --ld-path=$(LD_LLD) -fuse-ld=lld $(USER_START) userland/lib.c \
	    userland/$(1)/$(1).c -o $$@

$(USER_DIR)/$(1).exec: $(USER_DIR)/$(1).elf
	$(LLVM_OBJCOPY) --strip-all $$< $$@
endef

$(foreach prog,$(USER_PROGS),$(eval $(call USER_PROG_RULES,$(prog))))

$(BUILD_DIR)/userland_blob.S: $(USER_BINS)
	@mkdir -p $(dir $@)
	@printf '.section .user,"a"\n' > $@
	@for n in $(USER_PROGS); do \
	    printf '.global _user_%s_start\n_user_%s_start:\n.incbin "%s/%s.exec"\n.global _user_%s_end\n_user_%s_end:\n' \
	        $$n $$n $(USER_DIR) $$n $$n $$n >> $@; \
	done

$(BUILD_DIR)/userland_blob.o: $(BUILD_DIR)/userland_blob.S
	$(CLANG) $(CFLAGS) -c $< -o $@

run: $(KERNEL)
	$(QEMU) $(QEMUFLAGS) -kernel $(KERNEL)

release-smoke: $(KERNEL)
	$(PYTHON) tools/verify-boot.py --release --arch $(ARCH) --log "$(VERIFY_LOG)" -- $(QEMU) $(QEMUFLAGS) -kernel $(KERNEL)

analyze:
	@set -e; for src in $(C_SRCS); do \
	    $(CLANG) $(CFLAGS) --analyze -Xanalyzer -analyzer-output=text "$$src"; \
	done

ifeq ($(MODE),verify)
verify: $(KERNEL)
	$(PYTHON) tools/verify-boot.py --arch $(ARCH) --policy $(SCHED) $(if $(filter 1,$(ARM_DCACHE)),--dcache) $(if $(filter mock,$(FPGA_DEMO)),--fpga-mock) $(if $(filter mock,$(FPGA_DMA)),--dma-mock) $(if $(filter 1,$(TRACE)),--trace) --log "$(VERIFY_LOG)" -- $(QEMU) $(QEMUFLAGS) -kernel $(KERNEL)
else
verify:
	$(MAKE) MODE=verify ARCH=$(ARCH) verify
endif

ifneq ($(filter $(ROOTDEV),virtio sd),)
verify-persist: $(KERNEL)
	$(PYTHON) tools/verify-persist.py $(if $(filter sd,$(ROOTDEV)),--sd) -- $(QEMU) $(QEMUFLAGS) -kernel $(KERNEL)
else
verify-persist:
	$(MAKE) ARCH=$(ARCH) MODE=release ROOTDEV=$(if $(filter arm,$(ARCH)),sd,virtio) verify-persist
endif
.PHONY: verify-persist

# Absolute linker symbol mirrors the production linker without allocating physical RAM.
PMM_HOST := build/host/pmm-$(ARCH)
PMM_HOST_BASE := $(if $(filter arm,$(ARCH)),0x00103000,0x80003000)
$(PMM_HOST): tests/pmm_host.c kernel/memory/pmm.c kernel/memory/memory.h Makefile
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -O2 -fno-pie -no-pie -mcmodel=large -Ikernel \
	    $(if $(filter arm,$(ARCH)),-DPLATFORM_ZYNQ=1) -Wl,--defsym,__kernel_end=$(PMM_HOST_BASE) \
	    tests/pmm_host.c kernel/memory/pmm.c -o $@

FS_HOST := build/host/fs
$(FS_HOST): tests/fs_host.c kernel/fs/fs.c kernel/fs/fs.h kernel/fs/bio.c kernel/fs/bio.h kernel/block/block.c kernel/block/block.h kernel/block/ramdisk.c kernel/lib/string.c kernel/lib/string.h Makefile
	@mkdir -p $(dir $@)
	$(HOSTCC) -std=c11 -Wall -Wextra -Werror -O2 -fno-builtin -Ikernel -I. \
	    tests/fs_host.c kernel/fs/fs.c kernel/fs/bio.c kernel/block/block.c kernel/block/ramdisk.c kernel/lib/string.c -o $@

test-host: $(PMM_HOST) $(FS_HOST)
	$(PMM_HOST)
	$(FS_HOST)
	PYTHONDONTWRITEBYTECODE=1 $(PYTHON) -m unittest discover -s tests -p 'test_*.py'

fs-image:
	$(PYTHON) tools/mkfs.py build/ramdisk.img

.PHONY: fs-image

ifeq ($(ARCH),arm)
bin: $(KERNEL)
	$(LLVM_OBJCOPY) -O binary $(KERNEL) $(BUILD_DIR)/kernel.bin
	@echo "built $(BUILD_DIR)/kernel.bin"
.PHONY: bin
endif

clean:
	rm -rf build

.PHONY: all run verify release-smoke analyze test-host clean
