# TarboEdit

TarboEdit is a lightweight, tabbed text and source-code editor for **Linux Mint**
and **64-bit Windows 10 and 11**. It is written in C and built with CMake,
GTK 3, and GtkSourceView 4. On Linux it uses GTK's X11 or Wayland backend
for the current desktop session. Dark mode is enabled by default.

<a href="TarboEdit01.png"><img src="TarboEdit01.png" alt="TarboEdit editor window" width="760"></a>

[Features](#features) · [Build and run](#build-and-run) · [Build installers](#build-installers) ·
[Editing](#editing) · [Spelling](#spelling) · [Language profiles](#language-profile-editor) · [Shell commands](#shell-commands) ·
[License](#license)

## Features

- **Tabbed editing** with drag-and-drop, recent files, full-path tab tooltips,
  UTF-8, and support for BOM-marked UTF-16 and UTF-32.
- **Custom syntax highlighting** through native language profiles. Define
  keyword groups, delimiters, comments, colours, indentation, and foldable
  regions in the built-in profile editor.
- **Find and replace** with literal, escaped, and regular-expression searches
  across a selection, the current tab, or open documents.
- **Line tools** for sorting, removing duplicates and blank lines, trimming
  trailing whitespace, converting line endings, and toggling line comments.
- **Per-tab word wrap and whitespace display**, configurable window controls
  and colours, fullscreen, and the optional Mode 7 font.
- **Optional offline spell checking** for UK, US, Canadian and Australian English, with custom
  dictionary packs, suggestions, and configurable underlines.
- **Session restore and crash recovery**, with an in-tab notice when a file
  changes on disk.
- **User-defined F5–F9 commands** with saved and shareable command sets. Uses
  Bash on Linux and Command Prompt on Windows.

## Build and run

Run the build script from the project root on Linux Mint.

```sh
./build.sh
./build/tarboedit
```

The script checks for CMake, a C toolchain, pkg-config, and the GtkSourceView 4
and Fontconfig development packages, plus Hunspell for optional spell checking and libarchive for ZIP handling. It uses `sudo apt install` only if a
dependency is missing. With the dependencies already installed, you can also
build directly with CMake.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Run `./build/tarboedit file1.txt file2.c` to open files from a terminal, or
run `sudo cmake --install build` to install the executable and launcher
system-wide. To select a specific display backend, quit any running TarboEdit
instance and launch with `GDK_BACKEND=x11` or `GDK_BACKEND=wayland` in a
matching desktop session. For Windows, follow [Build installers](#build-installers).

## Build installers

On Debian, Ubuntu, or Linux Mint, use the build dependencies above. For AppImage
packaging, also install `binutils`, `curl`, `libglib2.0-bin`, `librsvg2-common`, and
`adwaita-icon-theme` before running the installer build.

```sh
./build_Installers.sh
```

Output goes to `installers/`. Use `--deb-only` or `--appimage-only` to build
one format. The AppImage bundles GTK, GtkSourceView, and their resources.
Build it on the oldest Linux release you plan to support to keep the host
glibc requirements low. The packager fetches pinned AppImage tools unless
`APPIMAGETOOL` and `APPIMAGE_RUNTIME` point to local files.

Install the generated `.deb` with `sudo apt install ./path/to/package.deb`,
using its actual path. Make the AppImage executable with `chmod +x` and
run it directly. If FUSE is unavailable, use `--appimage-extract-and-run`.

On 64-bit Windows 10 or 11, run the build script in PowerShell from the project root.

```powershell
.\build_Windows.ps1
```

The script uses WinGet to install MSYS2 or Inno Setup if missing, then uses
MSYS2 to install missing UCRT64 build packages. Use `-MsysRoot` or
`-InnoCompiler` for non-default installation paths.
The script builds a native Windows executable with bundled GTK files, then
uses Inno Setup to create a per-user installer in `installers/`.

The installer adds **Open with TarboEdit** to File Explorer’s right-click menu
for files. On Windows 11, look under **Show more options**. The entry uses the
TarboEdit icon and is removed at uninstall. Your default apps stay as set.

## Linux default editor

On the first launch after installing the Debian package, TarboEdit asks
whether it should open supported text and source file types by default.
Choose **Keep Current Defaults** to leave your desktop settings as they
are. You can make the choice later under **Tools → Set as Default Editor…**.

Linux associates applications with MIME types, so extensions sharing a
MIME type share its handler. TarboEdit stores the previous handlers as
fallbacks in the current user's `mimeapps.list`. Removing the Debian
package removes TarboEdit's desktop entry, so the desktop can use those
fallbacks again. Desktop-specific overrides take precedence. The AppImage
does not offer this option because it can be moved or deleted directly.

## Multiple instances

**Tools → Allow multiple instances of TarboEdit** is off by default. Enable it to make
future launches start a separate TarboEdit process. Changing the setting
leaves currently open windows running. Each process writes its own crash
checkpoint. **Restore Previous Session** opens the tabs from the most
recent orderly exit.

## Editing

Hover over **File**, **Edit**, **View**, **Languages**, **Tools**, or **Help**
to open its menu. Hover over a submenu row such as **Recent** to open it beside its parent.
Top-level menus open below their titles and scroll if they need more room.
Move away from both the title and the dropdown to dismiss the menu.
Hovering and clicking open the same dropdown with keyboard shortcuts.

Drop files from the file manager onto TarboEdit. An untouched Untitled tab
opens the first file, and any additional files open in their own tabs. If
the current tab has a document or edit history, choose whether to open the
dropped files in new tabs, replace the current contents, insert at the cursor,
insert at the top or bottom, or cancel. Already-open files are selected when
you choose **Open in new tab**. When inserting or replacing, a multi-file drop
joins the files in drop order without adding separators. The edit keeps the
current file and encoding and can be undone in one step.

**File → Recent** remembers the last ten distinct files opened across restarts.
**File → Tabs** can close the current tab, all tabs to its left or right,
all other tabs, or all tabs. TarboEdit prompts about unsaved changes before
closing any tabs in the group. Closing every tab leaves a blank document.

Select the **+** button at the right of the tab bar to open a new blank tab.

Tabs use their natural widths when space permits and shrink when needed, keeping at least the first four
characters of longer names before the ellipsis. They wrap to additional rows
when needed. If the rows would take more than roughly a third of the window,
TarboEdit requests fullscreen. If space still runs out, scroll the tab strip.
Drag tabs to reorder them, including across rows. Closing a changed tab or quitting prompts you to
save your work.

New files use UTF-8, which includes ASCII. The editor preserves UTF-8 BOMs and
BOM-marked UTF-16 and UTF-32 byte order when saving an existing file. If the
file cannot be decoded automatically, choose an encoding such as Windows-1252,
DOS CP437, or ISO-8859-1. **File → Reopen with Encoding** rereads the current
file from disk and asks before discarding changes. **File → Convert Encoding**
keeps the current text and changes how the next save writes it. Converting
to a legacy encoding reports characters that cannot be represented.
Files containing NUL characters are rejected. File opens
and combined drops have a 32 MiB input and decoded-text limit. Saves are also
checked against both limits so a saved document remains reopenable. If this
limit is exceeded, the unsaved document remains in the editor; split it, or
choose a more compact output encoding when appropriate. Use **Cancel**
in the read dialog to stop waiting for a file.

| Shortcut | Action |
| --- | --- |
| Ctrl+N | New tab |
| Ctrl+O | Open files |
| Ctrl+S | Save |
| Ctrl+Shift+S | Save as |
| Ctrl+W | Close tab |
| Ctrl+Shift+T | Reopen the last closed saved tab |
| Ctrl+F | Find |
| Ctrl+H | Replace |
| Ctrl+G | Go to line |
| Ctrl+/ | Toggle line comment |
| F5–F9 | Run assigned shell commands |
| F11 | Toggle fullscreen |
| Ctrl+0 | Reset editor zoom to 100% |
| Ctrl+Shift+F11 | Show or hide the toolbar |
| Ctrl+Z / Ctrl+Shift+Z | Undo / redo |
| Ctrl+Q | Quit |

## Find and replace

Use normal, extended (escaped characters), or regular-expression search.
Options include case matching, whole words, backward direction, wraparound,
selection scope, and whether a regex dot matches newlines. **In selection**
restricts all current-tab actions to the original selection; the explicitly
labelled open-tabs actions always search entire open documents. Count matches,
jump to a result in the current tab or any open tab, or replace matches in
one or all open tabs. Bulk changes can be undone in each edited tab.
Regular expressions use GLib's PCRE-style syntax. Common replacement
references such as `$1`, `${name}`, and `\1` are supported. **Find All**
displays the first 1,000 results and reports the full count. Searches can be cancelled and have a ten-second time limit. Search and
replacement expressions are limited to 32 KiB each. Bulk replacement is
limited to 25,000 edits across the selected tabs and a 32 MiB operation budget.
If a search or replacement exceeds its limits, use a simpler expression or
a smaller selection. Failed scans do not apply partial bulk replacements.

## Line operations and folding

The toolbar’s **Edit** menu groups Undo and Redo, clipboard commands, Find,
Replace, Go to Line, line cleanup and line endings, sorting, and folding. **Paste Plain** takes
only text from the clipboard. Menus show keyboard shortcuts beside the commands.

**Edit → Line Operations** removes empty lines, whitespace-only lines or exact
duplicates, trims trailing spaces and tabs, and sorts lines in either
direction. It works on the selected lines or, with no selection, the current
tab. The first copy of each duplicate is retained. Cleanup and sorting are
limited to 200,000 lines and 32 MiB of selected text. Menu indentation and
line commenting are limited to 25,000 lines and 32 MiB of selected text.
Use smaller selections if a command exceeds these limits.

**Go to Line…** takes a one-based line number. The status bar shows the
document's line endings. Use its menu or **Edit → Line Operations** to convert the
whole tab to LF or CRLF. Operations that would exceed the document size limit
are refused before editing. Text changes from either menu group are undoable.

Click **[−]** beside an expanded block to fold it, or **[+]** to unfold it.
C, C++, Objective-C, C#, Java, Rust, Go, CSS, and JSON support built-in brace
folding. A collapsed brace block hides its body and both braces, leaving the
header visible. A typedef also hides its trailing declarator. Other text after
the closing brace stays visible. Multiline block comments
can fold where the language defines them.
The lexer keeps braces in comments and strings out of code folds.
For custom profiles, enable **Foldable** on a multiline delimiter in the
Language Profile Editor. The opening and closing lines stay visible. An optional **Middle fold marker** such as
`else` separates the range into independently foldable sections. Select
**Match only inside block comments** to keep region markers in ordinary
code from triggering a rule. Use **Edit → Fold All** or **Unfold All** for
the current tab. The bundled Turbo Pascal and ca65 example profiles include
foldable rules.
Folding is disabled for especially large or complex documents, such as those
with more than two million characters, 100,000 lines or 512 nested openings.
This does not affect opening, editing or saving the file. Folding becomes
available again when the document is within the limits.

## Appearance

Open **View** on the toolbar to change light or dark mode, show or hide
window buttons, move them to either side, set header background and text
colours, or toggle the toolbar, status bar, and line numbers. **Show Editor
Outline**, directly below **Window Buttons**, controls the subtle border around
the editing area. This setting is remembered between launches. Changes apply
immediately. **F11** toggles full screen. **Ctrl+Shift+F11** shows or hides the
toolbar, and the title bar displays the restore shortcut while the toolbar is
hidden. The rightmost toolbar selector changes the editor's syntax
colour scheme. It includes **Dark Grey**, **Black on White**, **Green Monochrome**,
and **Amber Monochrome**. **Follow appearance** uses the default editor colours
for the active mode, with custom language colours where enabled.

Use **View → Editor Colours…** to set the background and default text colours
independently for Light and Dark. The Light presets reverse their Dark
counterparts. Each tab includes a live sample and a reset to Charcoal.
Selecting an explicit scheme such as Cobalt uses that scheme's own palette.

**View → Word Wrap** applies to the current tab. The menu checkmark follows
the active tab, and new tabs start with wrapping off. **View → Show Whitespace**
also applies per tab and marks spaces, tabs, and line breaks.

Use **View → Zoom** for **50%**, **75%**, **100%**, **125%**, or **150%**.
Hold **Ctrl** while scrolling over the editor to step through these levels.
Press **Ctrl+0** to reset to **100%**. **Ctrl+keypad 0** also works with Num
Lock on.
Zoom applies to all document tabs during the current run.

Choose **View → Editor Font → Mode 7** to use the font adapted from
the BeebEm Teletext bitmap, based on the Mullard SAA5050 character design.
TarboEdit maps UK Teletext symbols to their Unicode counterparts and supplies the full printable ASCII set for editing
code. The choice applies to all tabs and is saved. **Default Monospace**
switches back, and GTK can fall back to other fonts for characters outside
the bundled face's coverage.

The bundled TrueType font is based on the [source bitmap](assets/Teletext.fnt).
See [Mode7.txt](assets/Mode7.txt) for its source and attribution.

## File changes, reopening, and recovery

When an open file changes on disk, its tab shows **Reload**, **Save a Copy…**,
and **Keep Editing**. Reloading a tab with unsaved edits asks before
discarding them. Right-click a saved tab and choose **Open Containing Folder**
to open its parent directory.

**File → Reopen Closed Tab** (Ctrl+Shift+T) reopens the last closed saved tab
and restores its cursor and display settings. **File → Restore Previous
Session** restores saved tabs from the last normal exit. After an interrupted
run, TarboEdit offers to restore its latest checkpoint, including unsaved edits.
Recovery can miss the last few seconds of edits. Unsaved text is limited to
32 MiB per tab and 64 MiB per checkpoint, and sessions record up to 256 tabs.
You are warned if tabs or edits could not be included in a checkpoint.

If a file's revision cannot be verified, use **Save As** to save to a different
location instead of overwriting the original. If a save fails, the unsaved
document remains available in the editor.

## Indentation and comments

Use **Edit → Indent Lines** or **Unindent Lines** on the current line or
selection. **Tab** and **Shift+Tab** indent and unindent selected lines in the
editor. Custom language profiles can set **Tab width** (1–32) and **Indent
with** (tabs or spaces). The defaults are four columns and tabs.

**Edit → Toggle Line Comment** (Ctrl+/) uses the active language's line
comment marker. When all nonblank selected lines are commented, it uncomments
them. Otherwise it adds a comment marker to each nonblank selected line.

## Choosing a language

Each tab keeps its own language selection. The tab title includes the active
language in parentheses, and hovering over a saved tab shows its full path.
In **Automatic** mode, the toolbar also shows the detected language when one
is available.

The toolbar's language menu shows **Automatic**, your five most recently
selected languages, and **Select a Language…**. The chooser groups languages
by name, from **0-9** through **W-Z**. Its search matches names and language
IDs across every group. Select **Plain text** in the chooser to disable
highlighting for that tab.

## Spelling

The **Spelling** menu is independent of syntax highlighting. Press **F10** to
enable or disable spelling for all open tabs. Spelling is off by default; the
master switch preserves each tab's live-checking preference and dictionary
selection and is remembered between sessions. **F1** always selects UK English.
**F2**, **F3** and **F4** default to US, Canadian and Australian English respectively;
reassign or unassign them under **Dictionary Manager → Keyboard Shortcuts**.
Assignments are remembered between sessions. Installed non-English dictionaries
appear under **Spelling → Other Languages**, which also provides access to the
Dictionary Manager when no additional dictionaries are installed. A short
fading notification confirms dictionary selection. These keys do not enable
spelling automatically. If a dictionary is missing, the
notification reads "Dictionary not installed". Enable **Check Spelling As You Type**,
or check the document or selected text on demand. Right-click an underlined word for suggestions,
temporary ignores, or to add it to your personal dictionary. Spelling preferences
control the underline colour and style and whether source comments and strings
are checked.

<a href="TarboEdit02.png"><img src="TarboEdit02.png" alt="TarboEdit editor spelling dropdown menu" width="460"></a>

### Dictionary Manager

UK and US English dictionaries are included with TarboEdit. On first launch,
missing bundled packs are installed into your personal dictionary folder;
existing packs and personal changes are preserved. You can delete either pack
without it being reinstalled on the next launch. Spelling remains off by
default. For additional languages, open **Spelling → Find Dictionaries…**
for guidance on choosing compatible UTF-8 Hunspell dictionaries and links to
the [English Speller Database](https://wordlist.aspell.net/dicts/),
[LibreOffice dictionaries](https://github.com/LibreOffice/dictionaries) and
[Grammalecte](https://grammalecte.net/) (French). Links open in your default browser.
Open **Spelling → Dictionary Manager** (Ctrl+F10) and import a ZIP containing
one dictionary language. The manager detects the language from its matching
dictionary and affix files and validates the pack before asking whether to
replace existing files. Empty locale folders do not trigger a replacement
warning. Select an installed language to export or delete its pack.
ZIP handling uses libarchive on both Linux and Windows, without external ZIP
commands. Keep the original copyright and licence notices with any pack you share.

A matching pair uses a locale such as `en_GB`, `fr`, `fr_FR`, `de_DE`,
`es_ES`, `pt_BR` or `sr_Latn_RS` as its basename, with `.aff` and `.dic`
extensions (the `en_GB-ise` pair is also accepted). The files must be UTF-8,
with `SET UTF-8` in the affix file. Spell checking works with alphabetic
word boundaries; languages requiring specialised segmentation may need
additional support. Packs can also be installed manually using **Open Folder**,
creating the appropriate locale subfolder if needed, then **Rescan** and close
the manager. ZIPs may contain a nested folder. TarboEdit exports include
`pack.ini`, the dictionary pair, supported vocabulary overlays and recognised
licence/readme/notice files, but never personal changes.

Pack creators can supply optional UTF-8 overlays:
- `accepted.txt`: one extra accepted word per line.
- `rejected.txt`: one explicitly disallowed word per line.
- `replacements.txt`: one preferred replacement per line, e.g. `color=colour`.

### User dictionary changes

Personal rules are stored separately under `dictionary-changes/<locale>/changes.ini`
in TarboEdit's configuration directory. Existing personal vocabulary is migrated
on first use. Updating or deleting a base pack does not remove personal rules.
Use **Manage Changes** to edit accepted words, rejected words and replacements
in the manager. User rules take precedence over pack rules; replacements are
suggested, never applied automatically.

**Export Changes** produces a separate ZIP with language and format metadata
(`changes.ini`) and three text rule lists. **Import Changes** can merge while
keeping existing rules, merge using imported rules when conflicts occur, or
replace all changes. Conflicts are shown before merging. **Reset Changes**
clears only the selected language's personal rules. Rules match individual words
exactly, including case; blank lines and lines starting with `#` are ignored.

The Hunspell engine is optional at build time; use
`-DTARBOEDIT_ENABLE_SPELL_CHECK=OFF` to build without it.

## Language Profile Editor

Choose **Languages → Language Profile Editor** to create or edit a TarboEdit
profile. Changes take effect when you save. Open a matching file with
**Automatic** selected, or pick your profile from the language list.

| Tab | Rules |
| --- | --- |
| General | Semicolon-separated filename patterns, case sensitivity, simple keywords, comment markers, string quotes, numbers, and two operator sets |
| Keyword groups | Add named groups as needed. Separate literal keywords with spaces. Prefix mode also styles the rest of a matching identifier. |
| Delimiters | Add named ranges with literal start, end, and optional escape markers. Set a range to end on the same line or continue across lines. Match whole identifiers, style the markers alone, and enable nesting or highlighting by category. |

The first operator set matches next to other text. The second requires
whitespace or a document boundary on either side. The optional number regular
expression replaces the default decimal rule. For example, `(?i)\b0x[0-9a-f]+\b|\b[0-9]+(?:\.[0-9]+)?\b`
highlights hexadecimal and decimal numbers.

Enable **Use custom colours with Follow appearance** on the General tab and
choose **Follow appearance** in the toolbar. Each named keyword group and
delimiter can set foreground, background, bold, italic, and underline
independently. For example, add a delimiter with start `<code>` and end
`</code>`, then enable keyword and string highlighting inside the section.

### Load a profile file

Open **Languages → Language Profile Editor → Load Profile…** and choose a native
TarboEdit `.ini` profile. The editor opens its fields and rules. **Save Copy**
adds the edited profile to your profile list. Select that saved profile from
the list to edit it in place later. The source file stays intact.

The same picker accepts a Notepad++ UDL 2.x XML export containing one
language. Review the converted profile and any settings flagged by the
importer, then use **Save Copy** to write a native TarboEdit profile.
Keyword groups, simple delimiters, comment markers, operators, and basic
folding rules can be carried over. Custom number rules and fine-grained
nesting may require manual adjustment.

The repository includes two ready-to-load profiles with sample source files.

| Profile | Example source |
| --- | --- |
| [Turbo Pascal](examples/turbo-pascal.ini) | [Pascal example](examples/pascalcheck.pas) |
| [65C02 assembly for ca65](examples/65c02-ca65.ini) | [Assembly example](examples/65c02-demo.s) |

Load the profile and open its example file. If a built-in language with the
same name is available, select the imported profile explicitly. Choose
**Follow appearance** to use the profile's custom colours.

### Profile format and compatibility

Native INI profiles are stored in the configuration directory's
`profiles/` subfolder. Up to 128 native profiles can be active at a time.
Individual profile files can be selected through **Load Profile…**.

Profiles may contain up to 128 custom rules and 8,192 tokens in total.
Custom number patterns support simple consuming regular expressions up to
1,024 bytes. Repeated groups, adjacent variable-length repetitions, complex
lookarounds, backreferences and regex control verbs are not supported.
Invalid or oversized profiles are skipped without changing the original files.

The editor covers core syntax highlighting rules and imports a subset of
Notepad++ UDL 2.x XML exports. Advanced UDL-specific folding, multi-part
keywords, exact comment placement and continuation rules, number-field
matching semantics, and per-group nesting controls may require manual
adjustment after import.

## Custom language profiles in XML

TarboEdit also supports hand-written GtkSourceView language definitions and
colour schemes.

Select **Languages → Open Profiles Folder** to find the configuration
directory. On Linux its default location is `~/.config/tarboedit/`, or
`$XDG_CONFIG_HOME/tarboedit/` when that variable is set.

Put custom language XML in `language-specs/` and colour schemes in `styles/`
inside the configuration directory. Choose **Languages → Reload Language and Colour Profiles**
to apply them. The language file defines syntax rules and the scheme sets
colours and font emphasis.

Use unique IDs for new profiles and schemes. The language ID must match its root
context ID, and styles in the scheme use the form `language-id:style-id`.
TarboEdit uses GtkSourceView 4 version 2 language files and version 1 style
schemes.

## Shell commands

Open **Tools → Configure Shell Commands…** to assign a multiline command
sequence to each of **F5–F9**. Commands run through Bash on Linux and
`cmd.exe` on Windows. **Apply** saves the assignments for this machine.
**Export** saves the drafts in a shareable INI file and **Import** loads them
into the dialog for review. Importing does not apply or run the commands.

Press the assigned function key or choose its **Tools** menu entry to run it.
An unassigned key opens its configuration tab. Commands start in the active
file’s folder. If TarboEdit cannot start there, it shows an error and waits
for a key. Open or save a local file before running an assignment.

| Placeholder | Expands to |
| --- | --- |
| `%f%` | Filename only |
| `%p%` | Folder path only |
| `%s%` | Full path and filename |

On Windows, the runner rejects document paths containing characters that
Command Prompt could reinterpret as shell syntax. Rename or move the file
before running an assigned command if TarboEdit reports this error.

Put placeholders in double quotes to pass paths with spaces as single
arguments. For example, `echo "%s%"` prints the active file’s full path on
either platform. The shell also receives `TARBOEDIT_FILENAME`, `TARBOEDIT_DIR`,
and `TARBOEDIT_FILE`. Save any changes first if the commands need the latest
file contents. The command window streams the first 256 KiB of combined output and shows
the exit status. Type a line and press Enter or **Send** to pass it to the
command. **Send EOF** closes the input stream. Commands that require a
terminal, such as full-screen interactive programs, need a terminal window.
**Stop** terminates the running shell and its managed child processes.
On Linux, programs that deliberately detach from the shell's process group
may continue running. After normal completion, deliberately backgrounded
programs with redirected streams can also continue running.

## License

Copyright (C) 2026 mjd. TarboEdit is licensed under the **GNU General Public
License, version 3 or later**, with additional attribution and origin terms.
See [License.txt](License.txt) for the full notice and license and
[Mode7.txt](assets/Mode7.txt) for the bundled font’s source and attribution.
The license is also available in the application under **Help → License**.
**Help → Additional Licensing…** provides separate tabs for GTK, GtkSourceView,
the Mode 7 font, Hunspell, libarchive and the UK and US English dictionary
licences. The English dictionary tabs reproduce the original notices from
the ESDB dictionary release of 25 February 2026. The exact release notices
supplied with each component or dictionary pack remain authoritative.
