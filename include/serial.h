#ifndef TASK_LAB_SERIAL_H
#define TASK_LAB_SERIAL_H

/* 16550A on COM1, the only output device used by this project. */
void serial_init(void);
void serial_putc(char c);
void serial_write(const char *s);

#endif /* TASK_LAB_SERIAL_H */
