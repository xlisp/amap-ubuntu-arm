#ifndef GMAP_JSON_H
#define GMAP_JSON_H
#include <stddef.h>

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JType;

typedef struct JVal JVal;
struct JVal {
    JType type;
    double num;        /* J_NUM / J_BOOL */
    char *str;         /* J_STR */
    JVal **items;      /* J_ARR / J_OBJ values */
    char **keys;       /* J_OBJ keys, parallel with items */
    size_t n;
};

JVal *jparse(const char *s, size_t len);
void jfree(JVal *v);
JVal *jget(const JVal *obj, const char *key);
JVal *jidx(const JVal *arr, size_t i);
double jnum(const JVal *v, double def);
const char *jstr(const JVal *v, const char *def);

#endif
