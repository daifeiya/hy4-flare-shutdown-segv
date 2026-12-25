set pagination off
set confirm off
set width 0
set height 0
set print thread-events off
set breakpoint pending on
handle SIGSEGV stop print pass
handle SIGABRT stop print pass
handle SIGBUS stop print pass
handle SIGFPE stop print pass
handle SIGILL stop print pass
handle SIGTERM nostop noprint pass
source gdb_count.py
run
echo \n===== GDB_STOPPED_AFTER_RUN =====\n
info program
echo \n===== CRASH_BT =====\n
bt full
echo \n===== REGISTERS =====\n
info registers rip rsp rbp rdi rsi rdx rcx rax
python print("DIAG_COUNTS_AFTER_RUN", getattr(gdb, "_hf_counts", None))
quit
