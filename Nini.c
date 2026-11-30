#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#ifndef ENABLE_VIRTUAL_TERMINAL_PROCESSING
#define ENABLE_VIRTUAL_TERMINAL_PROCESSING 0x0004
#endif

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TAB_STOP 4
#define QUIT_CONFIRMATIONS 3
#define STATUS_SIZE 256
#define PROMPT_SIZE 256
#define MAX_RENDER_COLUMNS 8192

enum EditorKey {
    KEY_ARROW_LEFT = 1000,
    KEY_ARROW_RIGHT,
    KEY_ARROW_UP,
    KEY_ARROW_DOWN,
    KEY_HOME,
    KEY_END,
    KEY_DELETE,
    KEY_PAGE_UP,
    KEY_PAGE_DOWN
};

typedef struct EditorRow {
    char *chars;
    int length;
    char *render;
    int render_length;
} EditorRow;

typedef struct EditorConfig {
    HANDLE input;
    HANDLE output;

    DWORD original_input_mode;
    DWORD original_output_mode;

    int input_mode_saved;
    int output_mode_saved;
    int input_mode_changed;
    int output_mode_changed;
    int alt_screen_active;
    int cursor_hidden;

    int cx;
    int cy;
    int preferred_cx;
    int preferred_cx_valid;

    int row_offset;
    int col_offset;
    int screen_rows;
    int screen_cols;

    int row_count;
    EditorRow *rows;

    int dirty;
    int ends_with_newline;

    char *filename;

    char status[STATUS_SIZE];
    time_t status_time;
} EditorConfig;

static EditorConfig E;

static void cleanup_editor(void);
static void refresh_screen(void);

static void *xrealloc(void *ptr, size_t size) {
    void *result = realloc(ptr, size);

    if (!result && size != 0) {
        fprintf(stderr, "Nini: out of memory\n");
        exit(EXIT_FAILURE);
    }

    return result;
}

static char *xstrdup(const char *text) {
    if (!text)
        return NULL;

    size_t length = strlen(text) + 1;
    char *copy = malloc(length);

    if (!copy) {
        fprintf(stderr, "Nini: out of memory\n");
        exit(EXIT_FAILURE);
    }

    memcpy(copy, text, length);
    return copy;
}

static void set_status(const char *format, ...) {
    va_list args;

    va_start(args, format);
    vsnprintf(E.status, sizeof(E.status), format, args);
    va_end(args);

    E.status[sizeof(E.status) - 1] = '\0';
    E.status_time = time(NULL);
}

static int write_text(const char *text, DWORD length) {
    DWORD total = 0;

    while (total < length) {
        DWORD written = 0;

        if (!WriteConsoleA(
                E.output,
                text + total,
                length - total,
                &written,
                NULL
            ) || written == 0) {
            return 0;
        }

        total += written;
    }

    return 1;
}

static int write_cstr(const char *text) {
    size_t length = strlen(text);

    if (length > MAXDWORD)
        return 0;

    return write_text(text, (DWORD)length);
}

static int enable_console_mode(void) {
    E.input = GetStdHandle(STD_INPUT_HANDLE);
    E.output = GetStdHandle(STD_OUTPUT_HANDLE);

    if (!E.input || E.input == INVALID_HANDLE_VALUE ||
        !E.output || E.output == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Nini: unable to access console\n");
        return 0;
    }

    if (!GetConsoleMode(E.input, &E.original_input_mode)) {
        fprintf(stderr, "Nini: stdin is not a console\n");
        return 0;
    }

    E.input_mode_saved = 1;

    if (!GetConsoleMode(E.output, &E.original_output_mode)) {
        fprintf(stderr, "Nini: stdout is not a console\n");
        return 0;
    }

    E.output_mode_saved = 1;

    DWORD input_mode = E.original_input_mode;

    input_mode &= ~(ENABLE_LINE_INPUT |
                    ENABLE_ECHO_INPUT |
                    ENABLE_PROCESSED_INPUT |
                    ENABLE_QUICK_EDIT_MODE);

    input_mode |= ENABLE_WINDOW_INPUT |
                  ENABLE_EXTENDED_FLAGS;

    if (!SetConsoleMode(E.input, input_mode)) {
        fprintf(stderr, "Nini: cannot configure console input\n");
        return 0;
    }

    E.input_mode_changed = 1;

    DWORD output_mode = E.original_output_mode |
                        ENABLE_VIRTUAL_TERMINAL_PROCESSING;

    if (!SetConsoleMode(E.output, output_mode)) {
        fprintf(stderr, "Nini: virtual terminal output unavailable\n");
        return 0;
    }

    E.output_mode_changed = 1;

    return 1;
}

