#ifndef GOLD_LIPC_H
#define GOLD_LIPC_H

extern int get_property(const char *service, const char *property, int *value);
extern int set_property(const char *service, const char *property, int value);
extern int set_text_property(const char *service,
                             const char *property,
                             const char *value);
extern int send_event(const char *source, const char *event);

#endif
