/* Exercise the bundled 65xx assembler languages with the real GtkSourceView lexer. */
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
    GtkSourceLanguage *shared = gtk_source_language_manager_get_language(manager, "asm65-common");
    g_assert_nonnull(shared);
    g_assert_true(gtk_source_language_get_hidden(shared));
    const char *ids[] = {"ca65", "beebasm", "asm6502caed", "asm65c02caed", "asm65816caed"};
    const char *extensions[] = {"ca65", "beebasm", "6502caed", "65c02caed", "65816caed"};
    const char *names[] = {"6502 Assembly (ca65)", "6502 Assembly (BeebAsm)",
                           "6502 Assembly (6502caEd)", "65C02 Assembly (6502caEd)",
                           "65816 Assembly (6502caEd)"};
    for (guint i = 0; i < G_N_ELEMENTS(ids); ++i) {
        GtkSourceLanguage *lang = gtk_source_language_manager_get_language(manager, ids[i]);
        g_assert_nonnull(lang);
        g_assert_false(gtk_source_language_get_hidden(lang));
        g_assert_cmpstr(gtk_source_language_get_name(lang), ==, names[i]);
        g_assert_cmpstr(gtk_source_language_get_metadata(lang, "line-comment-start"), ==, ";");
        g_assert_cmpstr(gtk_source_language_get_metadata(lang, "tarbo-foldable"), ==, "true");
        g_autofree char *lower = g_strdup_printf("test.%s", extensions[i]);
        g_autofree char *upper = g_ascii_strup(lower, -1);
        g_assert_true(gtk_source_language_manager_guess_language(manager, lower, NULL) == lang);
        g_assert_true(gtk_source_language_manager_guess_language(manager, upper, NULL) == lang);
        const char *ambiguous[] = {"test.asm", "test.s", "test.6502", "test.ASM", "test.S"};
        for (guint j = 0; j < G_N_ELEMENTS(ambiguous); ++j)
            g_assert_true(gtk_source_language_manager_guess_language(manager, ambiguous[j], NULL) != lang);
    }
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

static void test_ca65(void)
{
    const char *text =
        " ; .macro ignored\n"
        ".setcpu \"65816\"\n"
        ".proc demo\n"
        "  LDA #$AB\n"
        "  STA $1234,X\n"
        "  @local:\n"
        "  BNE @local\n"
        "  BRA :+\n"
        "  :\n"
        "  JSL $123456\n"
        "  BBR7 $10,:-\n"
        "  ANE #$12\n"
        "  .byte %1010, 'A', \"semi; .endproc\"\n"
        "  .ifconst flag\n"
        "    .word .hibyte($2345)\n"
        "  .elseif flag2\n"
        "    .repeat 3\n"
        "      .byte 0\n"
        "    .endrep\n"
        "  .else\n"
        "    .mac special\n"
        "      .addr target\n"
        "    .endmac\n"
        "  .endif\n"
        "  /* .endproc fake\n"
        "   .if fake\n"
        "  */\n"
        ".endproc\n"
        "val := 42\n"
        "val2 .set 3\n"
        "  .segment \"CODE\"\n"
        "  LDA address\n"
        "  macro_LDA = 1\n";
    static const Check checks[] = {
        {"LDA #", "asm-instruction", TRUE},
        {"STA $", "asm-instruction", TRUE},
        {"BRA :", "asm-instruction", TRUE},
        {"JSL $", "asm-instruction", TRUE},
        {"BBR7", "asm-instruction", TRUE},
        {"ANE #", "asm-instruction", TRUE},
        {"$AB", "asm-number", TRUE},
        {"$1234", "asm-number", TRUE},
        {"%1010", "asm-number", TRUE},
        {"42", "asm-number", TRUE},
        {"X\n", "asm-register", TRUE},
        {"@local:", "asm-label", TRUE},
        {"@local\n", "asm-label", TRUE},
        {":+", "asm-label", TRUE},
        {":-", "asm-label", TRUE},
        {"val :=", "asm-label", TRUE},
        {"val2 .set", "asm-label", TRUE},
        {".setcpu", "asm-directive", TRUE},
        {".segment", "asm-directive", TRUE},
        {".byte %", "asm-data", TRUE},
        {".hibyte", "asm-function", TRUE},
        {".proc demo", "tarbo-fold-start", TRUE},
        {".proc demo", "tarbo-fold-rule-asm-proc", TRUE},
        {".endproc\nval", "tarbo-fold-end", TRUE},
        {".ifconst", "tarbo-fold-start", TRUE},
        {".elseif", "tarbo-fold-middle", TRUE},
        {".else\n", "tarbo-fold-middle", TRUE},
        {".endif", "tarbo-fold-end", TRUE},
        {".repeat 3", "tarbo-fold-start", TRUE},
        {".endrep", "tarbo-fold-end", TRUE},
        {".mac special", "tarbo-fold-start", TRUE},
        {".endmac", "tarbo-fold-end", TRUE},
        {".macro ignored", "comment", TRUE},
        {".macro ignored", "tarbo-fold-start", FALSE},
        {"semi;", "string", TRUE},
        {"semi;", "comment", FALSE},
        {".endproc fake", "comment", TRUE},
        {".endproc fake", "tarbo-fold-end", FALSE},
        {"/*", "tarbo-fold-start", TRUE},
        {"*/", "tarbo-fold-end", TRUE},
        {"macro_LDA", "asm-instruction", FALSE},
        {"address", "asm-instruction", FALSE},
        {"'A'", "string", TRUE},
    };
    check_highlighting("ca65", text, checks, G_N_ELEMENTS(checks));
}