static void restore_console(void) {
    if (E.output_mode_changed) {
        if (E.alt_screen_active) {
            write_cstr("\x1b[?25h\x1b[0m\x1b[?1049l");
            E.alt_screen_active = 0;
        } else if (E.cursor_hidden) {
            write_cstr("\x1b[?25h\x1b[0m");
        }

        E.cursor_hidden = 0;
    }

    if (E.input_mode_saved && E.input_mode_changed) {
        SetConsoleMode(E.input, E.original_input_mode);
        E.input_mode_changed = 0;
    }

    if (E.output_mode_saved && E.output_mode_changed) {
        SetConsoleMode(E.output, E.original_output_mode);
        E.output_mode_changed = 0;
    }
}

static void get_window_size(void) {
    CONSOLE_SCREEN_BUFFER_INFO info;

    if (GetConsoleScreenBufferInfo(E.output, &info)) {
        E.screen_rows = info.srWindow.Bottom -
                        info.srWindow.Top + 1;

        E.screen_cols = info.srWindow.Right -
                        info.srWindow.Left + 1;
    } else {
        E.screen_rows = 24;
        E.screen_cols = 80;
    }

    if (E.screen_rows < 3)
        E.screen_rows = 3;

    if (E.screen_cols < 1)
        E.screen_cols = 1;

    E.screen_rows -= 2;
}

static int read_key(void) {
    for (;;) {
        INPUT_RECORD record;
        DWORD count = 0;

        if (!ReadConsoleInputW(E.input, &record, 1, &count) ||
            count == 0) {
            return -1;
        }

        if (record.EventType == WINDOW_BUFFER_SIZE_EVENT) {
            get_window_size();
            continue;
        }

        if (record.EventType != KEY_EVENT ||
            !record.Event.KeyEvent.bKeyDown) {
            continue;
        }

        KEY_EVENT_RECORD key = record.Event.KeyEvent;

        WORD vk = key.wVirtualKeyCode;
        WCHAR ch = key.uChar.UnicodeChar;

        DWORD control = key.dwControlKeyState;

        int ctrl = (control & (
            LEFT_CTRL_PRESSED |
            RIGHT_CTRL_PRESSED
        )) != 0;

        if (ctrl) {
            if (vk == 'Q') return 17;
            if (vk == 'S') return 19;
            if (vk == 'F') return 6;
        }

        switch (vk) {
            case VK_LEFT:   return KEY_ARROW_LEFT;
            case VK_RIGHT:  return KEY_ARROW_RIGHT;
            case VK_UP:     return KEY_ARROW_UP;
            case VK_DOWN:   return KEY_ARROW_DOWN;
            case VK_HOME:   return KEY_HOME;
            case VK_END:    return KEY_END;
            case VK_DELETE: return KEY_DELETE;
            case VK_PRIOR:  return KEY_PAGE_UP;
            case VK_NEXT:   return KEY_PAGE_DOWN;
            case VK_BACK:   return 8;
            case VK_RETURN: return '\r';
            case VK_ESCAPE: return 27;
            case VK_TAB:    return '\t';
            default: break;
        }

        if (ch >= 32 && ch <= 126)
            return (int)ch;
    }
}

static void free_row(EditorRow *row) {
    if (!row)
        return;

    free(row->chars);
    free(row->render);

    memset(row, 0, sizeof(*row));
}

static void update_row_render(EditorRow *row) {
    size_t capacity = (size_t)row->length + 1;

    for (int i = 0; i < row->length; i++) {
        if (row->chars[i] == '\t') {
            if (capacity > SIZE_MAX - (TAB_STOP - 1)) {
                fprintf(stderr, "Nini: line too long\n");
                exit(EXIT_FAILURE);
            }

            capacity += TAB_STOP - 1;
        }
    }

    row->render = xrealloc(row->render, capacity);

    int output = 0;

    for (int i = 0; i < row->length; i++) {
        if (row->chars[i] == '\t') {
            do {
                row->render[output++] = ' ';
            } while (output % TAB_STOP != 0);
        } else {
            row->render[output++] = row->chars[i];
        }
    }

    row->render[output] = '\0';
    row->render_length = output;
}

static void insert_row(int at, const char *text, int length) {
    if (at < 0 || at > E.row_count ||
        length < 0 || !text) {
        return;
    }

    if (E.row_count == INT_MAX)
        return;

    E.rows = xrealloc(
        E.rows,
        sizeof(EditorRow) * (size_t)(E.row_count + 1)
    );

    memmove(
        &E.rows[at + 1],
        &E.rows[at],
        sizeof(EditorRow) * (size_t)(E.row_count - at)
    );

    EditorRow *row = &E.rows[at];

    memset(row, 0, sizeof(*row));

    row->chars = malloc((size_t)length + 1);

    if (!row->chars) {
        fprintf(stderr, "Nini: out of memory\n");
        exit(EXIT_FAILURE);
    }

    memcpy(row->chars, text, (size_t)length);

    row->chars[length] = '\0';
    row->length = length;

    update_row_render(row);

    E.row_count++;
    E.dirty++;
}

