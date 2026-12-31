/* Exercise the bundled CUPL language with the real GtkSourceView lexer. */
#include <gtksourceview/gtksource.h>
#include <string.h>

static GtkSourceLanguageManager *cupl_manager(void)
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
    GtkSourceLanguageManager *manager = cupl_manager();
    GtkSourceLanguage *cupl = gtk_source_language_manager_get_language(manager, "cupl");
    g_assert_nonnull(cupl);
    g_assert_cmpstr(gtk_source_language_get_name(cupl), ==, "CUPL");
    g_assert_false(gtk_source_language_get_hidden(cupl));
    const char *extensions[] = {"pld", "plD", "pLd", "pLD", "Pld", "PlD", "PLd", "PLD"};
    for (guint i = 0; i < G_N_ELEMENTS(extensions); ++i) {
        g_autofree char *filename = g_strdup_printf("design.%s", extensions[i]);
        g_assert_true(gtk_source_language_manager_guess_language(manager, filename, NULL) == cupl);
    }
    g_assert_cmpstr(gtk_source_language_get_metadata(cupl, "block-comment-start"), ==, "/*");
    g_assert_cmpstr(gtk_source_language_get_metadata(cupl, "block-comment-end"), ==, "*/");
    g_assert_null(gtk_source_language_get_metadata(cupl, "line-comment-start"));
    GtkSourceLanguage *c = gtk_source_language_manager_guess_language(manager, "code.c", NULL);
    g_assert_nonnull(c);
    g_assert_cmpstr(gtk_source_language_get_id(c), ==, "c");
    g_object_unref(manager);
}

