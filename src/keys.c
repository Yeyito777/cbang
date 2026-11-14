/* keys.c: the names of keys, shared by the compiler (KEY_* constants in
 * source) and the command line (`cbang key DIR KEY_F5 1`). */
#include "cbang.h"

static const struct { const char *name; int code; } named[] = {
    { "KEY_SPACE", ' ' }, { "KEY_ENTER", 13 }, { "KEY_ESCAPE", 27 }, { "KEY_TAB", 9 }, { "KEY_BACKSPACE", 8 }, { "KEY_DELETE", 127 },
    { "KEY_COMMA", ',' }, { "KEY_PERIOD", '.' }, { "KEY_SLASH", '/' }, { "KEY_SEMICOLON", ';' }, { "KEY_QUOTE", '\'' },
    { "KEY_LBRACKET", '[' }, { "KEY_RBRACKET", ']' }, { "KEY_BACKSLASH", '\\' }, { "KEY_MINUS", '-' }, { "KEY_EQUALS", '=' },
    { "KEY_GRAVE", '`' },
    { "KEY_LEFT", CBK_LEFT }, { "KEY_RIGHT", CBK_RIGHT }, { "KEY_UP", CBK_UP }, { "KEY_DOWN", CBK_DOWN },
    { "KEY_INSERT", CBK_INSERT }, { "KEY_HOME", CBK_HOME }, { "KEY_END", CBK_END }, { "KEY_PAGEUP", CBK_PAGEUP },
    { "KEY_PAGEDOWN", CBK_PAGEDOWN }, { "KEY_CAPSLOCK", CBK_CAPSLOCK },
    { "KEY_LSHIFT", CBK_LSHIFT }, { "KEY_RSHIFT", CBK_RSHIFT }, { "KEY_LCTRL", CBK_LCTRL }, { "KEY_RCTRL", CBK_RCTRL },
    { "KEY_LALT", CBK_LALT }, { "KEY_RALT", CBK_RALT }, { "KEY_LCMD", CBK_LCMD }, { "KEY_RCMD", CBK_RCMD },
    { "KEY_SHIFT", CBK_SHIFT }, { "KEY_CTRL", CBK_CTRL }, { "KEY_ALT", CBK_ALT }, { "KEY_CMD", CBK_CMD },
    { "KEY_KP_PERIOD", CBK_KP_PERIOD }, { "KEY_KP_ENTER", CBK_KP_ENTER }, { "KEY_KP_PLUS", CBK_KP_PLUS },
    { "KEY_KP_MINUS", CBK_KP_MINUS }, { "KEY_KP_MULTIPLY", CBK_KP_MULTIPLY }, { "KEY_KP_DIVIDE", CBK_KP_DIVIDE },
    { "KEY_KP_EQUALS", CBK_KP_EQUALS },
    { "KEY_PRINTSCREEN", CBK_PRINTSCREEN }, { "KEY_SCROLLLOCK", CBK_SCROLLLOCK }, { "KEY_PAUSE", CBK_PAUSE },
    { "KEY_MENU", CBK_MENU }, { "KEY_NUMLOCK", CBK_NUMLOCK },
    { NULL, 0 }
};

/* the code for a KEY_ name, or -1 */
int cb_key_code(const char *name) {
    if (strncmp(name, "KEY_", 4)) return -1;
    const char *k = name + 4;
    if (k[0] && !k[1] && ((k[0] >= 'A' && k[0] <= 'Z') || (k[0] >= '0' && k[0] <= '9'))) return k[0];
    if (k[0] == 'F' && k[1] >= '1' && k[1] <= '9') {            /* KEY_F1 .. KEY_F24 */
        char *end;
        long n = strtol(k + 1, &end, 10);
        if (!*end && n >= 1 && n <= 24) return CBK_F1 + (int)n - 1;
    }
    if (!strncmp(k, "KP_", 3) && k[3] >= '0' && k[3] <= '9' && !k[4]) return CBK_KP_0 + (k[3] - '0');
    for (int i = 0; named[i].name; i++)
        if (!strcmp(named[i].name, name)) return named[i].code;
    return -1;
}