static void delete_row(int at) {
    if (at < 0 || at >= E.row_count)
        return;

    free_row(&E.rows[at]);

    memmove(
        &E.rows[at],
        &E.rows[at + 1],
        sizeof(EditorRow) * (size_t)(E.row_count - at - 1)
    );

    E.row_count--;
    E.dirty++;

    if (E.row_count == 0) {
        free(E.rows);
        E.rows = NULL;
    } else {
        E.rows = xrealloc(
            E.rows,
            sizeof(EditorRow) * (size_t)E.row_count
        );
    }
}

static void clear_rows(void) {
    for (int i = 0; i < E.row_count; i++)
        free_row(&E.rows[i]);

    free(E.rows);

    E.rows = NULL;
    E.row_count = 0;
}

static void insert_char(int c) {
    if (E.cy < 0 || E.cy > E.row_count)
        return;

    if (E.cy == E.row_count) {
        insert_row(E.row_count, "", 0);
        E.ends_with_newline = 0;
    }

    if (E.cy >= E.row_count)
        return;

    EditorRow *row = &E.rows[E.cy];

    if (E.cx < 0)
        E.cx = 0;

    if (E.cx > row->length)
        E.cx = row->length;

    if (row->length == INT_MAX)
        return;

    row->chars = xrealloc(
        row->chars,
        (size_t)row->length + 2
    );

    memmove(
        row->chars + E.cx + 1,
        row->chars + E.cx,
        (size_t)(row->length - E.cx + 1)
    );

    row->chars[E.cx] = (char)c;

    row->length++;
    E.cx++;

    update_row_render(row);

    E.dirty++;
    E.preferred_cx_valid = 0;
}

static void append_to_row(EditorRow *row,
                          const char *text,
                          int length) {
    if (length <= 0)
        return;

    if (row->length > INT_MAX - length)
        return;

    row->chars = xrealloc(
        row->chars,
        (size_t)row->length + (size_t)length + 1
    );

    memcpy(
        row->chars + row->length,
        text,
        (size_t)length
    );

    row->length += length;
    row->chars[row->length] = '\0';

    update_row_render(row);

    E.dirty++;
}

static void delete_char(void) {
    if (E.cy < 0 || E.cy > E.row_count)
        return;

    if (E.cy == E.row_count) {
        if (E.ends_with_newline && E.row_count > 0) {
            E.ends_with_newline = 0;
            E.cy = E.row_count - 1;
            E.cx = E.rows[E.cy].length;
            E.dirty++;
        } else if (E.row_count > 0) {
            E.cy--;
            E.cx = E.rows[E.cy].length;
        }

        E.preferred_cx_valid = 0;
        return;
    }

    if (E.cx > 0) {
        EditorRow *row = &E.rows[E.cy];

        if (E.cx > row->length)
            E.cx = row->length;

        memmove(
            row->chars + E.cx - 1,
            row->chars + E.cx,
            (size_t)(row->length - E.cx + 1)
        );

        row->length--;
        E.cx--;

        update_row_render(row);

        E.dirty++;

    } else if (E.cy > 0) {
        EditorRow *previous = &E.rows[E.cy - 1];

        int previous_length = previous->length;

        append_to_row(
            previous,
            E.rows[E.cy].chars,
            E.rows[E.cy].length
        );

        delete_row(E.cy);

        E.cy--;
        E.cx = previous_length;
    }

    E.preferred_cx_valid = 0;
}

static void delete_forward(void) {
    if (E.cy < 0 || E.cy >= E.row_count)
        return;

    EditorRow *row = &E.rows[E.cy];

    if (E.cx < row->length) {
        memmove(
            row->chars + E.cx,
            row->chars + E.cx + 1,
            (size_t)(row->length - E.cx)
        );

        row->length--;

        update_row_render(row);

        E.dirty++;

    } else if (E.cy < E.row_count - 1) {
        append_to_row(
            row,
            E.rows[E.cy + 1].chars,
            E.rows[E.cy + 1].length
        );

        delete_row(E.cy + 1);

    } else if (E.ends_with_newline) {
        E.ends_with_newline = 0;
        E.dirty++;
    }

    E.preferred_cx_valid = 0;
}

