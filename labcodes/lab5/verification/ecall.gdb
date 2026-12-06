
set confirm off
set pagination off
file bin/kernel-exit
add-symbol-file obj/__user_exit.out
target remote localhost:12345
break exception_handler if tf->cause == 8 && tf->epc >= 0x800000 && tf->epc < 0x900000
continue
printf "U ecall trap: pc=%#lx scause=%#lx SPP=%lu syscall=%lu\n", tf->epc, tf->cause, (tf->status >> 8) & 1, tf->gpr.a0
set $expected = tf->epc + 4
x/i tf->epc
break __trapret if *(unsigned long *)($sp + 264) == $expected
continue
printf "return trapframe: sepc=%#lx SPP=%lu a0=%lu\n", *(unsigned long *)($sp+264), (*(unsigned long *)($sp+256)>>8)&1, *(unsigned long *)($sp+80)
tbreak *$expected
continue
printf "first instruction back in user mode: pc=%#lx a0=%lu\n", $pc, $a0
x/i $pc
detach
