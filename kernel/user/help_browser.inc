/* Included by the standalone protected help ELF; never executes commands. */
typedef struct kos_help_entry {
    const char* name;
    const char* category;
    const char* requirements;
    const char* purpose;
    const char* usage;
    const char* example;
} kos_help_entry_t;

static const kos_help_entry_t help_entries[] = {
#define KOS_HELP_ENTRY(name, category, requirements, purpose, usage, example, route) \
    {name, category, requirements, purpose, usage, example},
#include "help_catalog.inc"
#undef KOS_HELP_ENTRY
};
#define HELP_COUNT (sizeof(help_entries) / sizeof(help_entries[0]))
static const char* help_snapshot;
static const char* help_status(char state) {
    switch (state) {
        case KOS_HELP_INSTALLED: return "Instalado /bin (Ring 3)";
        case KOS_HELP_ALIAS: return "Alias /bin (Ring 3)";
        case KOS_HELP_MISSING: return "No instalado o ilegible";
        case KOS_HELP_INVALID: return "Binario no coincide";
        case KOS_HELP_DISABLED: return "Deshabilitado en esta imagen";
        case KOS_HELP_EMBEDDED: return "Integrado Ring 3";
        case KOS_HELP_SHELL: return "Interno de consola";
        case KOS_HELP_SHELL_ALIAS: return "Alias interno de consola";
        case KOS_HELP_OTHER_CONSOLE: return "Solo otra consola";
        case KOS_HELP_LEGACY: return "Bloqueado en protegido";
        case KOS_HELP_STUB: return "No implementado (aviso)";
        case KOS_HELP_PRIVATE: return "Compilar programa propio";
        case KOS_HELP_ROOT: return "Requiere root";
        case KOS_HELP_UNKNOWN: return "Sin ruta comprobada";
        default: return 0;
    }
}
static int help_set_snapshot(const char* arg) {
    const char* prefix = KOS_HELP_SNAPSHOT_PREFIX;
    while (*prefix) if (*arg++ != *prefix++) return 0;
    for (unsigned i = 0; i < HELP_COUNT; ++i)
        if (!arg[i] || !help_status(arg[i])) return 0;
    if (arg[HELP_COUNT]) return 0;
    help_snapshot = arg;
    return 1;
}
static const char* availability(const kos_help_entry_t* e) {
    return help_status(help_snapshot[e - help_entries]);
}

enum { HELP_NORMAL = 0x07, HELP_BAR = 0x2F, HELP_SELECTED = 0x3F, HELP_LABEL = 0x0B };

static char help_fold(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 'a' - 'A') : c; }

static int help_contains(const char* text, const char* term) {
    if (!*term) return 1;
    for (; *text; ++text) {
        unsigned i = 0;
        while (term[i] && text[i] && help_fold(term[i]) == help_fold(text[i])) ++i;
        if (!term[i]) return 1;
    }
    return 0;
}

static int help_text_detail(const kos_help_entry_t* e) {
    return emit(e->name) && emit(" [") && emit(e->category) && emit("]\n") &&
        emit("Para que sirve: ") && emit(e->purpose) && emit("\n") &&
        emit("Uso: ") && emit(e->usage) && emit("\n") &&
        emit("Ejemplo: ") && emit(e->example) && emit("\n") &&
        emit("Requisitos: ") && emit(e->requirements) && emit("\n") &&
        emit("Estado: ") && emit(availability(e)) && emit("\n") ? 0 : 1;
}

static int help_list(void) {
    if (!emit("Comandos de KOs | help <comando> para ver su ficha\n")) return 1;
    for (unsigned i = 0; i < HELP_COUNT; ++i)
        if (!emit(help_entries[i].name) || !emit(" - ") ||
            !emit(availability(&help_entries[i])) || !emit("\n")) return 1;
    return 0;
}

/* Wrap long fields at spaces. A token wider than the panel is split without
   dropping characters. All reads and writes are bounded by the field and the
   actual foreground viewport. */