static void insert_newline(void) {
    if (E.cy < 0 || E.cy > E.row_count)
        return;

    if (E.cy == E.row_count) {
        if (E.row_count == 0 || E.ends_with_newline) {
            insert_row(E.row_count, "", 0);
            E.cy++;
        }

        E.ends_with_newline = 1;
        E.cx = 0;
        E.preferred_cx_valid = 0;

        return;
    }

    EditorRow *row = &E.rows[E.cy];

    if (E.cx < 0)
        E.cx = 0;

    if (E.cx > row->length)
        E.cx = row->length;

    insert_row(
        E.cy + 1,
        row->chars + E.cx,
        row->length - E.cx
    );

    row = &E.rows[E.cy];

    row->length = E.cx;
    row->chars[row->length] = '\0';

    update_row_render(row);

    E.cy++;
    E.cx = 0;
    E.preferred_cx_valid = 0;
}

static int cursor_to_render_x(const EditorRow *row, int cx) {
    int rx = 0;

    if (cx < 0)
        cx = 0;

    if (cx > row->length)
        cx = row->length;

    for (int i = 0; i < cx; i++) {
        if (row->chars[i] == '\t')
            rx += TAB_STOP - 1 - (rx % TAB_STOP);

        rx++;
    }

    return rx;
}

static int render_x_to_cursor(const EditorRow *row, int rx) {
    int current = 0;

    if (rx < 0)
        return 0;

    for (int cx = 0; cx < row->length; cx++) {
        int next = current;

        if (row->chars[cx] == '\t')
            next += TAB_STOP - 1 - (next % TAB_STOP);

        next++;

        if (next > rx)
            return cx;

        current = next;
    }

    return row->length;
}

static void move_cursor(int key) {
    EditorRow *row = E.cy < E.row_count
                     ? &E.rows[E.cy] : NULL;

    if (key == KEY_ARROW_UP || key == KEY_ARROW_DOWN) {
        if (!E.preferred_cx_valid) {
            E.preferred_cx = E.cx;
            E.preferred_cx_valid = 1;
        }

        if (key == KEY_ARROW_UP && E.cy > 0)
            E.cy--;

        if (key == KEY_ARROW_DOWN &&
            E.cy < E.row_count - (E.ends_with_newline ? 0 : 1))
            E.cy++;

        row = E.cy < E.row_count ? &E.rows[E.cy] : NULL;

        int length = row ? row->length : 0;

        E.cx = E.preferred_cx < length
               ? E.preferred_cx : length;

        return;
    }

    E.preferred_cx_valid = 0;

    switch (key) {
        case KEY_ARROW_LEFT:
            if (E.cx > 0) {
                E.cx--;
            } else if (E.cy > 0) {
                E.cy--;
                E.cx = E.rows[E.cy].length;
            }
            break;

        case KEY_ARROW_RIGHT:
            if (row && E.cx < row->length) {
                E.cx++;
            } else if (row && E.cx == row->length &&
                       (E.cy < E.row_count - 1 || E.ends_with_newline)) {
                E.cy++;
                E.cx = 0;
            }
            break;
    }

    row = E.cy < E.row_count ? &E.rows[E.cy] : NULL;

    int length = row ? row->length : 0;

    if (E.cx > length)
        E.cx = length;

    if (E.cx < 0)
        E.cx = 0;
}

static void scroll_editor(void) {
    if (E.screen_rows < 1)
        E.screen_rows = 1;

    if (E.screen_cols < 1)
        E.screen_cols = 1;

    if (E.cy < 0)
        E.cy = 0;

    if (E.cy > E.row_count)
        E.cy = E.row_count;

    int rx = E.cx;

    if (E.cy < E.row_count)
        rx = cursor_to_render_x(&E.rows[E.cy], E.cx);

    if (E.cy < E.row_offset)
        E.row_offset = E.cy;

    if (E.cy >= E.row_offset + E.screen_rows)
        E.row_offset = E.cy - E.screen_rows + 1;

    if (rx < E.col_offset)
        E.col_offset = rx;

    if (rx >= E.col_offset + E.screen_cols)
        E.col_offset = rx - E.screen_cols + 1;

    if (E.row_offset < 0)
        E.row_offset = 0;

    if (E.col_offset < 0)
        E.col_offset = 0;
}

static void append_loaded_row(EditorRow **rows,
                              int *count,
                              const char *text,
                              int length) {
    if (*count == INT_MAX) {
        fprintf(stderr, "Nini: too many lines\n");
        exit(EXIT_FAILURE);
    }

    *rows = xrealloc(
        *rows,
        sizeof(EditorRow) * (size_t)(*count + 1)
    );

    EditorRow *row = &(*rows)[*count];

    memset(row, 0, sizeof(*row));

    row->chars = malloc((size_t)length + 1);

    if (!row->chars) {
        fprintf(stderr, "Nini: out of memory\n");
        exit(EXIT_FAILURE);
    }

    memcpy(row->chars, text, (size_t)length);

    row->chars[length] = '\0';
    row->length = length;

    update_row_render(row);

    (*count)++;
}

