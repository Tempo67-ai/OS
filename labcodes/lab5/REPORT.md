# 实验五　用户程序

学号 2411020

## 实验流程

Lab 5 使用课程发布的 `lab5.zip`，从仓库 Lab 2–4 移植 First-Fit、物理内存发现、异常上下文和进程切换，并接入官方测试注入脚本。启动时 `proc_init` 创建 idle 和 init。调度器首先让 init 运行，init 再创建 `user_main` 并等待。该内核线程装入 ELF，将初始 PC、用户栈和特权级写入 trapframe，然后沿 `forkrets → __trapret → sret` 首次进入 U 态。用户程序经过 `ecall` 请求服务，内核处理后恢复用户上下文。若进程退出，init 或相应父进程通过 wait 完成回收。

## 核心实现

- `SAVE_ALL` 用 `sscratch` 区分两种入口。来自 U 态时用它切换到内核栈，来自 S 态时继续用原内核栈。保存完故障前的栈指针后清空 `sscratch`，以便内核嵌套异常也沿 S 态路径保存。返回 U 态前重新保存内核栈顶，最后才恢复目标 `sp`。
- `load_icode` 在独立页表中准备候选映像，成功后才更新 `current->mm` 和 `satp`。`exec` 参数使用旧地址空间进行检查。页表将 ELF 的 R/W/X 权限映射到叶子项，用户栈顶部先分配四页。
- `do_fork → copy_mm → dup_mmap → copy_range` 依次复制进程描述、虚拟区间和已有页表映射。普通 fork 共享页帧并按下文的 COW 状态转换处理写操作。初始化完成后加入 PID 散列表、进程表与父进程的孩子链，再将子进程置为就绪。
- `do_exit` 先切回启动页表，然后释放最后一个引用所持有的地址空间。父进程确认僵尸后由 `do_wait` 完成最终回收。时钟中断置位 `need_resched`，用户态 trap 返回路径执行调度，因此正在空转的用户程序也能让别的进程运行。

## 排查与修复

- 课程框架用户态封装无条件读取五个变参，并把 64 位 `a0` 存到 32 位 `int` 对象。改为固定参数和寄存器约束，返回值在 C 中显式转换。这样同一封装能处理无参数及多参数调用。
- 启动代码写入 `satp` 后，还存在按原 PC 取指的过渡阶段。沿用 Lab 4 的恒等映射，跳到高地址后删除此映射，再创建进程页表。
- 官方框架原本在 Sv39 非叶项上设置 U 位，并在启动检查里要求它存在。沿用 Lab 4 的约束，非叶项只设 V，叶子项保存权限；启动检查同步验证 U/A/D 清零。
- 审阅旧回收逻辑时发现，中间页表是否为空需要检查它的全部槽位。若只查看某一个 VMA 覆盖的窗口，可能忽略同一页表里其他 VMA 的映射，或者在存在空槽的情况下留下空中间表。
- 移植时先遇到 First-Fit 的 `free_area` 声明链接属性冲突，再遇到框架空白处缺少 `default_pmm_manager` 和 `switch_to`。分别按框架头文件统一链接属性、补回管理器方法表，并直接移植 Lab 4 切换汇编。

## OS 原理对应

- **特权隔离和系统调用**。RISC-V `ecall` 触发同步异常，把控制交给内核；返回路径通过 `sret` 使用 `sepc` 和 `SPP`。实际 ABI 由 OS 决定，实验约定调用号用 `a0`，Linux RISC-V 通常用 `a7`。
- **虚拟地址空间**。VMA 描述逻辑许可，PTE 描述硬件映射和访问权限。用户指针检查覆盖两层，硬件还能单独阻止 U 态访问内核映射。
- **进程与调度**。`context` 保存内核调用约定要求的寄存器，trapframe 保存被中断的完整整数现场。退出与最终回收分开，使父进程可以取得退出码，且没有进程释放自己正在使用的内核栈。
- **本实验未覆盖的原理**包括文件系统路径解析、动态链接、通用按需分页与换出、多核调度、跨核 TLB 失效和多线程信号语义。

## 用户 ELF 何时进入内存

构建时，用户程序先单独链接为 ELF，再由内核链接命令以二进制输入把 ELF 放进内核映像。引导时 QEMU 把内核镜像装载到物理 RAM，嵌入的 ELF 字节也随之进入 RAM。运行到 `kernel_execve` 时，加载器才把 ELF 段放入进程的虚拟地址空间，并初始化 BSS 与栈。常见操作系统从文件系统按路径打开可执行文件，再按装载段建立映射，经常借助页缓存和按需分页，并支持解释器和共享库。实验采用内置镜像，是因为此阶段尚无面向用户程序的文件系统装载链。

