#ifndef OSN_LOGGING_H
#define OSN_LOGGING_H
void log_line(const char *component,const char *fmt,...);
void log_set_worker(int id);
#endif
