/* Exercise the bundled Turbo Pascal language with the real GtkSourceView lexer. */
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
    GtkSourceLanguage *lang = gtk_source_language_manager_get_language(manager, "turbo-pascal");
    g_assert_nonnull(lang);
    g_assert_false(gtk_source_language_get_hidden(lang));
    g_assert_cmpstr(gtk_source_language_get_metadata(lang, "tarbo-foldable"), ==, "true");
    g_assert_cmpstr(gtk_source_language_get_metadata(lang, "block-comment-start"), ==, "{");
    const char *extensions[] = {"tpas", "TPAS"};
    for (guint i = 0; i < G_N_ELEMENTS(extensions); ++i) {
        g_autofree char *filename = g_strdup_printf("test.%s", extensions[i]);
        g_assert_true(gtk_source_language_manager_guess_language(manager, filename, NULL) == lang);
    }
    const char *shared[] = {"test.pas", "test.PAS", "test.p"};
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
        "program Demo;\n"
        "uses Crt, Dos;\n"
        "{$R+}\n"
        "{$IFDEF DEBUG}\n"
        "const N = $FF;\n"
        "{$ELSE}\n"
        "const N = 16;\n"
        "{$ENDIF}\n"
        "type\n"
        "  TRec = record\n"
        "    Size: Word;\n"
        "    case Flag: Boolean of\n"
        "      True: (A: Integer);\n"
        "      False: (B: Real);\n"
        "  end;\n"
        "  TObj = object\n"
        "    procedure Show; virtual;\n"
        "  end;\n"
        "var R: TRec;\n"
        "    Arr: array[1..10] of Byte;\n"
        "    S: String[80];\n"
        "    X: Extended;\n"
        "procedure TObj.Show;\n"
        "begin\n"
        "  WriteLn('It''s BEGIN; END;');\n"
        "end;\n"
        "procedure AsmDemo; assembler;\n"
        "asm\n"
        "    MOV AX,0FFh\n"
        "    ADD AX,1\n"
        "    PUSH AX\n"
        "    POP BX\n"
        "    { END fake }\n"
        "end;\n"
        "(* begin ignored\n"
        "   repeat ignored\n"
        "   end ignored *)\n"
        "begin\n"
        "  S := 'Hello'#13#$0A;\n"
        "  X := 1.25e-3;\n"
        "  repeat\n"
        "    Inc(R.Size);\n"
        "    case R.Size of\n"
        "      1: WriteLn('one');\n"
        "      2: WriteLn('two');\n"
        "    end;\n"
        "  until R.Size >= N;\n"
        "  if R.Size <> 0 then\n"
        "    WriteLn(Length(S));\n"
        "  (*$IFOPT R+*)\n"
        "  WriteLn('range');\n"
        "  (*$ELSE*)\n"
        "  WriteLn('no range');\n"
        "  (*$ENDIF*)\n"
        "end.\n";
    static const Check checks[] = {
        {"program", "pascal-keyword", TRUE},
        {"uses", "pascal-keyword", TRUE},
        {"const N", "pascal-keyword", TRUE},
        {"type\n", "pascal-keyword", TRUE},
        {"record", "pascal-keyword", TRUE},
        {"case Flag", "pascal-keyword", TRUE},
        {"object", "pascal-keyword", TRUE},
        {"procedure", "pascal-keyword", TRUE},
        {"var R", "pascal-keyword", TRUE},
        {"array", "pascal-keyword", TRUE},
        {"begin\n", "pascal-keyword", TRUE},
        {"asm\n", "pascal-keyword", TRUE},
        {"repeat\n", "pascal-keyword", TRUE},
        {"case R.Size", "pascal-keyword", TRUE},
        {"until R.Size", "pascal-keyword", TRUE},
        {"if R.Size", "pascal-keyword", TRUE},
        {"end.", "pascal-keyword", TRUE},
        {"Word", "pascal-type", TRUE},
        {"Boolean", "pascal-type", TRUE},
        {"Integer", "pascal-type", TRUE},
        {"Real", "pascal-type", TRUE},
        {"Byte", "pascal-type", TRUE},
        {"String[", "pascal-type", TRUE},
        {"Extended", "pascal-type", TRUE},
        {"True:", "pascal-constant", TRUE},
        {"False:", "pascal-constant", TRUE},
        {"$FF", "pascal-number", TRUE},
        {"1..10", "pascal-number", TRUE},
        {"10]", "pascal-number", TRUE},
        {"0FFh", "pascal-number", TRUE},
        {"1.25e-3", "pascal-number", TRUE},
        {"..10", "pascal-operator", TRUE},
        {":=", "pascal-operator", TRUE},
        {">=", "pascal-operator", TRUE},
        {"<>", "pascal-operator", TRUE},
        {"WriteLn", "pascal-builtin", TRUE},
        {"Inc(", "pascal-builtin", TRUE},
        {"Length", "pascal-builtin", TRUE},
        {"{$R+}", "pascal-directive", TRUE},
        {"{$IFDEF", "pascal-directive", TRUE},
        {"{$ELSE", "pascal-directive", TRUE},
        {"{$ENDIF", "pascal-directive", TRUE},
        {"virtual", "pascal-directive", TRUE},
        {"assembler", "pascal-directive", TRUE},
        {"(*$IFOPT", "pascal-directive", TRUE},
        {"It''s BEGIN", "string", TRUE},
        {"''s BEGIN", "string", TRUE},
        {"END;'", "string", TRUE},
        {"'Hello'", "string", TRUE},
        {"#13", "string", TRUE},
        {"#$0A", "string", TRUE},
        {"END fake", "comment", TRUE},
        {"begin ignored", "comment", TRUE},
        {"repeat ignored", "comment", TRUE},
        {"end ignored", "comment", TRUE},
        {"MOV AX", "asm-instruction", TRUE},
        {"ADD AX", "asm-instruction", TRUE},
        {"PUSH", "asm-instruction", TRUE},
        {"POP", "asm-instruction", TRUE},
        {"AX,", "asm-register", TRUE},
        {"BX\n", "asm-register", TRUE},
        {"{$IFDEF", "tarbo-fold-start", TRUE},
        {"record", "tarbo-fold-start", TRUE},
        {"object", "tarbo-fold-start", TRUE},
        {"begin\n", "tarbo-fold-start", TRUE},
        {"asm\n", "tarbo-fold-start", TRUE},
        {"(* begin", "tarbo-fold-start", TRUE},
        {"repeat\n", "tarbo-fold-start", TRUE},
        {"case R.Size", "tarbo-fold-start", TRUE},
        {"(*$IFOPT", "tarbo-fold-start", TRUE},
        {"{$ELSE", "tarbo-fold-middle", TRUE},
        {"(*$ELSE", "tarbo-fold-middle", TRUE},
        {"{$ENDIF", "tarbo-fold-end", TRUE},
        {"end;\n  TObj", "tarbo-fold-end", TRUE},
        {"end;\nvar", "tarbo-fold-end", TRUE},
        {"until R.Size", "tarbo-fold-end", TRUE},
        {"*)\nbegin", "tarbo-fold-end", TRUE},
        {"(*$ENDIF", "tarbo-fold-end", TRUE},
        {"end.", "tarbo-fold-end", TRUE},
        {"case Flag", "tarbo-fold-start", FALSE},
        {"BEGIN; END", "tarbo-fold-start", FALSE},
        {"begin ignored", "tarbo-fold-start", FALSE},
        {"repeat ignored", "tarbo-fold-start", FALSE},
        {"END fake", "tarbo-fold-end", FALSE},
        {"end ignored", "tarbo-fold-end", FALSE},
        {"END;'", "tarbo-fold-end", FALSE},
        {"{$IFDEF", "comment", FALSE},
        {"(*$IFOPT", "comment", FALSE},
    };
    check_highlighting("turbo-pascal", text, checks, G_N_ELEMENTS(checks));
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
    g_test_add_func("/turbo-pascal/detection", test_detection);
    g_test_add_func("/turbo-pascal/syntax", test_syntax);
    return g_test_run();
}
