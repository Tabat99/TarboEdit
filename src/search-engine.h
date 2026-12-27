/* GTK-independent search engine and isolated worker protocol. */
#ifndef TARBOEDIT_SEARCH_ENGINE_H
#define TARBOEDIT_SEARCH_ENGINE_H
#include <gio/gio.h>

#define SEARCH_RESULTS_LIMIT 1000u
#define SEARCH_MEMORY_LIMIT (32u * 1024 * 1024)

typedef enum { MODE_NORMAL, MODE_EXTENDED, MODE_REGEX } SearchMode;
typedef enum {
    FIND_NEXT = 1, COUNT, FIND_ALL, FIND_OPEN, REPLACE_ONE, REPLACE_ALL, REPLACE_OPEN, SWAP,
    COPY_TO_REPLACE, COPY_TO_FIND
} SearchAction;

typedef struct {
    int start, end;
    int char_start, char_end;
    char *replacement;
} Match;

typedef struct {
    char *text;
    GArray *matches;
    guint64 count;
    guint64 generation;
} Scan;


#define SEARCH_WORKER_OPTION "--tarboedit-search-worker"
#define SEARCH_PATTERN_LIMIT (32u * 1024)
#define SEARCH_WORKER_TIMEOUT_US (10 * G_TIME_SPAN_SECOND)
#define SEARCH_REQUEST_LIMIT (SEARCH_MEMORY_LIMIT + 5u * SEARCH_PATTERN_LIMIT + 4096u)
#define SEARCH_RESPONSE_LIMIT (64u * 1024 * 1024)

typedef struct {
    const char *text, *pattern, *replacement;
    int mode, action, first, last, left, right, previous_zero;
    gboolean case_sensitive, whole_word, dot_all, backward, wrap;
    guint rows;
    gsize budget;
} SearchRequest;

char *extended_text(const char *input, GError **error);
GRegex *compile_search(const char *input, int mode, gboolean case_sensitive,
                       gboolean whole_word, gboolean dot_all, GError **error);
char *regex_replacement(const char *input);
gboolean collect_matches(GRegex *regex, Scan *scan, int first, int last,
                          int action, int left, int right, int previous_zero,
                          gboolean backward, gboolean wrap, const char *replacement,
                          gboolean regex_mode, guint *rows, gsize *budget, GError **error);
void scan_clear(gpointer data);
void selection_navigation(int action, int first, int last, int *left, int *right,
                          gboolean backward, gboolean started);
GBytes *search_request_encode(const SearchRequest *request);
GBytes *search_worker_execute(GBytes *bytes, GError **error);
gboolean search_response_decode(GBytes *bytes, Scan *scan, guint *rows, gsize *budget, GError **error);
GSubprocess *search_worker_spawn(GError **error);
int search_worker_main(void);

#endif
