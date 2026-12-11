#ifndef WIFI_ALIAS_H
#define WIFI_ALIAS_H

#define ALIAS_UNITS 16 /* cellular-control uses alias0 to alias15 */

struct alias_fault
{
    char alias[16];
    char input[16];
};

/* Reads `ifconfig -v -a` output. Sets bit N of *present for each aliasN block and of *up when it is IFF_UP,
   and lists each input interface of an alias that has no output interface. Returns the number of faults
   stored (at most max). */
int wifi_alias_scan(const char *text, unsigned *present, unsigned *up, struct alias_fault *faults, int max);

/* Creates the missing alias interfaces, marks every alias up, and drops the inputs of aliases left without an output.
   Returns the number of inputs dropped. */
int wifi_alias_repair(void);

/* Marks up every alias that exists and is down, and nothing else: after a carrier reload, when cellular-control
   is re-binding the aliases and the full repair could catch one halfway. Returns how many were raised. */
int wifi_alias_raise(void);

/* Adds every alias missing from FIB 15 to it. Returns how many were added. */
int wifi_alias_add_fib(void);

#endif /* WIFI_ALIAS_H */