static void free_row_array(EditorRow *rows, int count) {
    for (int i = 0; i < count; i++)
        free_row(&rows[i]);

    free(rows);
}

static int open_file(const char *filename) {
    FILE *file = fopen(filename, "rb");

    if (!file) {
        if (errno != ENOENT) {
            set_status("Cannot open file: %s", strerror(errno));
            return 0;
        }

        clear_rows();

        free(E.filename);
        E.filename = xstrdup(filename);

        E.dirty = 0;
        E.ends_with_newline = 0;

        E.cx = 0;
        E.cy = 0;

        E.row_offset = 0;
        E.col_offset = 0;

        set_status("New file: %s", filename);

        return 1;
    }

    EditorRow *new_rows = NULL;
    int new_count = 0;

    char *line = NULL;
    size_t used = 0;
    size_t capacity = 0;

    int ch;
    int success = 1;
    int last_was_newline = 0;

    while ((ch = fgetc(file)) != EOF) {
        last_was_newline = (ch == '\n');

        if (ch == '\n') {
            if (used > 0 && line[used - 1] == '\r')
                used--;

            if (used > INT_MAX) {
                success = 0;
                break;
            }

            append_loaded_row(
                &new_rows,
                &new_count,
                line ? line : "",
                (int)used
            );

            used = 0;

        } else {
            if (used >= INT_MAX) {
                success = 0;
                break;
            }

            if (used + 1 >= capacity) {
                size_t next = capacity ? capacity * 2 : 128;

                if (next < capacity || next <= used + 1)
                    next = used + 2;

                line = xrealloc(line, next);
                capacity = next;
            }

            line[used++] = (char)ch;
        }
    }

    if (ferror(file))
        success = 0;

    if (success && used > 0) {
        if (line[used - 1] == '\r')
            used--;

        append_loaded_row(
            &new_rows,
            &new_count,
            line,
            (int)used
        );
    }

    free(line);

    if (fclose(file) != 0)
        success = 0;

    if (!success) {
        free_row_array(new_rows, new_count);
        set_status("Error reading file");
        return 0;
    }

    clear_rows();

    E.rows = new_rows;
    E.row_count = new_count;

    free(E.filename);
    E.filename = xstrdup(filename);

    E.dirty = 0;
    E.ends_with_newline = last_was_newline;

    E.cx = 0;
    E.cy = 0;

    E.row_offset = 0;
    E.col_offset = 0;

    E.preferred_cx_valid = 0;

    set_status("Opened %s", filename);

    return 1;
}

static int prompt_filename(char *name, size_t size) {
    size_t used = 0;

    name[0] = '\0';

    for (;;) {
        set_status("Save As: %s  Enter=save  Esc=cancel", name);

        refresh_screen();

        int key = read_key();

        if (key == -1)
            return 0;

        if (key == 27) {
            set_status("Save cancelled");
            return 0;
        }

        if (key == '\r') {
            if (used == 0)
                continue;

            name[used] = '\0';
            return 1;
        }

        if ((key == 8 || key == KEY_DELETE) && used > 0) {
            name[--used] = '\0';
        } else if (key >= 32 && key < 127 &&
                   used + 1 < size) {
            name[used++] = (char)key;
            name[used] = '\0';
        }
    }
}

