#ifndef TASK_LAB_SERIAL_H
#define TASK_LAB_SERIAL_H

/* COM1 上的 16550A，是本项目唯一使用的输出设备。 */
void serial_init(void);
void serial_putc(char c);
void serial_write(const char *s);

#endif /* TASK_LAB_SERIAL_H */