static void test_beebasm(void)
{
    const char *text =
        "\\ IF ignored\n"
        "ORG &1900\n"
        "CPU 1\n"
        ".start\n"
        "LDA #$40:STA &FE00\n"
        "LDX #%1010\n"
        ".+not_a_label\n"
        ".^parent\n"
        ".loop\n"
        "PHX\n"
        "JSL &9000\n"
        "BBR0 &10,loop\n"
        "MACRO write_byte n\n"
        "  FOR i, 0, 3\n"
        "    IF i=2\n"
        "      EQUB LO(n)\n"
        "    ELIF i=3\n"
        "      EQUD 1_000_000\n"
        "    ELSE\n"
        "      EQUS \"FOR ; NEXT\"\n"
        "    ENDIF\n"
        "  NEXT\n"
        "ENDMACRO\n"
        "{\n"
        "  .inside\n"
        "  EQUB 1.2e-7\n"
        "}\n"
        "IF 1:LDA #0:ENDIF\n"
        "SAVE \"test\", start, P%\n"
        "; ENDMACRO fake\n"
        "EQUS 'A', STR$(3)\n"
        "choice =? &1234\n"
        "AND #&F0:EOR #&20\n"
        ".bitwise AND #&0F\n"
        "EQUB 3 AND 1, 4 EOR 2\n";
    static const Check checks[] = {
        {"ORG", "asm-directive", TRUE},
        {"CPU", "asm-directive", TRUE},
        {"LDA #$", "asm-instruction", TRUE},
        {"STA &", "asm-instruction", TRUE},
        {"PHX", "asm-instruction", TRUE},
        {"JSL", "asm-instruction", FALSE},
        {"BBR0", "asm-instruction", FALSE},
        {".start", "asm-label", TRUE},
        {".^parent", "asm-label", TRUE},
        {".loop", "asm-label", TRUE},
        {"&1900", "asm-number", TRUE},
        {"$40", "asm-number", TRUE},
        {"%1010", "asm-number", TRUE},
        {"1_000_000", "asm-number", TRUE},
        {"1.2e-7", "asm-number", TRUE},
        {"MACRO write", "tarbo-fold-start", TRUE},
        {"ENDMACRO\n", "tarbo-fold-end", TRUE},
        {"FOR i", "tarbo-fold-start", TRUE},
        {"NEXT\n", "tarbo-fold-end", TRUE},
        {"IF i=2", "tarbo-fold-start", TRUE},
        {"ELIF", "tarbo-fold-middle", TRUE},
        {"ELSE", "tarbo-fold-middle", TRUE},
        {"ENDIF\n", "tarbo-fold-end", TRUE},
        {"IF 1:", "tarbo-fold-start", TRUE},
        {"ENDIF\nSAVE", "tarbo-fold-end", TRUE},
        {"IF ignored", "comment", TRUE},
        {"IF ignored", "tarbo-fold-start", FALSE},
        {"FOR ; NEXT", "string", TRUE},
        {"FOR ; NEXT", "tarbo-fold-start", FALSE},
        {"ENDMACRO fake", "comment", TRUE},
        {"ENDMACRO fake", "tarbo-fold-end", FALSE},
        {"EQUB", "asm-data", TRUE},
        {"LO(n)", "asm-function", TRUE},
        {"STR$(", "asm-function", TRUE},
        {"P%", "asm-constant", TRUE},
        {"=?", "asm-operator", TRUE},
        {"choice", "asm-label", TRUE},
        {"'A'", "string", TRUE},
        {"AND #&F0", "asm-instruction", TRUE},
        {"EOR #&20", "asm-instruction", TRUE},
        {".bitwise", "asm-label", TRUE},
        {"AND #&0F", "asm-instruction", TRUE},
        {"AND 1", "asm-operator", TRUE},
        {"EOR 2", "asm-operator", TRUE},
    };
    check_highlighting("beebasm", text, checks, G_N_ELEMENTS(checks));
}

