#ifndef MODEM_LOG_H
#define MODEM_LOG_H

#include <stdio.h>

/* Prints the LTE bearer (ESM) messages of a modem log written by the phone's qxdmlogger, one per line. Returns how
   many there were. Everything else in the log is skipped. */
int modem_log_print(FILE *in, FILE *out);

/* Same for each named file; the exit code for main(). */
int modem_log_print_files(char *const paths[], int n);

#endif /* MODEM_LOG_H */
