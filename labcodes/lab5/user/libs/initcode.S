// 文件导读：用户 ELF 入口 _start，转到 umain；umain 再调用程序自己的 main。
// 正常退出不会返回；若意外返回，此处循环而不是落入不确定的指令。
.text
.globl _start
_start:
    # call user-program function
    call umain
1:  j 1b