## 验证

从 Linux、WSL 或带 GNU Make 的环境进入本目录，运行 `make grade`。单独运行如 `make run-nox-exit`，调试时使用 `make debug` 和 `make gdb`。本地实际验证及调试记录见本节下文。

### Windows 实测

WSL 在本次会话中返回“指定的登录会话不存在”。实测使用 Windows 原生 SiFive RV64 GCC 8.3.0、Binutils 和 QEMU 9.2.0 单核 virt，按课程的编译、链接步骤创建各用例镜像，并用课程原版 `tools/inject.py` 注入内核测试。按 `grade.sh` 的 13 组输出条件逐条核对，全部通过。另跑通 `forktree` 和 `waitkill`。每个用例都打印了 `init check memory pass.`。原始串口日志和逐项结果保存在 `verification/`。

QEMU 的通用 loader 将二进制放进 RAM，但本机 OpenSBI 日志的 `Domain0 Next Address` 仍为 0。改用 `-kernel bin/ucore.img` 后，固件将控制交给 `0x80200000`，因此将同样的参数用于 `make qemu`、`make debug` 和评分脚本。Windows 实测执行了课程注入和各输出判定，本次随后用 Windows 原生 GNU Make 4.4.1 与 Git Bash 运行了完整的 `make grade RISCV_ARCH=rv64imac`，得到 `Total Score: 130/130`。评分输出见 `verification/make-grade.log`。WSL 的 Linux 环境因登录会话错误仍不可用。旧版 GCC 8.3 可传 `RISCV_ARCH=rv64imac`。

### GDB 和 TCG 调试

先加载内核符号，再用 `add-symbol-file obj/__user_exit.out` 加载用户程序的符号。在 `exception_handler` 按 `scause=8` 和用户 ELF 的 PC 区间设置条件断点。第一次只筛选低地址时停在 `0x1000`，它是内核评分自检构造的 trapframe。将条件收窄到用户程序的链接区间后，实际观测如下。

| 观察点 | 实测 |
| --- | --- |
| U 态 `sys_putc` | PC `0x800578`，指令 `ecall`，调用号 30 |
| `exception_handler` | `scause=8`，保存的 `SPP=0` |
| `__trapret` | 待恢复的 `sepc=0x80057c`，`SPP=0`，返回值 `a0=0` |
| 返回后的第一条指令 | PC `0x80057c`，`sext.w a0,a0` |

QEMU 用 `-d int,in_asm` 记录翻译块与异常事件，捕获了 `ecall`、`user_ecall`、内核中的 `sret` 和返回指令。TCG 将 RISC-V 指令译为中间操作。环境调用生成同步异常，QEMU 的 RISC-V 异常处理根据当前特权级和委托设置选择目标，并更新异常 CSR 与目标 PC。SRET 由特权指令处理检查当前模式、从 `SPP` 和 `SPIE` 恢复特权级和中断状态，并以 `sepc` 作为下一条指令地址。Lab 2 的地址翻译调试也经过 TCG，但重点是访存操作产生的 TLB 查询与页表遍历；这里重点是架构异常和特权状态迁移。

GDB 原始输出与 QEMU 跟踪摘录见 `verification/ecall-gdb.log` 和 `verification/tcg-excerpt.txt`。

### 宿主与 guest 同步断点

先由 guest GDB 停在 `0x800578` 的 `ecall`，再单步，由宿主调试器在 QEMU 的 `riscv_cpu_do_interrupt` 停住。继续宿主后，guest 在内核 trapframe 里观察到 `scause=8`、`sepc=0x800578`。随后在 guest 的 `sret` 处再次协调单步。宿主命中 `helper_sret` 后，读到当前特权级为 S、`SPP=0`、`sepc=0x80057c`。放行后，guest 返回 `0x80057c`，`a0=0`。Windows 原生断点记录见 `verification/host-native-trace.log`。

双 GDB 复测使用 RISC-V GDB 连接 QEMU 的 guest stub，x86-64 GDB 18.1 通过 Windows `gdbserver --attach` 连接宿主 QEMU 进程。两端均命中对应断点并正常分离，完整记录见 `verification/dual-gdb.log`。

