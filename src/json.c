#include "json.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *s;
    size_t len, pos;
} P;

static void skipws(P *p)
{
    while (p->pos < p->len) {
        char c = p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            p->pos++;
        else
            break;
    }
}

static JVal *jnew(JType t)
{
    JVal *v = calloc(1, sizeof(JVal));
    if (v)
        v->type = t;
    return v;
}

void jfree(JVal *v)
{
    if (!v)
        return;
    if (v->type == J_STR)
        free(v->str);
    else if (v->type == J_ARR || v->type == J_OBJ) {
        for (size_t i = 0; i < v->n; i++) {
            jfree(v->items[i]);
            if (v->keys)
                free(v->keys[i]);
        }
        free(v->items);
        free(v->keys);
    }
    free(v);
}

static int jpush(JVal *c, char *key, JVal *val)
{
    JVal **ni = realloc(c->items, (c->n + 1) * sizeof(JVal *));
    if (!ni)
        return -1;
    c->items = ni;
    if (c->type == J_OBJ) {
        char **nk = realloc(c->keys, (c->n + 1) * sizeof(char *));
        if (!nk)
            return -1;
        c->keys = nk;
        c->keys[c->n] = key;
    }
    c->items[c->n++] = val;
    return 0;
}

static int hex4(const char *s, unsigned *out)
{
    unsigned v = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char c = (unsigned char)s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return -1;
    }
    *out = v;
    return 0;
}

/* 解析 UTF-8 字符串, 完整支持 \uXXXX 及 UTF-16 代理对转 UTF-8 */
static char *parse_str(P *p)
{
    if (p->pos >= p->len || p->s[p->pos] != '"')
        return NULL;
    p->pos++;
    size_t cap = 32, n = 0;
    char *out = malloc(cap);
    if (!out)
        return NULL;
#define PUT(ch) do { \
        if (n + 8 >= cap) { \
            char *t = realloc(out, cap *= 2); \
            if (!t) { free(out); return NULL; } \
            out = t; \
        } \
        out[n++] = (char)(ch); \
    } while (0)
    while (p->pos < p->len) {
        unsigned char c = p->s[p->pos++];
        if (c == '"') {
            PUT('\0');
            return out;
        }
        if (c == '\\') {
            if (p->pos >= p->len)
                break;
            unsigned char e = p->s[p->pos++];
            switch (e) {
            case 'b': PUT('\b'); break;
            case 'f': PUT('\f'); break;
            case 'n': PUT('\n'); break;
            case 'r': PUT('\r'); break;
            case 't': PUT('\t'); break;
            case '"': PUT('"');  break;
            case '\\': PUT('\\'); break;
            case '/': PUT('/');  break;
            case 'u': {
                unsigned cp = 0;
                if (p->pos + 4 > p->len || hex4(p->s + p->pos, &cp) != 0) {
                    free(out);
                    return NULL;
                }
                p->pos += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && p->pos + 6 <= p->len &&
                    p->s[p->pos] == '\\' && p->s[p->pos + 1] == 'u') {
                    unsigned lo = 0;
                    if (hex4(p->s + p->pos + 2, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF) {
                        p->pos += 6;
                        cp = 0x10000 + (((cp - 0xD800) << 10) | (lo - 0xDC00));
                    }
                }
                if (cp < 0x80) {
                    PUT(cp);
                } else if (cp < 0x800) {
                    PUT(0xC0 | (cp >> 6));
                    PUT(0x80 | (cp & 0x3F));
                } else if (cp < 0x10000) {
                    PUT(0xE0 | (cp >> 12));
                    PUT(0x80 | ((cp >> 6) & 0x3F));
                    PUT(0x80 | (cp & 0x3F));
                } else {
                    PUT(0xF0 | (cp >> 18));
                    PUT(0x80 | ((cp >> 12) & 0x3F));
                    PUT(0x80 | ((cp >> 6) & 0x3F));
                    PUT(0x80 | (cp & 0x3F));
                }
                break;
            }
            default: free(out); return NULL;
            }
        } else {
            PUT(c);
        }
    }