static unsigned help_field(unsigned y, unsigned scroll, const char* label, const char* value) {
    const unsigned limit = console_surface.height - 1;
    const unsigned width = console_surface.width - 2;
    if (y >= scroll && y - scroll < limit - 2)
        kcurses_text(&console_surface, 1, 2 + y - scroll, label, HELP_LABEL);
    ++y;
    while (*value) {
        unsigned n = 0, split = 0;
        while (n < width && value[n]) {
            if (value[n] == ' ') split = n;
            ++n;
        }
        if (value[n] && value[n] != ' ' && split) n = split;
        if (y >= scroll && y - scroll < limit - 2)
            for (unsigned x = 0; x < n; ++x)
                kcurses_put(&console_surface, x + 1, 2 + y - scroll, value[x], HELP_NORMAL);
        ++y;
        value += n;
        while (*value == ' ') ++value;
    }
    return y;
}

static int help_panel(void) {
    unsigned selected = 0, first = 0, scroll = 0;
    const kos_help_entry_t* detail = 0;
    char filter[33] = {0};
    unsigned typed = 0;
    int editing = 0;
    for (;;) {
        kos_top_panel_info_t info;
        if (kcurses_query(&info) != KOS_SC_OK) return 1;
        if (info.cols < 28 || info.rows < 10) return help_list();
        kcurses_begin(&console_surface, info.cols, info.rows, HELP_NORMAL);
        kcurses_fill(&console_surface, 0, HELP_BAR);
        kcurses_text(&console_surface, 1, 0, "KOs Help | Ring 3", HELP_BAR);
        const unsigned footer = console_surface.height - 1;
        unsigned index[HELP_COUNT], count = 0;
        for (unsigned i = 0; i < HELP_COUNT; ++i) {
            const kos_help_entry_t* e = &help_entries[i];
            if (help_contains(e->name, filter) || help_contains(e->category, filter))
                index[count++] = i;
        }
        const unsigned page = console_surface.height - 4;
        if (selected >= count) selected = count ? count - 1 : 0;
        if (selected < first) first = selected;
        if (selected >= first + page) first = selected - page + 1;

        unsigned details_rows = 0;
        if (detail) {
            unsigned x = kcurses_text(&console_surface, 1, 1, detail->name, HELP_LABEL);
            if (console_surface.width >= 42)
                kcurses_text(&console_surface, x + 2, 1, detail->category, HELP_NORMAL);
            unsigned y = help_field(0, scroll, "Para que sirve:", detail->purpose);
            y = help_field(y, scroll, "Uso:", detail->usage);
            y = help_field(y, scroll, "Ejemplo:", detail->example);
            y = help_field(y, scroll, "Requisitos:", detail->requirements);
            details_rows = help_field(y, scroll, "Estado:", availability(detail));
        } else {
            unsigned x = kcurses_text(&console_surface, 1, 1, "Buscar: ", HELP_LABEL);
            x = kcurses_text(&console_surface, x, 1, filter, HELP_NORMAL);
            if (editing) kcurses_put(&console_surface, x, 1, '_', HELP_LABEL);
            x = kcurses_text(&console_surface, 1, 2, "Comandos: ", HELP_NORMAL);
            kcurses_number(&console_surface, x, 2, count, HELP_NORMAL);
            for (unsigned j = first; j < count && j - first < page; ++j) {
                unsigned y = 3 + j - first;
                const kos_help_entry_t* entry = &help_entries[index[j]];
                uint8_t attr = j == selected ? HELP_SELECTED : HELP_NORMAL;
                if (j == selected) kcurses_fill(&console_surface, y, attr);
                kcurses_text(&console_surface, 0, y, j == selected ? "> " : "  ", attr);
                kcurses_text(&console_surface, 2, y, entry->name, attr);
                if (console_surface.width >= 65) {
                    kcurses_text(&console_surface, 23, y, entry->category, attr);
                    kcurses_text(&console_surface, 39, y, availability(entry), attr);
                } else if (console_surface.width >= 40) {
                    kcurses_text(&console_surface, 23, y, availability(entry), attr);
                }
            }
            if (!count) kcurses_text(&console_surface, 1, 4, "No hay coincidencias.", HELP_LABEL);
        }
        kcurses_fill(&console_surface, footer, HELP_SELECTED);
        kcurses_text(&console_surface, 0, footer, detail ? "Flechas  Esc Volver  Q Salir" :
                     editing ? "Intro Aplicar  Esc Limpiar" :
                               "Flechas  Intro Detalle  / Buscar  Q Salir", HELP_SELECTED);
        if (kcurses_present(&console_surface) != KOS_SC_OK) return 1;

        int32_t key;
        while ((key = kcurses_key()) == KOS_SC_E_AGAIN)
            if (call(KOS_SC_SLEEP_TICKS, 1, 0, 0) != KOS_SC_OK) return 1;
        if (key < 0) return 1;
        const unsigned k = (unsigned)key;
        if (k == (uint8_t)KOS_KEY_F10 || (!editing && (k == 'q' || k == 'Q'))) return 0;
        if (editing) {
            if (k == '\n') editing = 0;
            else if (k == KOS_KEY_ESC) { typed = 0; filter[0] = 0; editing = 0; }
            else if (k == '\b' && typed) filter[--typed] = 0;
            else if (k >= 32 && k <= 126 && typed + 1 < sizeof(filter)) {
                filter[typed++] = (char)k;
                filter[typed] = 0;
            }
            selected = first = 0;
            continue;
        }
        if (detail) {
            const unsigned lines = footer - 2;
            const unsigned max_scroll = details_rows > lines ? details_rows - lines : 0;
            if (k == KOS_KEY_ESC || k == '\b' || k == '\n') detail = 0;
            else if (k == (uint8_t)KOS_KEY_DOWN && scroll < max_scroll) ++scroll;
            else if (k == (uint8_t)KOS_KEY_UP && scroll) --scroll;
            else if (k == (uint8_t)KOS_KEY_HOME) scroll = 0;
            else if (k == (uint8_t)KOS_KEY_END) scroll = max_scroll;
            else if (k == (uint8_t)KOS_KEY_PAGEUP) scroll = scroll > lines ? scroll - lines : 0;
            else if (k == (uint8_t)KOS_KEY_PAGEDOWN)
                scroll = scroll + lines < max_scroll ? scroll + lines : max_scroll;
            continue;
        }
        if (k == '/') editing = 1;
        else if (k == KOS_KEY_ESC) {
            if (!typed) return 0;
            typed = 0; filter[0] = 0; selected = first = 0;
        } else if (k == '\n' && count) { detail = &help_entries[index[selected]]; scroll = 0; }
        else if (k == (uint8_t)KOS_KEY_DOWN && selected + 1 < count) ++selected;
        else if (k == (uint8_t)KOS_KEY_UP && selected) --selected;
        else if (k == (uint8_t)KOS_KEY_PAGEDOWN) selected += page;
        else if (k == (uint8_t)KOS_KEY_PAGEUP) selected = selected > page ? selected - page : 0;
        else if (k == (uint8_t)KOS_KEY_HOME) selected = 0;
        else if (k == (uint8_t)KOS_KEY_END) selected = count ? count - 1 : 0;
    }
}

static int help_command(int argc, char** argv) {
    if (argc > 2 || (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help"))))
        return emit("Uso: help [comando|--list|--help]\n") &&
            emit("Sin argumentos: catalogo. Intro abre una ficha; / busca; Esc vuelve; Q sale.\n") ?
            (argc > 2 ? 2 : 0) : 1;
    if (argc == 2 && eq(argv[1], "--list")) return help_list();
    if (argc == 2) {
        for (unsigned i = 0; i < HELP_COUNT; ++i)
            if (eq(argv[1], help_entries[i].name)) return help_text_detail(&help_entries[i]);
        return emit("help: comando no incluido. Usa help --list.\n") ? 1 : 2;
    }
    kos_top_panel_info_t info;
    return kcurses_query(&info) == KOS_SC_OK ? help_panel() : help_list();
}