发布版 QEMU 剥离了宿主符号，因此按该构建的 PE 模块偏移解析断点，日志记录了二进制 SHA-256。`riscv_cpu_do_interrupt` 的位置用异常日志的函数名引用定位，为模块基址加 `0x2ae1a0`。`helper_sret` 的位置用 TCG helper 描述表定位，为模块基址加 `0x2ba610`。偏移只适用于日志中的二进制，完整宿主地址以 GDB 的断点及反汇编行显示为准。复跑时若有带调试符号的 QEMU，可由宿主 GDB 附加后直接设函数断点，并在每次从 guest 单步前继续宿主进程。

对照 QEMU v9.2.0 源码，`trans_ecall` 先生成环境调用异常，`riscv_cpu_do_interrupt` 再按实际来源模式得到异常号和处理目标。`trans_sret` 生成对 `helper_sret` 的调用并结束当前翻译块。后者从环境结构读取 `sepc`，检查 SRET 的特权约束，并调用 `riscv_cpu_set_mode` 恢复目标模式。

- [QEMU v9.2.0 的特权指令翻译](https://github.com/qemu/qemu/blob/v9.2.0/target/riscv/insn_trans/trans_privileged.c.inc)
- [QEMU v9.2.0 的异常分发](https://github.com/qemu/qemu/blob/v9.2.0/target/riscv/cpu_helper.c)
- [QEMU v9.2.0 的 SRET helper](https://github.com/qemu/qemu/blob/v9.2.0/target/riscv/op_helper.c)

## 扩展挑战　写时复制

普通 `fork` 为子进程建立独立页表。原本可写的用户页在父、子两张页表中清除 W、设置 RSW 软件位 `PTE_COW`，并共享同一页帧。父进程的 PTE 写权限下降后立即执行 `sfence.vma`。原本只读的页继续共享，只保留原权限。共享整个地址空间的 `CLONE_VM` 直接增加 mm 引用。

| 当前状态 | 事件 | 转移 |
| --- | --- | --- |
| 私有可写 | fork | 父子均进入 COW，只读共享，引用数增加 |
| 原生只读 | fork 或写入 | fork 可增加只读引用；写请求保持被拒绝 |
| COW，页帧引用数大于 1 | 用户写入或内核向用户写回 | 分配并复制一页，为写入者安装私有可写 PTE，再减去旧页引用 |
| COW，页帧引用数等于 1 | 写入 | 原地恢复 W，清除 COW 位并刷新 TLB |
| COW，分配失败 | 写入 | 保留原映射和引用数，返回错误；用户写故障按内存不足退出 |
| 任意叶子映射 | 退出或替换映像 | 清除 PTE、递减页帧引用，最后一个引用释放页帧 |

用户写缺页进入 `handle_cow_fault`，只有 VMA 允许写且 PTE 标记为 COW 才能恢复或复制。故障成功处理后保持原 `sepc`，让 CPU 重试原指令。内核的 `copy_to_user` 先校验完整地址区间并逐页完成 COW 转移，然后再写入字节。fork 分配失败时会销毁子进程已建立的映射。此前降权的父页仍然合法，若已无其他引用，下次写入会直接恢复为可写。这套实现仍按本实验的单 hart 模型同步页表与引用计数。

### 与 Dirty COW 的关系和回归验证

Dirty COW 的核心问题是强制写入路径和并发撤销映射之间，对“写入时是否仍持有正确的私有页”判断失效。Lab 5 没有相同的内核接口，实验用一个可控的共享页场景验证相应的安全不变量。仅检查 VMA 声明的写权限，随后借用共享页帧的内核别名写入，会绕过硬件对用户映射 W 位的检查。修复方式是在写回前统一按当前 PTE 处理 COW，再通过已私有化的映射写入。对原本只读的页，任何写入路径都应拒绝请求。

`user/cowtest.c` 覆盖普通数据页、跨页数据、父子各自写入、COW 页再次 fork、仅剩一个引用后的写入，以及 `waitpid` 向仍被另一个进程共享的页写入退出码。观察子进程在交替调度期间仍读到旧值，父进程则读到写回的退出码。课程 `badarg` 和故障程序继续检查无效参数和异常隔离。本次 `cowtest` 打印了 `cowtest pass.` 和 `init check memory pass.`。

可用 `make run-nox-cowtest` 复跑扩展。日志见 `verification/cowtest.log`。




