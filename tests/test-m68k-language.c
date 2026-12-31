/* Exercise the bundled Motorola 68k assembler language with the real GtkSourceView lexer. */
#include <gtksourceview/gtksource.h>
#include <string.h>

static GtkSourceLanguageManager *assembly_manager(void)
{
    GtkSourceLanguageManager *manager = gtk_source_language_manager_new();
    const char *directory = g_getenv("TARBOEDIT_TEST_LANGUAGE_DIR");
    g_assert_nonnull(directory);
    const char *const *defaults = gtk_source_language_manager_get_search_path(manager);
    g_autoptr(GPtrArray) paths = g_ptr_array_new();
    g_ptr_array_add(paths, (gpointer)directory);
    for (guint i = 0; defaults[i]; ++i)
        g_ptr_array_add(paths, (gpointer)defaults[i]);
    g_ptr_array_add(paths, NULL);
    gtk_source_language_manager_set_search_path(manager, (char **)paths->pdata);
    return manager;
}

static void test_detection(void)
{
    GtkSourceLanguageManager *manager = assembly_manager();
    GtkSourceLanguage *lang = gtk_source_language_manager_get_language(manager, "m68k");
    g_assert_nonnull(lang);
    g_assert_false(gtk_source_language_get_hidden(lang));
    g_assert_cmpstr(gtk_source_language_get_metadata(lang, "tarbo-foldable"), ==, "true");
    g_assert_cmpstr(gtk_source_language_get_metadata(lang, "line-comment-start"), ==, ";");
    const char *extensions[] = {"68k", "68K", "m68k", "M68K", "m68K", "M68k",
                                "68000", "68020", "68030", "68040"};
    for (guint i = 0; i < G_N_ELEMENTS(extensions); ++i) {
        g_autofree char *filename = g_strdup_printf("test.%s", extensions[i]);
        g_assert_true(gtk_source_language_manager_guess_language(manager, filename, NULL) == lang);
    }
    const char *shared[] = {"test.asm", "test.s", "test.ASM", "test.S"};
    for (guint i = 0; i < G_N_ELEMENTS(shared); ++i)
        g_assert_true(gtk_source_language_manager_guess_language(manager, shared[i], NULL) != lang);
    g_object_unref(manager);
}

typedef struct {
    const char *token, *class_name;
    gboolean expected;
} Check;

static void check_highlighting(const char *id, const char *text,
                               const Check *checks, guint count)
{
    GtkSourceLanguageManager *manager = assembly_manager();
    GtkSourceLanguage *language = gtk_source_language_manager_get_language(manager, id);
    g_assert_nonnull(language);
    GtkSourceBuffer *buffer = gtk_source_buffer_new_with_language(language);
    gtk_text_buffer_set_text(GTK_TEXT_BUFFER(buffer), text, -1);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(buffer), &start, &end);
    gtk_source_buffer_ensure_highlight(buffer, &start, &end);
    for (guint i = 0; i < count; ++i) {
        const char *match = strstr(text, checks[i].token);
        g_assert_nonnull(match);
        GtkTextIter iter;
        gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(buffer), &iter, (int)(match - text));
        gboolean actual = gtk_source_buffer_iter_has_context_class(buffer, &iter, checks[i].class_name);
        if (actual != checks[i].expected)
            g_test_message("%s: token '%s', class '%s'", id, checks[i].token, checks[i].class_name);
        g_assert_cmpint(actual, ==, checks[i].expected);
    }
    g_object_unref(buffer);
    g_object_unref(manager);
}