static int save_file(void) {
    char *new_filename = NULL;
    const char *target = E.filename;

    if (!target) {
        char name[PROMPT_SIZE];

        if (!prompt_filename(name, sizeof(name)))
            return 0;

        new_filename = xstrdup(name);
        target = new_filename;
    }

    char directory[MAX_PATH];
    char temp_name[MAX_PATH];

    size_t path_length = strlen(target);

    if (path_length >= sizeof(directory)) {
        set_status("Filename is too long");
        free(new_filename);
        return 0;
    }

    memcpy(directory, target, path_length + 1);

    char *slash1 = strrchr(directory, '\\');
    char *slash2 = strrchr(directory, '/');

    char *slash = slash1;

    if (slash2 && (!slash || slash2 > slash))
        slash = slash2;

    if (slash) {
        if (slash == directory)
            slash[1] = '\0';
        else
            *slash = '\0';
    } else {
        strcpy(directory, ".");
    }

    if (!GetTempFileNameA(directory, "nni", 0, temp_name)) {
        set_status("Cannot create temporary file: %lu",
                   (unsigned long)GetLastError());

        free(new_filename);
        return 0;
    }

    FILE *file = fopen(temp_name, "wb");

    if (!file) {
        DeleteFileA(temp_name);

        set_status("Cannot open temporary file: %s",
                   strerror(errno));

        free(new_filename);
        return 0;
    }

    int ok = 1;

    for (int i = 0; i < E.row_count; i++) {
        if (E.rows[i].length > 0) {
            size_t length = (size_t)E.rows[i].length;

            if (fwrite(E.rows[i].chars, 1, length, file) != length) {
                ok = 0;
                break;
            }
        }

        if (i + 1 < E.row_count || E.ends_with_newline) {
            if (fputc('\n', file) == EOF) {
                ok = 0;
                break;
            }
        }
    }

    if (fflush(file) != 0)
        ok = 0;

    if (fclose(file) != 0)
        ok = 0;

    if (!ok) {
        DeleteFileA(temp_name);

        set_status("File write failed");

        free(new_filename);
        return 0;
    }

    if (!MoveFileExA(
            temp_name,
            target,
            MOVEFILE_REPLACE_EXISTING |
            MOVEFILE_WRITE_THROUGH
        )) {

        DWORD error = GetLastError();

        DeleteFileA(temp_name);

        set_status("Cannot replace file: Windows error %lu",
                   (unsigned long)error);

        free(new_filename);
        return 0;
    }

    if (new_filename)
        E.filename = new_filename;

    E.dirty = 0;

    set_status("%d lines saved to %s",
               E.row_count,
               E.filename);

    return 1;
}

static int find_match(const char *query,
                      int start_row,
                      int start_column,
                      int direction,
                      int *found_row,
                      int *found_column) {
    if (!query || !*query || E.row_count == 0)
        return 0;

    int query_length = (int)strlen(query);
    int row = start_row;

    if (row < 0)
        row = 0;
    if (row >= E.row_count)
        row = E.row_count - 1;

    for (int step = 0; step < E.row_count; step++) {
        EditorRow *current = &E.rows[row];
        int last = current->render_length - query_length;

        if (last >= 0) {
            if (step == 0) {
                if (direction > 0) {
                    int first = start_column;
                    if (first < 0) first = 0;
                    for (int col = first; col <= last; col++) {
                        if (memcmp(current->render + col, query, (size_t)query_length) == 0) {
                            *found_row = row;
                            *found_column = render_x_to_cursor(current, col);
                            return 1;
                        }
                    }
                } else {
                    int first = start_column;
                    if (first > last) first = last;
                    for (int col = first; col >= 0; col--) {
                        if (memcmp(current->render + col, query, (size_t)query_length) == 0) {
                            *found_row = row;
                            *found_column = render_x_to_cursor(current, col);
                            return 1;
                        }
                    }
                }
            } else if (direction > 0) {
                for (int col = 0; col <= last; col++) {
                    if (memcmp(current->render + col, query, (size_t)query_length) == 0) {
                        *found_row = row;
                        *found_column = render_x_to_cursor(current, col);
                        return 1;
                    }
                }
            } else {
                for (int col = last; col >= 0; col--) {
                    if (memcmp(current->render + col, query, (size_t)query_length) == 0) {
                        *found_row = row;
                        *found_column = render_x_to_cursor(current, col);
                        return 1;
                    }
                }
            }
        }

        row = (row + direction + E.row_count) % E.row_count;
    }

    return 0;
}

static void prompt_search(void) {
    char query[PROMPT_SIZE] = "";
    size_t used = 0;

    int original_cx = E.cx;
    int original_cy = E.cy;
    int original_row_offset = E.row_offset;
    int original_col_offset = E.col_offset;

    int found_row = -1;
    int found_column = 0;
    int found = 0;

    for (;;) {
        set_status("Find: %s  Up/Down: navigate  Enter: finish  Esc: cancel",
                   query);

        refresh_screen();

        int key = read_key();

        if (key == -1) {
            set_status("Console input error");
            return;
        }

        if (key == 27) {
            E.cx = original_cx;
            E.cy = original_cy;
            E.row_offset = original_row_offset;
            E.col_offset = original_col_offset;

            set_status("Search cancelled");
            return;
        }

        if (key == '\r')
            break;

        if (key == KEY_ARROW_DOWN || key == KEY_ARROW_UP) {
            if (used > 0) {
                int direction = key == KEY_ARROW_DOWN ? 1 : -1;
                int start_row = found ? found_row : E.cy;
                int start_column = found
                    ? cursor_to_render_x(&E.rows[found_row], found_column)
                      + (direction > 0 ? 1 : -1)
                    : (E.cy < E.row_count
                       ? cursor_to_render_x(&E.rows[E.cy], E.cx) : 0);

                if (find_match(
                        query,
                        start_row,
                        start_column,
                        direction,
                        &found_row,
                        &found_column
                    )) {

                    E.cy = found_row;
                    E.cx = found_column;
                    found = 1;

                } else {
                    set_status("No further matches");
                }
            }

            continue;
        }

        if ((key == 8 || key == KEY_DELETE) && used > 0) {
            query[--used] = '\0';
        } else if (key >= 32 && key < 127 &&
                   used + 1 < sizeof(query)) {
            query[used++] = (char)key;
            query[used] = '\0';
        }

        found = 0;

        if (used > 0) {
            if (find_match(
                    query,
                    E.cy,
                    E.cy < E.row_count
                        ? cursor_to_render_x(&E.rows[E.cy], E.cx) : 0,
                    1,
                    &found_row,
                    &found_column
                )) {

                E.cy = found_row;
                E.cx = found_column;
                found = 1;
            }
        }
    }

    if (used == 0 || !found) {
        E.cx = original_cx;
        E.cy = original_cy;
        E.row_offset = original_row_offset;
        E.col_offset = original_col_offset;

        if (used == 0)
            set_status("Empty search");
        else
            set_status("Text not found: %s", query);

    } else {
        set_status("Found: %s", query);
    }

    E.preferred_cx_valid = 0;
}