#undef PUT
    free(out);
    return NULL;
}

static JVal *parse_value(P *p);

static JVal *parse_container(P *p, char open)
{
    char close = (open == '[') ? ']' : '}';
    if (p->pos >= p->len || p->s[p->pos] != open)
        return NULL;
    JVal *c = jnew(open == '[' ? J_ARR : J_OBJ);
    if (!c)
        return NULL;
    p->pos++;
    skipws(p);
    if (p->pos < p->len && p->s[p->pos] == close) {
        p->pos++;
        return c;
    }
    for (;;) {
        skipws(p);
        char *key = NULL;
        if (open == '{') {
            key = parse_str(p);
            if (!key)
                goto fail;
            skipws(p);
            if (p->pos >= p->len || p->s[p->pos] != ':') {
                free(key);
                goto fail;
            }
            p->pos++;
        }
        JVal *val = parse_value(p);
        if (!val) {
            free(key);
            goto fail;
        }
        if (jpush(c, key, val) != 0) {
            free(key);
            jfree(val);
            goto fail;
        }
        skipws(p);
        if (p->pos < p->len && p->s[p->pos] == ',') {
            p->pos++;
            continue;
        }
        if (p->pos < p->len && p->s[p->pos] == close) {
            p->pos++;
            return c;
        }
        goto fail;
    }
fail:
    jfree(c);
    return NULL;
}

static JVal *parse_value(P *p)
{
    skipws(p);
    if (p->pos >= p->len)
        return NULL;
    char c = p->s[p->pos];
    if (c == '[' || c == '{')
        return parse_container(p, c);
    if (c == '"') {
        char *s = parse_str(p);
        if (!s)
            return NULL;
        JVal *v = jnew(J_STR);
        if (!v) { free(s); return NULL; }
        v->str = s;
        return v;
    }
    if (!strncmp(p->s + p->pos, "true", 4) && p->pos + 4 <= p->len) {
        p->pos += 4;
        JVal *v = jnew(J_BOOL);
        if (v) v->num = 1;
        return v;
    }
    if (!strncmp(p->s + p->pos, "false", 5) && p->pos + 5 <= p->len) {
        p->pos += 5;
        return jnew(J_BOOL);
    }
    if (!strncmp(p->s + p->pos, "null", 4) && p->pos + 4 <= p->len) {
        p->pos += 4;
        return jnew(J_NULL);
    }
    /* number:strtod */
    char *end;
    double d = strtod(p->s + p->pos, &end);
    if (end == p->s + p->pos)
        return NULL;
    p->pos = (size_t)(end - p->s);
    JVal *v = jnew(J_NUM);
    if (v)
        v->num = d;
    return v;
}

JVal *jparse(const char *s, size_t len)
{
    P p = { s, len, 0 };
    JVal *v = parse_value(&p);
    if (!v)
        return NULL;
    skipws(&p);
    if (p.pos != p.len) {   /* 尾部有垃圾 → 拒绝 */
        jfree(v);
        return NULL;
    }
    return v;
}

JVal *jget(const JVal *obj, const char *key)
{
    if (!obj || obj->type != J_OBJ)
        return NULL;
    for (size_t i = 0; i < obj->n; i++)
        if (!strcmp(obj->keys[i], key))
            return obj->items[i];
    return NULL;
}

JVal *jidx(const JVal *arr, size_t i)
{
    if (!arr || arr->type != J_ARR || i >= arr->n)
        return NULL;
    return arr->items[i];
}

double jnum(const JVal *v, double def)
{
    return (v && (v->type == J_NUM || v->type == J_BOOL)) ? v->num : def;
}

const char *jstr(const JVal *v, const char *def)
{
    return (v && v->type == J_STR) ? v->str : def;
}
