#ifndef CARRIER_PUBLISH_H
#define CARRIER_PUBLISH_H

int apply_carrier_xml(void);
int reload_carrier_xml(void);
int carrier_flag_set(const char *name);
void fix_published_carrier_xml(void);
void link_carrier_db(void);
int refresh_carrier_db(int force);
int carrier_db_present(void);

#endif /* CARRIER_PUBLISH_H */