static void draw_rows(void) {
    char buffer[MAX_RENDER_COLUMNS];

    for (int y = 0; y < E.screen_rows; y++) {
        int file_row = y + E.row_offset;

        write_cstr("\x1b[2K");

        if (file_row >= E.row_count) {
            if (E.row_count == 0 && y == E.screen_rows / 3) {
                char welcome[128];

                int length = snprintf(
                    welcome,
                    sizeof(welcome),
                    "Nini - Windows Text Editor"
                );

                if (length < 0)
                    length = 0;

                if (length > E.screen_cols)
                    length = E.screen_cols;

                int padding = (E.screen_cols - length) / 2;

                if (padding > 0) {
                    write_cstr("~");
                    padding--;
                }

                while (padding-- > 0)
                    write_cstr(" ");

                if (length > 0)
                    write_text(welcome, (DWORD)length);

            } else {
                write_cstr("~");
            }

        } else {
            EditorRow *row = &E.rows[file_row];

            int start = E.col_offset;

            if (start < 0)
                start = 0;

            if (start > row->render_length)
                start = row->render_length;

            int visible = row->render_length - start;

            if (visible > E.screen_cols)
                visible = E.screen_cols;

            if (visible >= MAX_RENDER_COLUMNS)
                visible = MAX_RENDER_COLUMNS - 1;

            int out = 0;

            for (int i = 0; i < visible; i++) {
                unsigned char ch =
                    (unsigned char)row->render[start + i];

                buffer[out++] =
                    (ch < 32 || ch == 127) ? '?' : (char)ch;
            }

            if (out > 0)
                write_text(buffer, (DWORD)out);
        }

        write_cstr("\r\n");
    }
}

static void draw_status_bar(void) {
    char left[STATUS_SIZE];
    char right[STATUS_SIZE];

    snprintf(
        left,
        sizeof(left),
        "%.32s%s - %d lines %s",
        E.filename ? E.filename : "[No Name]",
        E.filename && strlen(E.filename) > 32 ? "..." : "",
        E.row_count,
        E.dirty ? "(modified)" : ""
    );

    snprintf(
        right,
        sizeof(right),
        "%d/%d",
        E.row_count == 0 ? 0 : E.cy + 1,
        E.row_count
    );

    write_cstr("\x1b[7m");

    int left_length = (int)strlen(left);
    int right_length = (int)strlen(right);

    if (right_length > E.screen_cols)
        right_length = E.screen_cols;

    if (left_length > E.screen_cols - right_length)
        left_length = E.screen_cols - right_length;

    if (left_length < 0)
        left_length = 0;

    if (left_length > 0)
        write_text(left, (DWORD)left_length);

    int spaces = E.screen_cols - left_length - right_length;

    while (spaces-- > 0)
        write_cstr(" ");

    if (right_length > 0)
        write_text(right, (DWORD)right_length);

    write_cstr("\x1b[0m\r\n");
}

static void draw_message_bar(void) {
    write_cstr("\x1b[2K");

    if (E.status[0] &&
        time(NULL) - E.status_time < 5) {

        int length = (int)strlen(E.status);

        if (length > E.screen_cols)
            length = E.screen_cols;

        if (length > 0)
            write_text(E.status, (DWORD)length);
    }
}

