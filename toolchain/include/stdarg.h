/* kcc built-in header: every argument is on the stack (i386 cdecl), so
 * walking the argument list is plain pointer arithmetic. */
#ifndef _KCC_STDARG_H
#define _KCC_STDARG_H
typedef char *va_list;
typedef char *__gnuc_va_list;
#define __va_size(t) ((sizeof(t) + 3) & ~3)
#define va_start(ap, last) ((ap) = (char *)&(last) + __va_size(last))
#define va_arg(ap, t) (*(t *)(((ap) += __va_size(t)) - __va_size(t)))
#define va_end(ap) ((void)0)
#define va_copy(d, s) ((d) = (s))
#define __va_copy(d, s) ((d) = (s))
#endif
