/* The settings as a text file (System tab, tools/kojot-admin.py). */
#ifndef CFGTEXT_H
#define CFGTEXT_H

#include "config.h"
#include "fmt.h"

extern const char cfgtext_notes[];              /* explanation, goes after the export */

void cfgtext_export(struct buf *b, const struct config *c);

/* One line, changed in place. *vlans counts the VLAN lines so far (start
 * at 0): the first one empties the table. Returns 0 or what is wrong. */
const char *cfgtext_line(struct config *c, char *line, unsigned *vlans);

/* keep only what may go into a name (never quotes, backslash or < >) */
void clean_name(char *d, const char *s, unsigned n);

#endif