static void test_highlighting(void)
{
    GtkSourceLanguageManager *manager = cupl_manager();
    GtkSourceLanguage *cupl = gtk_source_language_manager_get_language(manager, "cupl");
    g_assert_nonnull(cupl);
    GtkSourceBuffer *buffer = gtk_source_buffer_new_with_language(cupl);
    const char *text =
        "Name Board;\n"
        "Device g22v10;\n"
        "Pin 2 = input;\n"
        "PINNODE 23 = internal;\n"
        "$DEFINE MASK 'h'7F\n"
        "FIELD select = [in3..0];\n"
        "internal.D = !input & clk # a $ b;\n"
        "TABLE select => internal {\n"
        "  'b'1X01 => 'o'7;\n"
        "}\n"
        "SEQUENCE state {\n"
        "  PRESENT s0\n"
        "    IF input NEXT s1;\n"
        "}\n"
        "PROPERTY ATMEL { preassign = keep };\n"
        "/* PIN and { braces }\n"
        "   $DEFINE ignored\n"
        "*/\n"
        "label = \"PIN\";\n"
        "n = 'd'42;\n"
        "PIN_count = 1;\n"
        "teletext2.d = teletext2 $ (teletext0 # teletext1); // carry2 = teletext0 OR teletext1\n"
        "// PIN entirely commented out\n"
        "PIN 9 = next_line;\n"
        "quot = \"// inside string\";\n"
        "quotient = 4/2;\n"
        "Date 01/02/26;\n"
        "REGISTER_SELECT [q] = 1;\n"
        "n = LOG(10) + LOG2(32) + log8(64) + Log16 (256);\n"
        "LOG2_signal = A & B;\n"
        "match = bus:[C..F];\n"
        "single = bus:FF;\n"
        "range = 'h'[AB..EF];\n"
        "TABLE AC =>\n"
        "  BC {\n"
        "  A => DE;\n"
        "  $REPEAT E = [3..15]\n"
        "    {E*E} => FA;\n"
        "  $REPEND\n"
        "} BF = CF;\n"
        "$IFDEF FEATURE\n"
        "  $MACRO example\n"
        "    q = 1;\n"
        "  $MEND\n"
        "  // $ENDIF fake\n"
        "  /*\n"
        "  $REPEND fake\n"
        "  */\n"
        "  q = \"$ELSE fake\";\n"
        "$ELSE\n"
        "  q = 0;\n"
        "$ENDIF\n"
        "$ifndef OTHER\n"
        "  q = 2;\n"
        "$endif\n";
    gtk_text_buffer_set_text(GTK_TEXT_BUFFER(buffer), text, -1);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(buffer), &start, &end);
    gtk_source_buffer_ensure_highlight(buffer, &start, &end);
    static const struct { const char *token, *class_name; gboolean expected; } checks[] = {
        {"Name", "cupl-header", TRUE},
        {"Device", "cupl-header", TRUE},
        {"Pin 2", "cupl-declaration", TRUE},
        {"PINNODE", "cupl-declaration", TRUE},
        {"$DEFINE", "cupl-directive", TRUE},
        {"'h'7F", "cupl-number", TRUE},
        {"FIELD", "cupl-declaration", TRUE},
        {".D", "cupl-extension", TRUE},
        {"!input", "cupl-operator", TRUE},
        {"$ b", "cupl-operator", TRUE},
        {"TABLE", "cupl-keyword", TRUE},
        {"'b'1X01", "cupl-number", TRUE},
        {"'o'7", "cupl-number", TRUE},
        {"SEQUENCE", "cupl-keyword", TRUE},
        {"PRESENT", "cupl-keyword", TRUE},
        {"NEXT", "cupl-keyword", TRUE},
        {"PROPERTY", "cupl-declaration", TRUE},
        {"PIN and", "comment", TRUE},
        {"$DEFINE ignored", "comment", TRUE},
        {"$DEFINE ignored", "cupl-directive", FALSE},
        {"PIN and", "cupl-declaration", FALSE},
        {"\"PIN\"", "string", TRUE},
        {"'d'42", "cupl-number", TRUE},
        {"PIN_count", "cupl-declaration", FALSE},
        {"// carry2", "comment", TRUE},
        {"carry2", "comment", TRUE},
        {"carry2", "no-spell-check", FALSE},
        {"OR teletext1", "comment", TRUE},
        {"// PIN entirely", "comment", TRUE},
        {"PIN entirely", "cupl-declaration", FALSE},
        {"PIN 9", "comment", FALSE},
        {"PIN 9", "cupl-declaration", TRUE},
        {"// inside string", "string", TRUE},
        {"// inside string", "comment", FALSE},
        {"/2", "cupl-operator", TRUE},
        {"/2", "comment", FALSE},
        {"Board", "cupl-header-value", TRUE},
        {"g22v10", "cupl-device", TRUE},
        {"01/02", "cupl-header-value", TRUE},
        {"01/02", "cupl-number", FALSE},
        {"REGISTER_SELECT", "cupl-declaration", TRUE},
        {"LOG(10)", "cupl-function", TRUE},
        {"LOG2(32)", "cupl-function", TRUE},
        {"log8(64)", "cupl-function", TRUE},
        {"Log16 (256)", "cupl-function", TRUE},
        {"LOG2_signal", "cupl-function", FALSE},
        {"A & B", "cupl-number", FALSE},
        {"B;\nmatch", "cupl-number", FALSE},
        {":[C", "cupl-operator", TRUE},
        {"C..F", "cupl-number", TRUE},
        {"F]", "cupl-number", TRUE},
        {"FF;", "cupl-number", TRUE},
        {"AB..EF", "cupl-number", TRUE},
        {"EF]", "cupl-number", TRUE},
        {"AC =>", "cupl-number", FALSE},
        {">\n  BC", "cupl-operator", TRUE},
        {"BC {", "cupl-number", FALSE},
        {"A => DE", "cupl-number", TRUE},
        {"DE;", "cupl-number", TRUE},
        {"E = [3", "cupl-number", FALSE},
        {"E*E", "cupl-number", FALSE},
        {"FA;", "cupl-number", TRUE},
        {"BF = CF", "cupl-number", FALSE},
        {"CF;", "cupl-number", FALSE},
        {"$REPEAT E", "tarbo-fold-start", TRUE},
        {"$REPEAT E", "tarbo-fold-rule-cupl-repeat", TRUE},
        {"$REPEND\n", "tarbo-fold-end", TRUE},
        {"$REPEND\n", "tarbo-fold-rule-cupl-repeat", TRUE},
        {"E = [3", "tarbo-fold-start", FALSE},
        {"$IFDEF", "tarbo-fold-start", TRUE},
        {"$IFDEF", "tarbo-fold-rule-cupl-if", TRUE},
        {"$MACRO", "tarbo-fold-start", TRUE},
        {"$MACRO", "tarbo-fold-rule-cupl-macro", TRUE},
        {"$MEND", "tarbo-fold-end", TRUE},
        {"$MEND", "tarbo-fold-rule-cupl-macro", TRUE},
        {"$ENDIF fake", "tarbo-fold-end", FALSE},
        {"$REPEND fake", "tarbo-fold-end", FALSE},
        {"$ELSE fake", "tarbo-fold-middle", FALSE},
        {"$ELSE\n", "tarbo-fold-middle", TRUE},
        {"$ELSE\n", "tarbo-fold-rule-cupl-if", TRUE},
        {"$ENDIF\n", "tarbo-fold-end", TRUE},
        {"$ENDIF\n", "tarbo-fold-rule-cupl-if", TRUE},
        {"$ifndef", "tarbo-fold-start", TRUE},
        {"$ifndef", "tarbo-fold-rule-cupl-if", TRUE},
        {"$endif", "tarbo-fold-end", TRUE}
    };
    for (guint i = 0; i < G_N_ELEMENTS(checks); ++i) {
        const char *match = strstr(text, checks[i].token);
        g_assert_nonnull(match);
        GtkTextIter iter;
        gtk_text_buffer_get_iter_at_offset(GTK_TEXT_BUFFER(buffer), &iter, (int)(match - text));
        g_assert_cmpint(gtk_source_buffer_iter_has_context_class(buffer, &iter, checks[i].class_name),
                        ==, checks[i].expected);
    }
    g_object_unref(buffer);
    g_object_unref(manager);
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
    g_test_add_func("/cupl/detection", test_detection);
    g_test_add_func("/cupl/highlighting", test_highlighting);
    return g_test_run();
}
