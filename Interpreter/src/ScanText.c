#include "ScanText.h"
#include <stdlib.h>

void text_push(Text* t, char c) {
    if (t->len + 1 >= t->cap) {
        size_t cap = t->cap ? t->cap * 2 : 64;
        char* data = realloc(t->data, cap);
        if (!data) return;
        t->data = data;
        t->cap = cap;
    }
    t->data[t->len++] = c;
    t->data[t->len] = '\0';
}

void text_clear(Text* t) {
    t->len = 0;
    if (t->data) t->data[0] = '\0';
}

void text_free(Text* t) {
    free(t->data);
    *t = (Text){ 0 };
}

bool code_nesting_feed(CodeNesting* n, char c) {
    if (n->escape) {
        n->escape = false;
        return false;
    }
    char top = n->open[n->depth - 1];
    char opens = 0;
    if (top == '{') {
        if (c == '}') {
            if (n->overflow > 0) n->overflow--;
            else n->depth--;
        } else if (c == '{' || c == '"' || c == '\'' || c == '`') {
            opens = c;
        }
    } else if (c == '\\') {
        n->escape = true;
    } else if (c == top) {
        n->depth--;
    } else if (top == '`' && c == '{' && n->dollar) {
        opens = c;
    }
    n->dollar = c == '$';
    if (opens) {
        if (n->depth < CODE_NESTING_MAX) n->open[n->depth++] = opens;
        else if (opens == '{') n->overflow++;
    }
    return n->depth == 0;
}
