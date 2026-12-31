/* Exercise the bundled Z80 assembler language with the real GtkSourceView lexer. */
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
    GtkSourceLanguage *lang = gtk_source_language_manager_get_language(manager, "z80");
    g_assert_nonnull(lang);
    g_assert_false(gtk_source_language_get_hidden(lang));
    g_assert_cmpstr(gtk_source_language_get_metadata(lang, "tarbo-foldable"), ==, "true");
    g_assert_cmpstr(gtk_source_language_get_metadata(lang, "line-comment-start"), ==, ";");
    const char *extensions[] = {"z80", "Z80"};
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
        " ; Z80 example\n"
        "        ORG $8000\n"
        "start:  LD SP,0FFFFh\n"
        "        ld a,%10100101\n"
        "        LD BC,0xABCD\n"
        "        LD DE,#1234\n"
        "        LD HL,&H5678\n"
        "        LD IX,1000\n"
        "        LD IY,0b1010\n"
        "        LD A,(IX+5)\n"
        "        LD (IY-2),A\n"
        "        EX AF,AF' ; shadow accumulator\n"
        "        EXX\n"
        "        LD A,I\n"
        "        LD R,A\n"
        "        LD IXH,IYL\n"
        "        SLL (IX+3)\n"
        "        BIT 7,(HL)\n"
        "        SET 2,A\n"
        "        RES 1,(IY+2)\n"
        "        IN A,(C)\n"
        "        OUT (C),D\n"
        "        CPI\n"
        "        CPIR\n"
        "        LDDR\n"
        "        OTIR\n"
        "        SBC HL,DE\n"
        "        RRD\n"
        "        RLC B\n"
        "        IM 2\n"
        "        EI\n"
        "        NOP\n"
        "        HALT\n"
        ".loop:  DJNZ .loop\n"
        "        JP NZ,start\n"
        "        JR C,.loop\n"
        "        CALL PE,sub\n"
        "        RET NC\n"
        "sub:    RETI\n"
        "count   EQU 20d\n"
        "value   SET 12\n"
        "        .db 1010b,77q,0o17\n"
        "        DEFW 12h\n"
        "        DEFM \"ENDM fake ; text\",'abc'\n"
        "        DEFS 5\n"
        "        DEFB 1b,10b\n"
        "        DEFB $-start\n"
        "        INCLUDE \"file.asm\"\n"
        "        INCBIN \"file.bin\"\n"
        "        MODULE example\n"
        "demo MACRO\n"
        "        IFDEF FEATURE\n"
        "        DUP 3\n"
        "        LD A,\\1\n"
        "        EDUP\n"
        "        ELSE\n"
        "        DB \"ENDIF ignored\"\n"
        "        ENDIF\n"
        "        ENDM\n"
        "        ENDMODULE\n"
        "        STRUCT pair\n"
        "        DB 1\n"
        "        ENDS\n"
        "        PHASE $9000\n"
        "        NOP\n"
        "        DEPHASE\n"
        "        .macro gasdemo\n"
        "        .rept 3\n"
        "        NOP\n"
        "        .endr\n"
        "        .endm\n"
        "        #if 1\n"
        "        CP 0\n"
        "        #endif\n"
        "        ; IFDEF fake\n"
        "        // ENDM ignored\n"
        "/* DUP fake\n"
        "   definition\n"
        "   EDUP fake */\n"
        "        LD A,ENDM\n"
        "        LD A,opcode_foo\n"
        "        LDlabel EQU 10\n";
    static const Check checks[] = {
        {"LD SP", "asm-instruction", TRUE},
        {"ld a,", "asm-instruction", TRUE},
        {"EX AF", "asm-instruction", TRUE},
        {"EXX", "asm-instruction", TRUE},
        {"SLL", "asm-instruction", TRUE},
        {"BIT", "asm-instruction", TRUE},
        {"SET 2", "asm-instruction", TRUE},
        {"RES", "asm-instruction", TRUE},
        {"IN A", "asm-instruction", TRUE},
        {"OUT", "asm-instruction", TRUE},
        {"CPI\n", "asm-instruction", TRUE},
        {"CPIR", "asm-instruction", TRUE},
        {"LDDR", "asm-instruction", TRUE},
        {"OTIR", "asm-instruction", TRUE},
        {"SBC HL", "asm-instruction", TRUE},
        {"RRD", "asm-instruction", TRUE},
        {"RLC B", "asm-instruction", TRUE},
        {"IM 2", "asm-instruction", TRUE},
        {"EI\n", "asm-instruction", TRUE},
        {"NOP", "asm-instruction", TRUE},
        {"HALT", "asm-instruction", TRUE},
        {"DJNZ", "asm-instruction", TRUE},
        {"JP NZ", "asm-instruction", TRUE},
        {"JR C", "asm-instruction", TRUE},
        {"CALL PE", "asm-instruction", TRUE},
        {"RET NC", "asm-instruction", TRUE},
        {"RETI", "asm-instruction", TRUE},
        {"SP,", "asm-register", TRUE},
        {"BC,", "asm-register", TRUE},
        {"DE,", "asm-register", TRUE},
        {"HL,", "asm-register", TRUE},
        {"IX,", "asm-register", TRUE},
        {"IY,", "asm-register", TRUE},
        {"IX+5", "asm-register", TRUE},
        {"IY-2", "asm-register", TRUE},
        {"AF'", "asm-register", TRUE},
        {"' ; shadow", "asm-register", TRUE},
        {"I\n", "asm-register", TRUE},
        {"R,A", "asm-register", TRUE},
        {"IXH", "asm-register", TRUE},
        {"IYL", "asm-register", TRUE},
        {"C)", "asm-register", TRUE},
        {"NZ,start", "asm-condition", TRUE},
        {"C,.loop", "asm-condition", TRUE},
        {"PE,sub", "asm-condition", TRUE},
        {"NC\n", "asm-condition", TRUE},
        {"C)", "asm-condition", FALSE},
        {"start:", "asm-label", TRUE},
        {".loop:", "asm-label", TRUE},
        {"sub:", "asm-label", TRUE},
        {"count   EQU", "asm-label", TRUE},
        {"value   SET", "asm-label", TRUE},
        {"demo MACRO", "asm-label", TRUE},
        {"LDlabel", "asm-label", TRUE},
        {"$8000", "asm-number", TRUE},
        {"0FFFFh", "asm-number", TRUE},
        {"%10100101", "asm-number", TRUE},
        {"0xABCD", "asm-number", TRUE},
        {"#1234", "asm-number", TRUE},
        {"&H5678", "asm-number", TRUE},
        {"0b1010", "asm-number", TRUE},
        {"20d", "asm-number", TRUE},
        {"1010b", "asm-number", TRUE},
        {"77q", "asm-number", TRUE},
        {"0o17", "asm-number", TRUE},
        {"12h", "asm-number", TRUE},
        {"1b,10b", "asm-number", TRUE},
        {"10b\n", "asm-number", TRUE},
        {"ORG", "asm-directive", TRUE},
        {"EQU", "asm-directive", TRUE},
        {"SET 12", "asm-directive", TRUE},
        {"INCLUDE", "asm-directive", TRUE},
        {"INCBIN", "asm-directive", TRUE},
        {"MACRO\n", "asm-directive", TRUE},
        {"#if 1", "asm-directive", TRUE},
        {".db", "asm-data", TRUE},
        {"DEFW", "asm-data", TRUE},
        {"DEFM", "asm-data", TRUE},
        {"DEFS", "asm-data", TRUE},
        {"DEFB", "asm-data", TRUE},
        {"$-start", "asm-constant", TRUE},
        {"\\1", "asm-parameter", TRUE},
        {"ENDM fake", "string", TRUE},
        {"abc", "string", TRUE},
        {"ENDIF ignored", "string", TRUE},
        {"file.asm", "string", TRUE},
        {"AF'", "string", FALSE},
        {"' ; shadow", "string", FALSE},
        {"; Z80", "comment", TRUE},
        {"; shadow", "comment", TRUE},
        {"; IFDEF fake", "comment", TRUE},
        {"// ENDM ignored", "comment", TRUE},
        {"DUP fake", "comment", TRUE},
        {"EDUP fake", "comment", TRUE},
        {"MODULE example", "tarbo-fold-start", TRUE},
        {"MACRO\n", "tarbo-fold-start", TRUE},
        {"IFDEF FEATURE", "tarbo-fold-start", TRUE},
        {"DUP 3", "tarbo-fold-start", TRUE},
        {"STRUCT pair", "tarbo-fold-start", TRUE},
        {"PHASE $9000", "tarbo-fold-start", TRUE},
        {".macro gasdemo", "tarbo-fold-start", TRUE},
        {".rept 3", "tarbo-fold-start", TRUE},
        {"#if 1", "tarbo-fold-start", TRUE},
        {"/* DUP", "tarbo-fold-start", TRUE},
        {"ELSE", "tarbo-fold-middle", TRUE},
        {"EDUP\n", "tarbo-fold-end", TRUE},
        {"ENDIF\n", "tarbo-fold-end", TRUE},
        {"ENDM\n", "tarbo-fold-end", TRUE},
        {"ENDMODULE\n", "tarbo-fold-end", TRUE},
        {"ENDS\n", "tarbo-fold-end", TRUE},
        {"DEPHASE\n", "tarbo-fold-end", TRUE},
        {".endr", "tarbo-fold-end", TRUE},
        {".endm", "tarbo-fold-end", TRUE},
        {"#endif", "tarbo-fold-end", TRUE},
        {"*/", "tarbo-fold-end", TRUE},
        {"IFDEF fake", "tarbo-fold-start", FALSE},
        {"DUP fake", "tarbo-fold-start", FALSE},
        {"ENDM fake", "tarbo-fold-end", FALSE},
        {"ENDM ignored", "tarbo-fold-end", FALSE},
        {"EDUP fake", "tarbo-fold-end", FALSE},
        {"ENDM\n        LD A,opcode_foo", "tarbo-fold-end", FALSE},
        {"LDlabel", "asm-instruction", FALSE},
        {"opcode_foo", "asm-instruction", FALSE},
    };
    check_highlighting("z80", text, checks, G_N_ELEMENTS(checks));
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
    g_test_add_func("/z80/detection", test_detection);
    g_test_add_func("/z80/syntax", test_syntax);
    return g_test_run();
}
