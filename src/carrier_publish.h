#ifndef CARRIER_PUBLISH_H
#define CARRIER_PUBLISH_H

int carrier_publish_apply(void);
int carrier_publish_reload(void);
void carrier_publish_show_stock(int carrier_id);
void carrier_publish_fix_before_lte(void);
void carrier_publish_link_list(void);
int carrier_publish_refresh_list(int force);
int carrier_publish_list_present(void);

#endif /* CARRIER_PUBLISH_H */