static void test_asm6502caed(void)
{
    const char *text =
        " ;[profile]\n"
        ";cpu = 65816\n"
        ";[rom0]\n"
        ";enabled = 1\n"
        " ;[/profile]\n"
        ".cpu 65816\n"
        ".longa on\n"
        ".longi off\n"
        ".org $C000\n"
        "START: LDA #&FF\n"
        "count = 2\n"
        "plain_label EQUW 45\n"
        ".dot_label\n"
        "@local\n"
        "BRA :++\n"
        "JSL $123456\n"
        "REP #$20\n"
        "STA 1,S\n"
        "BBR7 $30,.-\n"
        "XAA #$12\n"
        "EQUB %1001, 'A', \"x // .endif\"\n"
        ".halt $4000\n"
        ".unhalt $4000\n"
        ".alert $4001\n"
        ".unalert $4001\n"
        "#DEFINE FEATURE 1\n"
        ".ifdef FEATURE\n"
        " .macro demo\n"
        "   .repeat 2\n"
        "     LDA #.bankbyte($123456)\n"
        "   .endrepeat\n"
        " .endm\n"
        ".else\n"
        " .proc foo\n"
        "  .scope bar\n"
        "   LDA #0\n"
        "  .endscope\n"
        " .endproc\n"
        ".endif\n"
        "/* .if fake\n"
        "  .endif fake */\n"
        "// .repeat fake\n"
        "; .endm fake\n"
        ".labels\n"
        ".pragma once\n"
        "LDA #6502\n"
        " #include \"defs.asm\"\n"
        "LDA #if\n"
        " LDA #repeat\n";
    static const Check checks[] = {
        {";[profile]", "tarbo-fold-start", TRUE},
        {";[profile]", "tarbo-fold-rule-asm-profile", TRUE},
        {";[/profile]", "tarbo-fold-end", TRUE},
        {";cpu", "comment", TRUE},
        {".cpu", "asm-directive", TRUE},
        {"65816\n.longa", "asm-constant", TRUE},
        {".longa", "asm-directive", TRUE},
        {".longi", "asm-directive", TRUE},
        {".org", "asm-directive", TRUE},
        {"START:", "asm-label", TRUE},
        {"count =", "asm-label", TRUE},
        {"plain_label", "asm-label", TRUE},
        {".dot_label", "asm-label", TRUE},
        {"@local", "asm-label", TRUE},
        {":++", "asm-label", TRUE},
        {".-", "asm-label", TRUE},
        {"LDA #", "asm-instruction", TRUE},
        {"JSL", "asm-instruction", TRUE},
        {"REP #", "asm-instruction", TRUE},
        {"BBR7", "asm-instruction", TRUE},
        {"XAA", "asm-instruction", TRUE},
        {"&FF", "asm-number", TRUE},
        {"$C000", "asm-number", TRUE},
        {"%1001", "asm-number", TRUE},
        {"S\nBBR", "asm-register", TRUE},
        {"EQUB", "asm-data", TRUE},
        {"EQUW", "asm-data", TRUE},
        {".halt", "asm-directive", TRUE},
        {".unhalt", "asm-directive", TRUE},
        {".alert", "asm-directive", TRUE},
        {".unalert", "asm-directive", TRUE},
        {"#DEFINE", "asm-directive", TRUE},
        {".ifdef", "tarbo-fold-start", TRUE},
        {".else", "tarbo-fold-middle", TRUE},
        {".endif\n/*", "tarbo-fold-end", TRUE},
        {".macro demo", "tarbo-fold-start", TRUE},
        {".endm\n", "tarbo-fold-end", TRUE},
        {".repeat 2", "tarbo-fold-start", TRUE},
        {".endrepeat", "tarbo-fold-end", TRUE},
        {".proc foo", "tarbo-fold-start", TRUE},
        {".scope bar", "tarbo-fold-start", TRUE},
        {".endscope", "tarbo-fold-end", TRUE},
        {".endproc", "tarbo-fold-end", TRUE},
        {".bankbyte", "asm-function", TRUE},
        {"x //", "string", TRUE},
        {".if fake", "comment", TRUE},
        {".if fake", "tarbo-fold-start", FALSE},
        {".endif fake", "tarbo-fold-end", FALSE},
        {".repeat fake", "comment", TRUE},
        {".repeat fake", "tarbo-fold-start", FALSE},
        {".endm fake", "comment", TRUE},
        {".endm fake", "tarbo-fold-end", FALSE},
        {".labels", "asm-directive", TRUE},
        {".pragma", "asm-directive", TRUE},
        {"6502\n #include", "asm-number", TRUE},
        {"6502\n #include", "asm-constant", FALSE},
        {"#include", "asm-directive", TRUE},
        {"#if\n", "tarbo-fold-start", FALSE},
        {"repeat\n", "tarbo-fold-start", FALSE},
    };
    check_highlighting("asm6502caed", text, checks, G_N_ELEMENTS(checks));
    check_highlighting("asm65c02caed", text, checks, G_N_ELEMENTS(checks));
    check_highlighting("asm65816caed", text, checks, G_N_ELEMENTS(checks));
}

