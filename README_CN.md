# slotsboxmalloc

slotsboxmalloc 将数据和元数据分开存放，以字节偏移量标识对象。每个节点把一段数据划分为 64 个等宽槽位。

[英文论文与示意图](README.md) · [实现头文件](include/slotsboxmalloc/slotsboxmalloc.h) · [可运行示例](tutorial/01_basic.c)