static void refresh_screen(void) {
    scroll_editor();

    if (!write_cstr("\x1b[?25l\x1b[H"))
        return;

    E.cursor_hidden = 1;

    draw_rows();
    draw_status_bar();
    draw_message_bar();

    int rx = E.cx;

    if (E.cy < E.row_count)
        rx = cursor_to_render_x(&E.rows[E.cy], E.cx);

    int screen_y = E.cy - E.row_offset + 1;
    int screen_x = rx - E.col_offset + 1;

    if (screen_y < 1)
        screen_y = 1;

    if (screen_y > E.screen_rows)
        screen_y = E.screen_rows;

    if (screen_x < 1)
        screen_x = 1;

    if (screen_x > E.screen_cols)
        screen_x = E.screen_cols;

    char cursor[64];

    int length = snprintf(
        cursor,
        sizeof(cursor),
        "\x1b[%d;%dH\x1b[?25h",
        screen_y,
        screen_x
    );

    if (length > 0 && (size_t)length < sizeof(cursor)) {
        if (write_text(cursor, (DWORD)length))
            E.cursor_hidden = 0;
    }
}

static void cleanup_editor(void) {
    clear_rows();

    free(E.filename);
    E.filename = NULL;

    restore_console();
}

static int process_keypress(void) {
    static int quit_count = QUIT_CONFIRMATIONS;

    int key = read_key();

    if (key == -1) {
        set_status("Console input error");
        return 0;
    }

    switch (key) {
        case '\r':
            insert_newline();
            break;

        case 17:
            if (E.dirty && quit_count > 0) {
                set_status(
                    "Unsaved changes! Press Ctrl-Q %d more time(s) to quit.",
                    quit_count
                );

                quit_count--;
                return 1;
            }

            return 0;

        case 19:
            save_file();
            break;

        case 6:
            prompt_search();
            break;

        case KEY_HOME:
            E.cx = 0;
            E.preferred_cx_valid = 0;
            break;

        case KEY_END:
            if (E.cy < E.row_count)
                E.cx = E.rows[E.cy].length;

            E.preferred_cx_valid = 0;
            break;

        case 8:
            delete_char();
            break;

        case KEY_DELETE:
            delete_forward();
            break;

        case KEY_PAGE_UP:
        case KEY_PAGE_DOWN:
            if (key == KEY_PAGE_UP)
                E.cy -= E.screen_rows;
            else
                E.cy += E.screen_rows;

            if (E.cy < 0)
                E.cy = 0;

            int max_row = E.row_count - (E.ends_with_newline ? 0 : 1);
            if (max_row < 0)
                max_row = 0;
            if (E.cy > max_row)
                E.cy = max_row;

            if (E.cy < E.row_count &&
                E.cx > E.rows[E.cy].length) {
                E.cx = E.rows[E.cy].length;
            }

            E.preferred_cx_valid = 0;
            break;

        case KEY_ARROW_LEFT:
        case KEY_ARROW_RIGHT:
        case KEY_ARROW_UP:
        case KEY_ARROW_DOWN:
            move_cursor(key);
            break;

        case '\t': {
            int rx = E.cx;

            if (E.cy < E.row_count) {
                rx = cursor_to_render_x(
                    &E.rows[E.cy],
                    E.cx
                );
            }

            int spaces = TAB_STOP - (rx % TAB_STOP);

            for (int i = 0; i < spaces; i++)
                insert_char(' ');

            break;
        }

        case 27:
            break;

        default:
            if (key >= 32 && key < 127)
                insert_char(key);

            break;
    }

    quit_count = QUIT_CONFIRMATIONS;

    return 1;
}

static int initialize_editor(void) {
    memset(&E, 0, sizeof(E));

    E.input = INVALID_HANDLE_VALUE;
    E.output = INVALID_HANDLE_VALUE;

    if (!enable_console_mode())
        return 0;

    E.alt_screen_active = 1;

    if (!write_cstr("\x1b[?1049h\x1b[2J\x1b[H\x1b[?25h")) {
        fprintf(stderr, "Nini: cannot initialize terminal display\n");
        return 0;
    }

    get_window_size();

    set_status(
        "Nini | Ctrl-S: Save | Ctrl-F: Find | Ctrl-Q: Quit"
    );

    return 1;
}

int main(int argc, char **argv) {
    if (!initialize_editor()) {
        cleanup_editor();
        return EXIT_FAILURE;
    }

    if (atexit(cleanup_editor) != 0) {
        cleanup_editor();

        fprintf(stderr, "Nini: cannot register cleanup handler\n");
        return EXIT_FAILURE;
    }

    if (argc > 1 && !open_file(argv[1])) {
        cleanup_editor();
        return EXIT_FAILURE;
    }

    for (;;) {
        refresh_screen();

        if (!process_keypress())
            break;
    }

    return EXIT_SUCCESS;
}