/* A leading comment and consecutive section headers must not hide the
 * source-profile fold markers. This also checks the metadata gate used by
 * the folding gutter, not just whether the syntax classes exist. */
static void test_profile_folding(void)
{
    GtkSourceLanguageManager *manager = assembly_manager();
    GtkSourceLanguage *lang = gtk_source_language_manager_get_language(manager, "asm6502caed");
    g_assert_nonnull(lang);
    g_assert_cmpstr(gtk_source_language_get_metadata(lang, "tarbo-foldable"), ==, "true");
    GtkSourceBuffer *buffer = gtk_source_buffer_new_with_language(lang);
    const char *text =
        "; P08 automatic TX/IRQ/reset regression. Run without a serial peer.\n"
        ";[profile]\n"
        ";cpu = 65c02\n"
        ";speed = 2 MHz\n"
        ";[rom0]\n"
        ";enabled = 1\n"
        ";bank = -1\n"
        ";from = C000\n"
        ";to = FFFF\n"
        ";[rom1]\n"
        ";enabled = 0\n"
        ";[rom2]\n"
        ";enabled = 0\n"
        ";[rom3]\n"
        ";enabled = 0\n"
        ";[rom_ctrl]\n"
        ";enabled = 0\n"
        ";[io]\n"
        ";via1_enable = 0\n"
        ";via2_enable = 0\n"
        ";acia_enable = 1\n"
        ";acia_bank = -1\n"
        ";acia_addr = 9020\n"
        ";acia_model = generic6551\n"
        ";acia_tx_bug = 0\n"
        ";acia_transport = tcp\n"
        ";acia_tcp_address = 127.0.0.1\n"
        ";acia_tcp_port = 6551\n"
        ";acia_auto_connect = 0\n"
        ";simio_tx_enable = 1\n"
        ";simio_tx_bank = -1\n"
        ";simio_tx_addr = 9030\n"
        ";simio_rx_enable = 0\n"
        ";[lcd]\n"
        ";enabled = 0\n"
        ";[sd]\n"
        ";enabled = 0\n"
        ";[banking]\n"
        ";enable = 0\n"
        ";[/profile]\n"
        ".cpu 65c02\n"
        "DATA = $9020\n"
        "STATUS = $9021\n"
        ".org $C000\n"
        "start:\n"
        "    sei\n"
        "    cld\n"
        "    ldx #$FF\n";
    gtk_text_buffer_set_text(GTK_TEXT_BUFFER(buffer), text, -1);
    GtkTextIter start, end, marker;
    gtk_text_buffer_get_bounds(GTK_TEXT_BUFFER(buffer), &start, &end);
    gtk_source_buffer_ensure_highlight(buffer, &start, &end);

    const char *classes[] = {"tarbo-fold-start", "tarbo-fold-end"};
    const int lines[] = {1, 39};
    for (guint i = 0; i < G_N_ELEMENTS(classes); ++i) {
        marker = start;
        g_assert_false(gtk_source_buffer_iter_has_context_class(buffer, &marker, classes[i]));
        g_assert_true(gtk_source_buffer_iter_forward_to_context_class_toggle(buffer, &marker, classes[i]));
        g_assert_cmpint(gtk_text_iter_get_line(&marker), ==, lines[i]);
        g_assert_true(gtk_source_buffer_iter_has_context_class(buffer, &marker, classes[i]));
        g_assert_true(gtk_source_buffer_iter_has_context_class(buffer, &marker, "tarbo-fold-rule-asm-profile"));
    }
    gtk_text_buffer_get_iter_at_line(GTK_TEXT_BUFFER(buffer), &marker, lines[1] + 1);
    g_assert_false(gtk_source_buffer_iter_has_context_class(buffer, &marker, "comment"));
    g_assert_false(gtk_source_buffer_iter_has_context_class(buffer, &marker, "tarbo-fold-end"));
    g_assert_true(gtk_source_buffer_iter_has_context_class(buffer, &marker, "asm-directive"));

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
    g_test_add_func("/asm65/detection", test_detection);
    g_test_add_func("/asm65/ca65", test_ca65);
    g_test_add_func("/asm65/beebasm", test_beebasm);
    g_test_add_func("/asm65/asm6502caed", test_asm6502caed);
    g_test_add_func("/asm65/profile-folding", test_profile_folding);
    return g_test_run();
}
