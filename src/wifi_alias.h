#ifndef WIFI_ALIAS_H
#define WIFI_ALIAS_H

#define ALIAS_UNITS 16 /* cellular-control uses alias0 to alias15 */

struct alias_fault
{
    char alias[16];
    char input[16];
};

/* Reads `ifconfig -v -a` output. Sets bit N of *present for each aliasN block, and lists each input
   interface of an alias that has no output interface. Returns the number of faults stored (at most max). */
int wifi_alias_scan(const char *text, unsigned *present, struct alias_fault *faults, int max);

/* Creates the missing alias interfaces and drops the inputs of aliases left without an output.
   Returns the number of inputs dropped. */
int wifi_alias_repair(void);

#endif /* WIFI_ALIAS_H */
