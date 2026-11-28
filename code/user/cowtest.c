#include <stdio.h>
#include <ulib.h>

#define COWBUFSIZE 4096

// 静态缓冲区落在 .bss，load_icode 会把它装入并登记为可写 vma。
// 用 volatile 保证“读回校验”真的访问内存，而不是被优化器折叠掉。
static volatile char cowbuf[COWBUFSIZE];

int
main(void) {
    int i;
    const char magic = (char)0x5A;

    // 整块写满已知图案，确保这一页真实存在且可写
    for (i = 0; i < COWBUFSIZE; i++) {
        cowbuf[i] = magic;
    }
    if (cowbuf[0] != magic) {
        panic("cowtest: initial write failed");
    }

    int pid = fork();
    if (pid < 0) {
        panic("cowtest: fork failed");
    }
    if (pid == 0) {
        // 子进程写：触发 COW，只应影响自己的副本
        cowbuf[0] = (char)(magic + 1);
        if (cowbuf[0] != (char)(magic + 1)) {
            panic("cowtest: child cannot see its own write");
        }
        exit(0);
    }

    // 父进程等待子进程退出
    if (wait() != 0) {
        panic("cowtest: wait failed");
    }

    // 子进程的写不能穿透到父进程
    if (cowbuf[0] != magic) {
        panic("cowtest: child write leaked into parent");
    }

    // 子进程退出后父页引用计数降为 1，父进程应能就地恢复可写
    cowbuf[0] = (char)(magic + 2);
    if (cowbuf[0] != (char)(magic + 2)) {
        panic("cowtest: parent cannot write after child exit");
    }

    cprintf("cowtest pass.\n");
    return 0;
}
