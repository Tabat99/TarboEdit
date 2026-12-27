# TarboEdit

TarboEdit is a lightweight, tabbed text and source-code editor for **Linux Mint**
and **64-bit Windows 10 and 11**. It is written in C and built with CMake,
GTK 3, and GtkSourceView 4. On Linux it uses GTK's X11 or Wayland backend
for the current desktop session. Dark mode is enabled by default.

<a href="TarboEdit01.png"><img src="TarboEdit01.png" alt="Main TarboEdit window (version 0.1.3 screenshot)" width="760"></a>

[Build and run](#build-and-run) · [Build installers](#build-installers) ·
[Language profiles](#language-profile-editor) · [Shell commands](#shell-commands) ·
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
and Fontconfig development packages. It uses `sudo apt install` only if a
dependency is missing. With the dependencies already installed, you can also
build directly with CMake.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

Run `./build/tarboedit file1.txt file2.c` to open files from a terminal, or
run `sudo cmake --install build` to install the executable and launcher
system-wide. To test a specific backend, quit any running TarboEdit instance
and launch with `GDK_BACKEND=x11` or `GDK_BACKEND=wayland` in a matching
desktop session. For Windows, follow [Build installers](#build-installers).

## Regression tests

The headless regression tests cover encoding round trips, bounded reads,
protected file saves, scoped searches, Unicode match offsets, shared preferences,
appearance CSS, session storage and tab-strip layout. With the build dependencies installed, run:

```sh
cmake -S . -B build-tests -DTARBOEDIT_BUILD_TESTS=ON
cmake --build build-tests
ctest --test-dir build-tests --output-on-failure
```

GUI behaviour and installer execution still require platform testing.
After a change to the editor modules, use disposable test files to check:

- Create, select, reorder, close and reopen tabs; cancel a close with unsaved
  edits and verify the tab stays open.
- Open and save UTF-8 and BOM-marked files, cancel a read or Save As, and check
  that an externally modified file is not overwritten.
- Drag files into empty and populated tabs; test undo after inserting text.
- Toggle the editor outline, colours, zoom, wrapping and whitespace, then
  reopen the application to verify saved preferences.
- Restore a previously closed session and check the cursor and active tab.
  In a separate disposable session, wait for a recovery checkpoint before
  testing abnormal termination and restoring unsaved text.
- Close the window after editing and test opening the editor again, including
  multiple-instance mode. Check for warnings from callbacks during teardown.

## Source organisation

The application is coordinated by `src/editor.c`. The private `Editor` state
belongs to the application, and each notebook page owns its `Document`. The
shared state is defined in `src/editor-private.h`; module-specific operations
are declared in the corresponding module headers.

| Module | Responsibility |
| --- | --- |
| `editor.c` | Window construction, menus, action dispatch and application lifetime |
| `tabs.c`, `tab-layout.c` | Document and tab lifecycle, status, tab wrapping and notebook callbacks |
| `file-drop.c` | URI drag-and-drop and text insertion |
| `file-io.c`, `textfile.c` | Open/save/reload, encoding, bounded reads, safe writes and file monitoring |
| `session.c`, `session-storage.c` | Session restore, closed-tab history, checkpoint lifecycle and storage |
| `appearance.c`, `preferences.c` | Appearance, fonts, zoom, colour schemes and settings persistence |
| `search.c`, `search-engine.c`, `search-worker.c`, `line-ops.c`, `bulk-edit.c`, `bulk-edit-buffer.c`, `folding.c` | Search, editing operations and folding |
| `profile.c`, `profile-safety.c`, `language-picker.c`, `udl-import.c` | Language profiles, selection and import |

GTK widget and buffer mutations run on the GTK main thread. File reads and
recovery checkpoint writing use workers; closing a page or window cancels
the relevant outstanding work and disconnects document callbacks.

## Release version

Set the release version in the root `Version.txt`. Versions start with a
digit and can contain letters, digits, and dot-separated components, such as
`2.4D`. Rebuilding updates `tarboedit --version` and all installer names.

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

To build and launch a separate copy from an assigned Linux shell command,
enable the toggle first, then use the following from the project root.
Redirecting the streams lets the command window finish while the new editor
stays open.

```bash
./build.sh || exit
./build/tarboedit </dev/null >/dev/null 2>&1 &
```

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
displays the first 1,000 results and reports the full count. Replacements
are checked against a 32 MiB operation budget (including match storage) before edits begin.
Search runs in a separate, cancellable process with a ten-second scan limit,
regex backtracking limits, a 32 MiB per-document snapshot limit and a 32 KiB
limit on each search or replacement expression. Failed scans do not apply
partial bulk replacements. Bulk replacement is limited to 25,000 edits per
operation across the selected tabs; use a smaller selection for more matches.

**Help → License** opens the full license. **Help → About** shows the
program information and build version.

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
whole tab to LF or CRLF. Conversion and comment insertion check the resulting
UTF-8 byte size before editing; menu indentation checks a conservative growth
estimate. Inserting dropped files also checks the combined decoded size. A
command that exceeds the 32 MiB decoded-document limit is refused without
changing the text. Text changes from either menu group are undoable.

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
the current tab. The updated Turbo Pascal and ca65 examples include foldable
rules. For existing copies of these profiles, either enable **Foldable** on
the corresponding rules or load the updated example.
For responsiveness, folding is disabled when a document exceeds two million
characters, 100,000 lines, 32,768 characters per line (including its line
ending), 512 nested openings, 20,000 fold ranges, or 100,000
custom marker events. Existing collapsed regions expand without editing the
text, and folding becomes available again after the document falls below the
limits. These limits do not prevent opening, editing or saving the file.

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
BeebEmMint's Teletext bitmap. TarboEdit maps UK Teletext symbols to their
Unicode counterparts and supplies the full printable ASCII set for editing
code. The choice applies to all tabs and is saved. **Default Monospace**
switches back, and GTK can fall back to other fonts for characters outside
the bundled face's coverage.

The checked-in TrueType font is built from the [source bitmap](assets/Teletext.fnt).
To regenerate it, run `python3 tools/build_mode7_font.py` with fontTools
installed. Regeneration is optional. The editor and installer builds use the
checked-in font directly.

## File changes, reopening, and recovery

When an open file changes on disk, its tab shows **Reload**, **Save a Copy…**,
and **Keep Editing**. Revision checks stream the file through a SHA-256
checksum and coalesce repeated filesystem events rather than retaining
additional whole-file snapshots. Reloading a tab with unsaved edits asks before
discarding them. Right-click a saved tab and choose **Open Containing Folder**
to open its parent directory.

**File → Reopen Closed Tab** (Ctrl+Shift+T) reopens the last closed saved tab
and restores its cursor and display settings. **File → Restore Previous
Session** restores saved tabs from the last normal exit. After an interrupted
run, TarboEdit offers to restore its latest checkpoint, including unsaved edits.
Checkpoints are written in the private TarboEdit configuration directory after
editing or switching tabs. Recovery can miss the last few seconds of edits.
Unsaved text is limited to 32 MiB per tab and 64 MiB per checkpoint, and
sessions record up to 256 tabs. The same decoded limits are enforced when
reading checkpoints; malformed or oversized checkpoints are left on disk
and skipped rather than restored. A recovery or previous-session restore
warns when the checkpoint omitted tabs, and a recovered checkpoint from
another instance is kept until a complete replacement checkpoint is saved
or the session closes normally. If a file revision cannot be verified,
TarboEdit allows reading and editing but requires Save As to another path rather
than overwriting the original. New files are staged in the destination folder
and published only when the write completes; filesystems that cannot publish
exclusively report a save error and retain the unsaved document.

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

The repository includes two ready-to-load profiles and matching test files.

| Profile | Test file |
| --- | --- |
| [Turbo Pascal](examples/turbo-pascal.ini) | [pascalcheck.pas](examples/pascalcheck.pas) |
| [65C02 assembly for ca65](examples/65c02-ca65.ini) | [65c02-demo.s](examples/65c02-demo.s) |

For Turbo Pascal, load the profile and open the test file.
Choose **Turbo Pascal** in the language selector to use the sample if your
installation also offers a built-in Pascal profile. Keep the scheme on
**Follow appearance** to see the sample colours. The program exercises both
comment styles, compiler directives, apostrophes in strings, case-insensitive
keywords, character codes, ranges, and decimal and hexadecimal numbers.
Its nested `BEGIN` / `END` blocks highlight their markers while retaining
ordinary syntax highlighting inside.
Its expected output is:

```text
It's working.
Total: 20  Mean: 5.00
$00FF = 255
```

### Profile format and compatibility

TarboEdit saves its own versioned INI profiles in the configuration
directory's `profiles/` subfolder. Named rules have stable IDs. GtkSourceView
language and scheme XML are generated at runtime. Existing TarboEdit profiles
and hand-written GtkSourceView files continue to load, although unsafe or
oversized native profiles are skipped without modifying their source files.
Automatic generation and the profile picker examine at most 256 native
profile candidates per scan; generation activates at most 128 profiles.
Additional source files are preserved, and individual files can still be
selected through **Load Profile…**. Native profiles are limited to 128 custom
rules, 8192 total tokens, 2048
tokens per list, 256 bytes per token and 4096 bytes per other field.
Custom number patterns are limited to 1024 bytes and simple consuming
expressions; repeated groups, adjacent variable-length repetitions, complex
lookarounds, backreferences and regex control verbs are not supported.

The editor covers core syntax highlighting rules and imports a subset of
Notepad++ UDL 2.x XML exports. Advanced UDL-specific folding, multi-part
keywords, exact comment placement and continuation rules, number-field
matching semantics, and per-group nesting controls may require manual
adjustment after import.

## Custom language profiles in XML

The first toolbar selector applies a language profile per tab. **Automatic**
matches the filename against installed profiles. **Plain text** turns off syntax
highlighting for the tab. Built-in profiles include languages such as C, CMake,
Python and Shell.

Select **Languages → Open Profiles Folder** to find the configuration
directory. Its default location is `~/.config/tarboedit/`, or
`$XDG_CONFIG_HOME/tarboedit/` when that variable is set.

Put custom language XML in `language-specs/` and colour schemes in `styles/`
inside the configuration directory. Choose **Languages → Reload Language and Colour Profiles**
to apply them. The language file defines syntax rules and the scheme sets
colours and font emphasis.

Use unique IDs for new profiles and schemes. The language ID must match its root
context ID, and styles in the scheme use the form `language-id:style-id`.
TarboEdit uses GtkSourceView 4 version 2 language files and version 1 style
schemes. To migrate a Notepad++ User Defined Language, use **Load Profile…** in the
Language Profile Editor to import a UDL 2.x XML export into the native format,
then review and adjust any rules the importer could not translate. You can
also write GtkSourceView XML directly.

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
On Linux this covers the shell's process group; programs that explicitly
leave that group may not be stopped. On Windows the command runs inside a
Job Object, so its child processes are contained from startup.
After normal completion, deliberately backgrounded programs with redirected
streams can continue running.

## License

Copyright (C) 2026 mjd. TarboEdit is licensed under the **GNU General Public
License, version 3 or later**, with additional attribution and origin terms.
See [License.txt](License.txt) for the full notice and license and
[Mode7.txt](assets/Mode7.txt) for the bundled font’s source and attribution.
