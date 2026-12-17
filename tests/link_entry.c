/*
 * Entry point for the link-only check. It is never executed; the linker only
 * needs a defined entry so it can build a freestanding executable and report
 * any unresolved host/port references in libkt.a.
 */
void kt_link_entry(void);

void kt_link_entry(void)
{
    for (;;) {
    }
}