static void test_syntax(void)
{
    const char *text =
        "* 68000 sample\n"
        "        cpu 68000\n"
        "entry:  MOVE.L #$1234,D0\n"
        "        movea.l #table,a0\n"
        "        MOVEM.L D0-D7/A0-A6,-(SP)\n"
        ".loop:  ADDQ.W #1,D0\n"
        "        dbra d0,.loop\n"
        "        BNE.S entry\n"
        "count   EQU %1010\n"
        "        DC.W @17,0xFF,0b101\n"
        "        dc.b \"MACRO ; not a comment\",'AB'\n"
        "        BKPT #0\n"
        "        MOVEC VBR,D2\n"
        "        MOVES.W D1,(A0)\n"
        "        CAS2.L D0:D1,D2:D3,(A0):(A1)\n"
        "        BFEXTU (A0){D1:8},D2\n"
        "        CMP2.W (A0),D3\n"
        "        MOVE.L ([8,A0,D0.L*4],16),D1\n"
        "        TRAPNE\n"
        "        PMOVE TC,(A0)\n"
        "        PTESTW #0,(A0),#7\n"
        "        PFLUSH #0,#7\n"
        "        MOVE16 (A0)+,(A1)+\n"
        "        CPUSHA BC\n"
        "        PFLUSHAN\n"
        "        FMOVE.X FP0,FP1\n"
        "        FSQRT.X FP0\n"
        "        FDBNE D0,.loop\n"
        "        FTRAPOGT\n"
        "        FADD.S #1.5e2,FP2\n"
        "        MOVE.L %d0,%a1\n"
        "demo MACRO\n"
        "        MOVE.L \\1,D0\n"
        "        IFEQ count\n"
        "        REPT 2\n"
        "        NOP\n"
        "        ENDR\n"
        "        ELSE\n"
        "        DC.B \"ENDM fake\"\n"
        "        ENDC\n"
        "        ENDM\n"
        "        .macro gasdemo\n"
        "        .rept 3\n"
        "        NOP\n"
        "        .endr\n"
        "        .endm\n"
        "        ; IFEQ fake\n"
        "        // ENDM ignored\n"
        "/* REPT fake\n"
        "   ENDR fake */\n"
        "        MOVE.L #ENDC,D0\n"
        "        MOVE.L #2*3,D1\n"
        "        BRA 1f\n"
        "1:      RTS\n"
        "        move.later\n";
    static const Check checks[] = {
        {"MOVE.L #$", "asm-instruction", TRUE},
        {"movea.l", "asm-instruction", TRUE},
        {"MOVEM.L", "asm-instruction", TRUE},
        {"ADDQ.W", "asm-instruction", TRUE},
        {"dbra", "asm-instruction", TRUE},
        {"BNE.S", "asm-instruction", TRUE},
        {"BKPT", "asm-instruction", TRUE},
        {"MOVEC", "asm-instruction", TRUE},
        {"MOVES.W", "asm-instruction", TRUE},
        {"CAS2.L", "asm-instruction", TRUE},
        {"BFEXTU", "asm-instruction", TRUE},
        {"CMP2.W", "asm-instruction", TRUE},
        {"TRAPNE", "asm-instruction", TRUE},
        {"PMOVE", "asm-instruction", TRUE},
        {"PTESTW", "asm-instruction", TRUE},
        {"PFLUSH #", "asm-instruction", TRUE},
        {"MOVE16", "asm-instruction", TRUE},
        {"CPUSHA", "asm-instruction", TRUE},
        {"PFLUSHAN", "asm-instruction", TRUE},
        {"FMOVE.X", "asm-instruction", TRUE},
        {"FSQRT.X", "asm-instruction", TRUE},
        {"FDBNE", "asm-instruction", TRUE},
        {"FTRAPOGT", "asm-instruction", TRUE},
        {"FADD.S", "asm-instruction", TRUE},
        {"RTS", "asm-instruction", TRUE},
        {"D0-D7", "asm-register", TRUE},
        {"A0-A6", "asm-register", TRUE},
        {"SP)", "asm-register", TRUE},
        {"VBR", "asm-register", TRUE},
        {"TC,", "asm-register", TRUE},
        {"D0.L*", "asm-register", TRUE},
        {"FP0", "asm-register", TRUE},
        {"FP2", "asm-register", TRUE},
        {"%d0", "asm-register", TRUE},
        {"%a1", "asm-register", TRUE},
        {"$1234", "asm-number", TRUE},
        {"%1010", "asm-number", TRUE},
        {"@17", "asm-number", TRUE},
        {"0xFF", "asm-number", TRUE},
        {"0b101", "asm-number", TRUE},
        {"1.5e2", "asm-number", TRUE},
        {"entry:", "asm-label", TRUE},
        {".loop:", "asm-label", TRUE},
        {"count   EQU", "asm-label", TRUE},
        {"demo MACRO", "asm-label", TRUE},
        {"1f", "asm-label", TRUE},
        {"1:      RTS", "asm-label", TRUE},
        {"cpu", "asm-directive", TRUE},
        {"EQU", "asm-directive", TRUE},
        {"MACRO\n", "asm-directive", TRUE},
        {".macro gasdemo", "asm-directive", TRUE},
        {"DC.W", "asm-data", TRUE},
        {"dc.b", "asm-data", TRUE},
        {"DC.B \"ENDM", "asm-data", TRUE},
        {"\\1", "asm-parameter", TRUE},
        {"* 68000", "comment", TRUE},
        {"; IFEQ fake", "comment", TRUE},
        {"// ENDM ignored", "comment", TRUE},
        {"REPT fake", "comment", TRUE},
        {"ENDR fake", "comment", TRUE},
        {"MACRO ;", "string", TRUE},
        {"AB'", "string", TRUE},
        {"ENDM fake", "string", TRUE},
        {"MACRO\n", "tarbo-fold-start", TRUE},
        {"IFEQ count", "tarbo-fold-start", TRUE},
        {"REPT 2", "tarbo-fold-start", TRUE},
        {".macro gasdemo", "tarbo-fold-start", TRUE},
        {".rept 3", "tarbo-fold-start", TRUE},
        {"/* REPT", "tarbo-fold-start", TRUE},
        {"ELSE", "tarbo-fold-middle", TRUE},
        {"ENDR\n", "tarbo-fold-end", TRUE},
        {"ENDC\n", "tarbo-fold-end", TRUE},
        {"ENDM\n", "tarbo-fold-end", TRUE},
        {".endr", "tarbo-fold-end", TRUE},
        {".endm", "tarbo-fold-end", TRUE},
        {"*/", "tarbo-fold-end", TRUE},
        {"IFEQ fake", "tarbo-fold-start", FALSE},
        {"REPT fake", "tarbo-fold-start", FALSE},
        {"MACRO ;", "tarbo-fold-start", FALSE},
        {"ENDM fake", "tarbo-fold-end", FALSE},
        {"ENDM ignored", "tarbo-fold-end", FALSE},
        {"ENDR fake", "tarbo-fold-end", FALSE},
        {"ENDC,D0", "tarbo-fold-end", FALSE},
        {"*3,D1", "comment", FALSE},
        {"#$1234", "comment", FALSE},
        {"move.later", "asm-instruction", FALSE},
    };
    check_highlighting("m68k", text, checks, G_N_ELEMENTS(checks));
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    /* GtkTextTag's boxed types must be registered even on headless runners. */
    gtk_init_check(NULL, NULL);
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    g_type_ensure(GDK_TYPE_COLOR);
    G_GNUC_END_IGNORE_DEPRECATIONS
    g_type_ensure(GDK_TYPE_RGBA);
    g_type_ensure(PANGO_TYPE_FONT_DESCRIPTION);
    g_test_add_func("/m68k/detection", test_detection);
    g_test_add_func("/m68k/syntax", test_syntax);
    return g_test_run();
}
